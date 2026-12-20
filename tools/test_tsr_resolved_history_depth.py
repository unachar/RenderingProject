"""Check demand-gated TSR depth validation. DXC + software Vulkan (not GPU timing).

Exercises the production history-depth and thin-geometry code with instrumented
texture accessors. Old/new must make identical resolve decisions and return
identical colors, output depths, and marker confidence.
"""
import os
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SHADER = ROOT / 'shader/hlsl/TemporalUpscaleCS.hlsl'


def section(s, start, end):
    a = s.index(start)
    return s[a:s.index(end, a)]


def fixture(source, old):
    helpers = section(source, 'bool DepthMatches(', 'struct Neighborhood')
    before = section(source, '    float oldDepth = HistoryDepth.Load', '    float4 history = ReconstructHistory')
    if old:
        # Reference: the former depth decision always precedes the existing
        # return-for-retained-thin and override-for-new-ridge policies.
        # Freeze the former scalar predicate too, rather than testing the new
        # vector predicate against itself.
        helpers = """bool DepthMatches(float s,float e,float t) {
            return (s>0)==(e>0) && abs(s-e)<=t;
        }
        float HistoryDepthTolerance(float e) {return max(max(2e-7,e*.01),min(.0002,e*.04));}
        """
        old_gate = """
    float oldDepth = HistoryDepth.Load(int3(historyPixel, 0));
    bool depthMatches;
    if (subpixelAA) {
        float tol=max(HistoryDepthTolerance(expected),footprintTolerance);
        depthMatches=DepthMatches(oldDepth,expected,tol);
        if (!depthMatches && !differentSurfaceMotion) {
            [unroll] for(int y=-1;y<=1;y+=2) [unroll] for(int x=-1;x<=1;x+=2) {
                int2 samplePixel=clamp(int2((oldUv+float2(x,y)/Extent.xy)*Extent.zw),0,int2(Extent.zw)-1);
                depthMatches=DepthMatches(HistoryDepth.Load(int3(samplePixel, 0)),expected,tol)||depthMatches;
            }
        }
    } else {
        depthMatches=DepthMatches(HistoryDepth.SampleLevel(LinearClamp, oldUv, 0),expected,HistoryDepthTolerance(expected));
    }
"""
        retain = section(before, '    [branch] if (canRetainThinGeometry', '    // 新しく観測')
        before = old_gate + retain + """
    if (observedThinGeometry && oldDepth < depth - separation) depthMatches=true;
    if (!depthMatches) { return current; }
"""
    before = before.replace('return float4(lerp(current.rgb', 'state=2;return float4(lerp(current.rgb')
    body = helpers + """
float4 ResolvePolicy(uint id, out float outputDepth, out float2 outputDetail, out uint state) {
    Query q=Data[id]; float2 oldUv=q.motion.xy;
    int2 historyPixel=clamp(int2(oldUv*Extent.zw),0,int2(Extent.zw)-1);
    float depth=q.geom.x, expected=q.geom.y, nearest=q.geom.z, footprintTolerance=q.geom.w;
    float separation=max(2e-7,abs(depth)*.02);
    bool subpixelAA=q.flags.x!=0, differentSurfaceMotion=q.flags.y!=0, canRetainThinGeometry=q.flags.z!=0;
    bool observedThinGeometry=canRetainThinGeometry && q.flags.w!=0;
    float4 current=float4(.21,.35,.57,.89); outputDepth=depth; outputDetail=float2(.5,observedThinGeometry?1.8:0);
    state=0;
""" + before + """
    state=1;return float4(0,1,0,1); // reaches subsequent color reconstruction.
}
"""
    for src, dst in {
        'HistoryDepth.Load(int3(samplePixel, 0))': 'Corner(samplePixel)',
        'HistoryDepth.Load(int3(historyPixel, 0))': 'Z[Ix(historyPixel)]',
        'HistoryDepth.SampleLevel(LinearClamp, oldUv, 0)': 'Filtered(oldUv)',
        'DetailHistory.Load(int3(historyPixel, 0)).y': 'q.detail.x',
        'History.SampleLevel(LinearClamp, oldUv, 0)': 'float4(q.detail.yzw,1)',
    }.items():
        assert src in body, src
        body = body.replace(src, dst)
    return """
cbuffer Params:register(b0) { float4 Extent; };
struct Query { float4 geom,motion,detail; uint4 flags; };
StructuredBuffer<Query> Data:register(t0); StructuredBuffer<float> Z:register(t1);
RWStructuredBuffer<float4> Colors:register(u0); RWStructuredBuffer<uint4> Meta:register(u1);
static uint cornerCount,filteredCount;
uint Ix(int2 p){return p.y*(uint)Extent.z+p.x;}
float Corner(int2 p){++cornerCount; return Z[Ix(p)];}
float Filtered(float2 uv){
    ++filteredCount;float2 tex=uv*Extent.zw-.5;int2 base=int2(floor(tex));float2 f=frac(tex);
    int2 hi=int2(Extent.zw)-1;
    return lerp(lerp(Z[Ix(clamp(base,0,hi))],Z[Ix(clamp(base+int2(1,0),0,hi))],f.x),
                lerp(Z[Ix(clamp(base+int2(0,1),0,hi))],Z[Ix(clamp(base+1,0,hi))],f.x),f.y);
}
""" + body + """
[numthreads(64,1,1)] void Run(uint id:SV_DispatchThreadID) {
    cornerCount=0;filteredCount=0;float depth;float2 detail;uint state;
    Colors[id]=ResolvePolicy(id,depth,detail,state);
    Meta[id]=uint4(asuint(depth),asuint(detail.y),state,cornerCount+16*filteredCount);
}
"""


