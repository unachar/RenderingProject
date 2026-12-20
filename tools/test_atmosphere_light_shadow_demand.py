"""DXC-fold the actual legacy shaft march. Count visibility queries, not estimated FPS.
Use --baseline-ref <base commit> for the before/after comparison. Add --vulkan for
17,408 shader dispatch lanes across the same scenes at varying camera rays. Set DXC and,
when running Vulkan, VULKAN_INCLUDE, LD_LIBRARY_PATH and the ICD normally used by the other tests.
Only camera position, density, final bounded-light pass and expensive shadow backends
are fixtures; light resolution, scattering, integration and the production march are used.
"""
import argparse
import os
from pathlib import Path
import re
import struct
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
HLSL = ROOT / 'shader/hlsl'


def body(source, name):
    return re.search(r'^(?:float3?|void) ' + name + r'\([^;{]+\)\s*\{.*?\n}', source, re.M | re.S)[0]


# Frames: directional sun present, sun omitted by the volumetric list, point outside,
# partial-range point and spot, inactive/baked light, bounded volume, legacy fallback,
# dark sky, paired list, near camera, opaque early-out, then no cloud shadows.
# Tuple = list of (type, center X, range, spot direction, enabled, baked), sky sun index.
CASES = [
    ([(0,0,40,1,1,0)], 0), ([(1,60,3,1,1,0)], 1),
    ([(1,15,8,1,1,0)], 1), ([(2,18,30,1,1,0)], 1),
    ([(0,0,40,1,0,0),(1,15,8,1,1,0)], 0),
    ([(2,40,9,-1,1,0),(0,0,40,1,1,0)], 1),
    ([(3,20,30,1,1,0)],1), ([],0), ([],0), ([],0),
    ([(0,0,40,1,1,1)],0), ([(0,0,40,1,1,0)],-1),
    ([(0,0,40,1,1,0),(1,15,8,1,1,0),(2,18,30,1,1,0)],0),
    ([(1,15,8,1,1,0),(2,18,30,1,1,0),(0,0,40,1,1,0)],2),
    ([(0,0,40,1,1,0)],0), ([(0,0,40,1,1,0)],0),
    ([(0,0,40,1,1,0),(1,15,8,1,1,0)],0),
]

DECL = r"""
#include "StageLighting.hlsli"
static uint shadowCalls, cloudCalls;
static int sunIndex;
static float4 LocalFogGlobal, AtmosphereParams1, CloudTemporal;
static const float4 AtmosphereParams0=float4(1,.3,.7,.1), AtmosphereColor0=float4(.4,.6,.8,1),
    AtmosphereColor1=float4(1,.5,.25,1), SkySunDirection=float4(0,1,0,0), CloudSunSampling=float4(0,0,40,0),
    CloudTrace=1, AtmosphereCamera=0, Flags=1;
static const float4x4 identity=(float4x4)0;
static float4 LightColor, LightDirection, LightPositionType, LightExtra;
static float4 LightFlags[6], LightPositionTypes[6], LightColors[6], LightDirections[6], LightShadowData[6], LightExtras[6];
static float4x4 LightViewProjections[6];
static uint VolumetricLightIndices[6];
static const uint shadowMap=0, shadowSampler=0;
float3 ReconstructPostProcessCameraOriginCommon(float3 world, float3 eye) {return eye;}
int CloudSunIndex() {return sunIndex;}
float AtmosphereDensityCommon(float3 p) {return .02f + saturate(p.x/30)*.03f;}
bool SceneLightCastsShadowCommon(int id, bool bound) {return bound;}
struct CloudShaftPath { float3 start; };
CloudShaftPath PrepareCloudShaftPath(float3 start,float3 end,float3 sun,uint budget) {
    CloudShaftPath r; r.start=start; return r;
}
float CloudShaftTraceVisibility(inout CloudShaftPath path,float3 p,float t) {
    ++cloudCalls; return lerp(.03,.97,saturate(t));
}
float ComputeAtmosphereShadow(float3 p,float3 dir,float4 kind,float4x4 vp,float4 params,float layer,bool enabled,
        bool cascaded,uint unusedMap,uint unusedSampler) {
    shadowCalls+=enabled; return enabled ? lerp(.1,.8,saturate((p.x+layer)/30)) : 1;
}
#define IntegrateVolumeLightRay(a,b,c,d,e,f,g,h,i,j,k,l,m,n) float3(.13,.25,.37)
"""


