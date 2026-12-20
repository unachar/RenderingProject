"""Software-Vulkan tests of BloomCS rain/snow layer functions against 16x16 pixel integration.
Requires DXC, Vulkan loader and headers, and a CPU Vulkan 1.2 ICD; no native GPU timing.
"""
from pathlib import Path
import array
import math
import os
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SH = ROOT / 'shader/hlsl'
N = 32768

def main():
    with tempfile.TemporaryDirectory(prefix='precip-filter-') as temp:
        wd = Path(temp)
        def run(*args):
            subprocess.run(list(map(str, args)), check=True, cwd=wd,
                           env={**os.environ, 'XDG_CACHE_HOME': str(wd / 'cache')})
        dxc = os.getenv('DXC', 'dxc')
        shader = (SH/'BloomCS.hlsl').read_text(encoding='utf-8-sig')
        for entry in ('BloomDownsample', 'BloomUpsample', 'BloomCombine'):
            run(dxc, '-T', 'cs_6_0', '-E', entry, '-HV', '2021', '-O3', '-WX', '-Ges', '-Fo',
                entry+'.dxil', SH/'BloomCS.hlsl')
        particle = shader[shader.index('// 視差の異なる'):shader.index('// 太陽・月のレンズフレア（物理')]
        shader = '#include "noise.hlsl"\n' + """
static uint2 TestSize;
static float TestTime;
static float TestWind;
#define DestinationSize TestSize
#define Time TestTime
#define WindX TestWind
""" + particle
        (wd/'fixture.hlsl').write_text(shader + r"""
RWStructuredBuffer<float4> Results : register(u1);
float Layer(uint mode,float2 uv,float aspect,float rainScale,float snowScale,float seed) {
    return mode==0 ? RainLayer(float2(uv.x*aspect, uv.y),rainScale,2.6, TestWind*0.25,seed) :
                     SnowLayer(uv,snowScale,0.1,seed,aspect);
}
[numthreads(64,1,1)] void Check(uint id : SV_DispatchThreadID) {
    uint mode=id&1, level=(id/2)%3, res=(id/6)%5;
    uint height=res==0 ? 180 : res==1 ? 360 : res==2 ? 720 : res==3 ? 1080 : 2160;
    uint width = height * 16 / 9;
    float2 pixel=1.0/float2(width,height);
    float aspect=float(width)/height;
    float2 uv=float2(Hash21(float2(id,237)),Hash21(float2(id,51)));
    TestTime=float((id/30)%300)*7.193;
    TestWind=int((id/2)%7)-3;
    float rScale=level==0 ? 70 : level==1 ? 45 : 28;
    float sScale=level==0 ? 26 : level==1 ? 14 : 8;
    float seed=float(level+1);
    TestSize=uint2(width,height);
    float actual=Layer(mode,uv,aspect,rScale,sScale,seed);
    // High-res evaluation approaches the unfiltered underlying particle. Integrate over
    // the *original* lower-resolution pixel for an independent spatial supersample.
    TestSize=uint2(33554432,16777216);
    float unfiltered=Layer(mode,uv,aspect,rScale,sScale,seed), oracle=0;
    [loop] for(uint y=0;y<16;++y)
        [loop] for(uint x=0;x<16;++x)
            oracle+=Layer(mode,uv+((float2(x,y)+.5)/16.-.5)*pixel,aspect,rScale,sScale,seed);
    // In a late-running scene a gust must not move flakes along the centre scanline
    // by thousands of cells; only their slope changes. Rain tips vanish at a hashed
    // row boundary, including time zero and negative hashed coordinates.
    float invariant;
    TestSize=uint2(width,height);
    if (mode==1) {
        float2 centre=float2(uv.x,0.5);
        TestTime=3590.0f+seed;
        TestWind=-2;
        float beforeGust=Layer(mode,centre,aspect,rScale,sScale,seed);
        TestWind=2;
        invariant=abs(beforeGust-Layer(mode,centre,aspect,rScale,sScale,seed));
    } else {
        TestTime=0;
        float2 edge=float2(uv.x,(int(id%13)-6)/(rScale*.12));
        invariant=Layer(mode,edge,aspect,rScale,sScale,seed);
    }
    Results[id]=float4(actual,unfiltered,oracle/256.,invariant);
}
""")
        run(dxc,'-T','cs_6_0','-E','Check','-I',SH,'-O3','-WX','-Ges','-spirv',
            '-fspv-target-env=vulkan1.2','-fvk-bind-register','u1','0','4','0','fixture.hlsl','-Fo','fx.spv')
        harness=(ROOT/'tools/test_unified_field_software_vulkan.cpp').read_text().split('using V3 =')[0]
        (wd/'test.cpp').write_text(harness+r"""
int main() {
    Harness h; h.Init(); Buffer output; h.Alloc(output,COUNT*16); h.Bind(4,output);
    auto p=h.Compile("fx.spv","Check"); h.Dispatch({{p,COUNT/64}});
    std::ofstream raw("samples.bin",std::ios::binary); raw.write(static_cast<char*>(output.data),COUNT*16);
    Require(raw.good(),"failed to write results");
}
""".replace('COUNT',str(N)))
        run(os.environ.get('CXX','c++'),'-std=c++17','-O2','-Wall','-Wextra','-Werror','-pedantic',
            '-I'+os.getenv('VULKAN_INCLUDE','/usr/include'),'-I'+str(ROOT/'source'),'test.cpp','-l:libvulkan.so.1','-o','test')
        run(wd/'test')
        a=array.array('f')
        with (wd/'samples.bin').open('rb') as f: a.fromfile(f,4*N)
    for i,kind in enumerate(('rain','snow')):
        rows=[a[j*4:j*4+3] for j in range(i,N,2)]
        assert max(a[j*4+3] for j in range(i,N,2)) < 1e-6, kind
        assert all(0<=x<=1.0001 and math.isfinite(x) for row in rows for x in row),kind
        errs=[math.sqrt(sum((r[k]-r[2])**2 for r in rows)/len(rows)) for k in (1,0)]
        mass=[sum(r[k] for r in rows) for k in (0,1,2)]
        print(f'{kind}: pixel RMS against 16x16 reference {errs[0]:.6f} -> {errs[1]:.6f}; '
              f'filtered/unfiltered/reference integrated value {mass[0]:.3f}/{mass[1]:.3f}/{mass[2]:.3f}',flush=True)
        assert errs[0]>0.002 and errs[1] < errs[0]*0.80, (kind,errs)
        assert abs(mass[0]-mass[2]) < .05*mass[2], (kind,mass)
    print(f'{N} Vulkan particle samples, {N*256} reference subpixels at 180p–2160p; 3 strict DXIL entries passed.')

if __name__=='__main__': main()