def assert_dxil_gates(asm):
    def handle(register):
        return re.search(r'(%\d+) = call .*?@dx\.op\.createHandle\(i32 57, i8 0, i32 \d+, i32 '
                         + str(register) + r', i1 false\)', asm)[1]
    depth = handle(4)
    parts = re.split(r'^; <label>:(\d+)', asm, flags=re.M)
    blocks = dict(zip(parts[1::2], parts[2::2]))
    def calls(b, name, h):
        return len(re.findall(r'call .*?@dx\.op\.'+name+r'\.f32\(i32 \d+, %dx.types.Handle '+h+',', b))
    def edges(b):
        return re.findall(r'label %(\d+)', b)
    def can_reach(start, end):
        seen, queue = set(), [start]
        while queue:
            node = queue.pop()
            if node == end:
                return True
            if node not in seen:
                seen.add(node)
                queue.extend(edges(blocks[node]))
        return False
    # The four independent corner loads must be in one basic block: no
    # branch forces subsequent requests to wait on a preceding depth.
    hits = {n:calls(b,'textureLoad',depth) for n,b in blocks.items()}
    assert sum(hits.values()) == 5
    corners, = (n for n,k in hits.items() if k == 4)
    gate, = (b for b in blocks.values() if corners in edges(b))
    assert 'br i1' in gate and 'fcmp' in gate
    bypass, = (n for n in edges(gate) if n != corners)
    assert not can_reach(bypass,corners)
    # A finite, valid retained thin sample must be able to return without
    # reaching either any corner or the legacy linear depth sample.
    filtered, = (n for n,b in blocks.items() if calls(b,'sampleLevel',depth))
    retained = [b for b in blocks.values() if calls(b,'sampleLevel',handle(3))
                and b.count('IsFinite(value)') >= 4 and 'br i1' in b]
    assert any(any(can_reach(e,corners) for e in edges(b)) and
               any(not can_reach(e,corners) and not can_reach(e,filtered) for e in edges(b))
               for b in retained), 'thin return no longer bypasses depth validation'


def main():
    source = SHADER.read_text(encoding='utf-8-sig')
    dxc = os.environ.get('DXC', 'dxc')
    with tempfile.TemporaryDirectory(prefix='tsr-depth-') as tmp:
        wd = Path(tmp)
        def run(*args):
            subprocess.run(args, cwd=wd, check=True, env={**os.environ, 'XDG_CACHE_HOME': str(wd/'cache')})
        for display in (False,True):
            for static in (0,1):
                for neural, capture in [(0,0),(1,0),(1,1)]:
                    flags = ['-DTSR_WRITE_DISPLAY=1'] if display else []
                    run(dxc,'-T','cs_6_5','-E','main','-HV','2021','-Ges','-WX','-O3',*flags,
                        '-DTSR_STATIC_DEPTH_PROJECTION='+str(static),'-DTSR_NEURAL_ASSIST='+str(neural),
                        '-DTSR_NEURAL_CAPTURE='+str(capture),SHADER,'-Fo','prod.dxil','-Fc','prod.ll')
                    assert_dxil_gates((wd/'prod.ll').read_text())
        print('DXIL: all 12 production variants keep 4 independent loads behind a single demand gate.')
        for old, tag in [(True, 'before'), (False, 'after')]:
            (wd/'fixture.hlsl').write_text(fixture(source, old))
            args = ['-spirv','-fspv-target-env=vulkan1.2','-E','Run','-T','cs_6_0','-HV','2021','-WX','-O3']
            for i, reg in enumerate(['b0','t0','t1','u0','u1']):
                args.extend(['-fvk-bind-register',reg,'0',str(i),'0'])
            run(dxc,*args,'fixture.hlsl','-Fo',tag+'.spv')
        harness = (ROOT/'tools/test_unified_field_software_vulkan.cpp').read_text().split('using V3 =')[0]
        (wd/'harness.inc').write_text(harness)
        run(os.getenv('CXX','c++'),'-std=c++17','-O2','-Wall','-Wextra','-Werror','-pedantic',
            '-I'+os.getenv('VULKAN_INCLUDE','/usr/include'),'-I'+str(ROOT/'source'),'-I'+tmp,
            str(ROOT/'tools/tsr_resolved_history_depth_vulkan.cpp'),'-l:libvulkan.so.1','-o','check')
        run('./check')


if __name__ == '__main__':
    main()