def probe(ps, folded):
    common = (HLSL / 'common.hlsl').read_text(encoding='utf-8-sig')
    helpers = [body(common,n) for n in ('SafeNormalizeCommon','RayleighPhaseCommon','HenyeyGreensteinCommon','ResolveSingleLightCommon')]
    helpers += [body(ps,n) for n in ('ShaftJitter','GetAtmosphereStepCount','EvaluateAtmosphereLight','DirectionalPhaseResponse','RayMarchAtmosphereViewFixed')]
    helpers[-1] = helpers[-1].replace('Texture2DArray<float> shadowMap','uint testMap').replace('SamplerComparisonState shadowSampler','uint testSampler')
    # Literal loops may fold only when expanded; this changes no sample or control decisions.
    code = '\n'.join(helpers)
    return DECL + (code.replace('[loop]','[unroll]') if folded else code) + '\nRWStructuredBuffer<uint4> Results : register(u0);\n'


def scene(i, lights, sun):
    s = ""
    s += f'sunIndex={sun}; LocalFogGlobal=float4(0,{len(lights)},0,0); CloudTemporal={0 if i==16 else 1};\n'
    s += f'AtmosphereParams1=float4(0,{18 if i==15 else .07},.46,.6);\n'
    data=lights if lights else [((1 if i in (7,8) else 0),(80 if i==7 else 15),8,1,1,0)]
    if sun >= len(data):
        s += f'LightFlags[{sun}]=0; LightPositionTypes[{sun}]=0;\n'
    for j,(kind,x,reach,direction,enabled,baked) in enumerate(data):
        s += f'LightPositionTypes[{j}]=float4({x},0,0,{kind}); LightDirections[{j}]=float4({direction},0,0,{reach});\n'
        s += f'LightExtras[{j}]=float4(.95,.65,.8,0); LightColors[{j}]=float4(.5,.75,1,1); LightShadowData[{j}]=float4({j},0,0,0);\n'
        s += f'LightFlags[{j}]=float4(0,0,{enabled},{baked}); VolumetricLightIndices[{j}]={j};\n'
    s += 'LightColor=LightColors[0]; LightDirection=LightDirections[0]; LightExtra=LightExtras[0]; LightPositionType=LightPositionTypes[0];\n'
    return s


def run(ps, directory):
    src = probe(ps, True)
    store=re.compile(r'call void @dx.op.bufferStore.i32\([^\n]+?i32 (\d+), i32 0, i32 (-?\d+), i32 (-?\d+), i32 (-?\d+), i32 (-?\d+),')
    results=[]
    for i,(lights,sun) in enumerate(CASES):
        s = src + '[numthreads(1,1,1)] void main(){\n' + scene(i, lights, sun)
        s += f'float3 color=RayMarchAtmosphereViewFixed(float3({.01 if i==14 else 30},0,0),float2(1,1),shadowMap,shadowSampler,identity,0);\n'
        s += 'Results[0]=uint4(asuint(color),0); Results[1]=uint4(shadowCalls,cloudCalls,0,0);}\n'
        f=directory/'probe.hlsl'; ll=directory/'probe.ll'; f.write_text(s, encoding='utf-8')
        subprocess.run([os.environ.get('DXC','dxc'),'-E','main','-T','cs_6_0','-HV','2021','-WX','-O3','-I',HLSL,'-Fo',directory/'out.dxil','-Fc',ll,f],check=True)
        rows = {int(idx):list(map(int,values)) for idx,*values in store.findall(ll.read_text())}
        assert len(rows)==2, f'case {i}: non-constant result'
        results.append((tuple(rows[0][:3]),tuple(rows[1][:2])))
    return results


# Reference X channel and optimized query budgets for these fixed scenarios. Full RGB is also
# checked against the old shader when a base revision is supplied, including a dynamic Vulkan run.
EXPECTED_X=(.030058,0,.006497,.011662,.006741,.031266,.13,0,.006497,.045738,0,.045738,
            .049320,.051062,.000001,.000326,.052479)
EXPECTED_QUERIES=((10,10),(0,0),(5,0),(4,0),(5,0),(10,10),(0,0),(0,0),(5,0),(10,0),(0,0),
                  (10,0),(19,10),(19,10),(10,10),(6,6),(15,0))


