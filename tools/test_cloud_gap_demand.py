"""A/B the production gap shader and count cloud-shadow queries with runtime-varying inputs.
DXC, CPU Vulkan and VULKAN_INCLUDE are required. GAP_REFERENCE can point to a pre-change shader.
This tests production integration and path logic with analytic shadow lookups, not native frame time.
"""
import array
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
TOOLS = ROOT / 'tools'
HS = ROOT / 'shader/hlsl'
FILE = HS / 'CloudCompositePS.hlsl'
CASES, GRIDS, PIXELS = 32, 3, 512
N = CASES * GRIDS * PIXELS

def function(src, start):
    a = src.index(start)
    return src[a:src.index('\n}', a) + 2]

def fallback_reference(src):
    # Undo just the exact-empty-ray demand gate, leaving the integral and tap schedule intact.
    i = src.index('    // No mass or no scattered sunlight')
    return src[:i] + src[src.index('    CloudShaftPath path =', i):]

def fixture(gap):
    common = (HS/'common.hlsl').read_text(encoding='utf-8-sig')
    medium = (HS/'CloudMedium.hlsli').read_text(encoding='utf-8-sig')
    funcs = [function(common, x) for x in ('float3 SafeNormalizeCommon(', 'float RayleighPhaseCommon(',
            'float HenyeyGreensteinCommon(', 'float AtmosphereDensityCommon(',
            'float3 AtmosphereSingleScatterFromDensityCommon(')]
    helpers = medium[medium.index('struct CloudShaftPath'):medium.index('#endif', medium.index('float CloudShaftTraceVisibility('))]
    needle = '    if (path.count == 0)'
    assert helpers.count(needle)==1
    funcs.append(helpers.replace(needle, '    ++visibilityCalls;\n' + needle))
    funcs.append(function(gap, 'float3 CloudGapScattering(').replace('LightColors[sunIndex]', 'GetSunColor(sunIndex)'))
    return f'#define GAP_CASES {CASES}\n'+(TOOLS/'cloud_gap_demand_fixture.hlsl').read_text().replace('/* PRODUCTION FUNCTIONS */', '\n'.join(funcs))

def main():
    dxc=os.getenv('DXC','dxc')
    after=FILE.read_text(encoding='utf-8-sig')
    before=Path(os.environ['GAP_REFERENCE']).read_text(encoding='utf-8-sig') if 'GAP_REFERENCE' in os.environ else fallback_reference(after)
    with tempfile.TemporaryDirectory(prefix='gap-demand-') as tmp:
        wd=Path(tmp)
        def run(cmd):
            subprocess.run(list(map(str,cmd)),cwd=wd,check=True,env={**os.environ,'XDG_CACHE_HOME':str(wd/'cache')})
        run([dxc,'-T','ps_6_0','-E','main','-Ges','-WX','-O3',FILE,'-Fo','main.dxil'])
        for name, src in [('before',before),('after',after)]:
            (wd/'fixture.hlsl').write_text(fixture(src))
            run([dxc,'-T','cs_6_0','-E','main','-spirv','-fspv-target-env=vulkan1.2','-fvk-use-dx-layout',
                 '-fvk-bind-register','u0','0','4','0','-Ges','-WX','-O3','fixture.hlsl','-Fo',name+'.spv'])
        harness=(TOOLS/'test_unified_field_software_vulkan.cpp').read_text().split('using V3 =')[0]
        (wd/'run.cpp').write_text(harness+r'''
int main(){
    Harness h; h.Init(); Buffer out; h.Alloc(out,COUNT*32); h.Bind(4,out);
    for(const std::string name:{"before","after"}){
        auto p=h.Compile((name+".spv").c_str(),"main"); h.Dispatch({{p,COUNT/64}});
        std::ofstream raw(name+".bin",std::ios::binary); raw.write(static_cast<char*>(out.data),COUNT*32);
        Require(raw.good(),"write failed");
    }
}
'''.replace('COUNT',str(N)))
        run([os.getenv('CXX','c++'),'-std=c++17','-O2','-Wall','-Wextra','-Werror','-pedantic',
             '-I'+os.getenv('VULKAN_INCLUDE','/usr/include'),'-I'+str(ROOT/'source'),'run.cpp','-l:libvulkan.so.1','-o','run'])
        run([wd/'run'])
        results=[]
        for name in ('before','after'):
            vals=array.array('I')
            with (wd/(name+'.bin')).open('rb') as f:
                vals.fromfile(f,8*N)
            results.append(vals)
    old,new=results
    empty=set(range(1,10))|{14,15,27}
    skipped={18,19,20,21,22,23}
    calls=[0]*3
    for i in range(N):
        mode=(i//PIXELS)%CASES
        a,b=old[8*i:8*i+8],new[8*i:8*i+8]
        assert a[:3]==b[:3], (i,mode,a[:3],b[:3])
        if mode in empty:
            assert all((k&0x7fffffff)==0 for k in a[:3]) and a[5]>0 and (a[6]>0 or a[7]>0)
            for j in range(3): calls[j]+=a[5+j]
            assert all(c==0 for c in b[5:]), (mode,b[5:])
        elif mode in {28,29,30}:
            # Compare even nonfinite outputs from out-of-range supplied settings. These
            # deliberately invalid fixtures are not representative lighting or budgets.
            assert b[5]<=a[5] and b[6]<=a[6] and b[7]<=a[7]
        elif mode in skipped:
            assert a[5:]==b[5:]==array.array('I',[0,0,0])
            if mode==19: assert a[3]==b[3]==0, 'invalid sun index was read'
        else:
            assert a[4:]==b[4:] and (mode==26 or a[5]>0), (mode,a,b)
            if mode not in {26}:
                assert any((k&0x7fffffff)!=0 for k in b[:3]), (mode,b)
    print(f'PASS {N} rays, {3*N} RGB words identical (including signs); empty-ray visibility/direct/grid {calls} -> 0; active budgets unchanged')

if __name__ == '__main__':
    main()