def vulkan(directory, baseline, current):
    import array
    import sys
    assert sys.platform.startswith('linux'), 'Vulkan fixture requires a Linux Vulkan compiler and ICD'
    count=len(CASES)*1024
    harness=(ROOT/'tools/test_unified_field_software_vulkan.cpp').read_text(encoding='utf-8-sig').split('int main() {')[0]
    (directory/'harness.inc').write_text(harness)
    runner=r'''#include "harness.inc"
int main() {
    Harness h; h.Init(); Buffer out;
    constexpr unsigned count=COUNT;
    h.Alloc(out,count*32); h.Bind(4,out);
    for(auto fname:{"base","candidate"}) {
        auto shader=h.Compile((std::string(fname)+".spv").c_str(),"main");
        h.Dispatch({{shader,count/64}});
        std::ofstream f(std::string(fname)+".bin",std::ios::binary);
        f.write(reinterpret_cast<const char*>(out.data),count*32);
        Require(f.good(),"pixel output");
    }
}
'''
    (directory/'run.cpp').write_text(runner.replace('COUNT',str(count)))
    subprocess.run([os.environ.get('CXX','c++'),'-std=c++20','-O2','-I',os.environ.get('VULKAN_INCLUDE','/usr/include'),
                    '-I',str(ROOT/'source'),'run.cpp','-l:libvulkan.so.1','-o','run'],cwd=directory,check=True)
    for ps,tag in ((baseline,'base'),(current,'candidate')):
        s=probe(ps,False)+'[numthreads(64,1,1)] void main(uint3 id:SV_DispatchThreadID){uint c=id.x/1024;\n'
        for i,(lights,sun) in enumerate(CASES):
            s+=f'if(c=={i}){{\n'+scene(i,lights,sun)+'}\n'
        s+=r'''uint2 xy=uint2(id.x % 32,(id.x/32)%32);
        float3 worldEnd=float3(c==14?.01:21+.5*xy.x,(float(xy.y)-15.5)*.25,(float(xy.x)-15.5)*.08);
        float3 rgb=RayMarchAtmosphereViewFixed(worldEnd,float2(xy),shadowMap,shadowSampler,identity,0);
        Results[id.x*2]=uint4(asuint(rgb),0); Results[id.x*2+1]=uint4(shadowCalls,cloudCalls,0,0);}
        '''
        f=directory/'probe.hlsl';f.write_text(s)
        subprocess.run([os.environ.get('DXC','dxc'),'-E','main','-T','cs_6_0','-HV','2021','-WX','-O3',
                        '-spirv','-fspv-target-env=vulkan1.2','-fvk-bind-register','u0','0','4','0',
                        '-I',HLSL,'-Fo',directory/(tag+'.spv'),f],check=True)
    subprocess.run([directory/'run'],cwd=directory,env={**os.environ,'XDG_CACHE_HOME':str(directory/'cache')},check=True)
    frames=[]
    for tag in ('base','candidate'):
        buf=array.array('I')
        with (directory/(tag+'.bin')).open('rb') as f: buf.fromfile(f,count*8)
        frames.append(buf)
    a,b=frames
    # Positive finite scene-linear RGB represented in uint form. Differences up to a few
    # ULP may arise from compiler reassociation. Query budgets must not regress on any ray.
    for frame in frames:
        assert all(frame[j] < 0x7f800000 for j in range(count*8) if j%8 in (0,1,2))
        assert any(frame[0::8])
    peak=max(abs(a[j]-b[j]) for j in range(count*8) if j%8 in (0,1,2))
    assert peak<=16,peak
    sums=[tuple(sum(f[k::8]) for k in (4,5)) for f in frames]
    assert all(b[j]<=a[j] for j in range(count*8) if j%8 in (4,5))
    assert all(y<x for x,y in zip(*sums))
    print('Vulkan:',count,'matched camera rays; peak RGB ULP',peak,'; shadow/cloud helper calls',sums)


def main():
    p=argparse.ArgumentParser()
    p.add_argument('--baseline-ref'); p.add_argument('--vulkan',action='store_true')
    args=p.parse_args()
    if args.vulkan and not args.baseline_ref: p.error('--vulkan requires --baseline-ref')
    current=(HLSL/'AtmosphereGBufferPS.hlsl').read_text(encoding='utf-8-sig')
    with tempfile.TemporaryDirectory() as tmp:
        path=Path(tmp)
        now=run(current,path)
        for (rgb,queries),target_q,target_x in zip(now,EXPECTED_QUERIES,EXPECTED_X):
            assert queries==target_q,(queries,target_q)
            assert abs(struct.unpack('<f',struct.pack('<I',rgb[0]))[0]-target_x)<.0000006,(rgb,target_x)
        print('PASS:',len(now),'folded production-march output and trace-count cases')
        if args.baseline_ref:
            baseline=subprocess.check_output(['git','show',args.baseline_ref+':shader/hlsl/AtmosphereGBufferPS.hlsl'],cwd=ROOT).decode('utf-8-sig')
            before=run(baseline,path)
            peak=max(abs(a-b) for (a3,_),(b3,_) in zip(before,now) for a,b in zip(a3,b3))
            assert peak<=8,peak
            print('peak RGB ULP:', peak,'; shadow/cloud calls', tuple(map(sum, zip(*(v[1] for v in before)))), '->', tuple(map(sum,zip(*(v[1] for v in now)))))
            if args.vulkan: vulkan(path,baseline,current)

if __name__=='__main__': main()
