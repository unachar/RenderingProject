"""Cross-check WeatherField's double precision observer queries against the actual DXC
weather-band shader on a CPU Vulkan ICD, including remote storms with a dry observer.
Requires C++17, DXC, Vulkan headers/loader and Vulkan 1.2 CPU ICD (e.g. llvmpipe).
"""
from pathlib import Path
import math
import os
import struct
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SH = ROOT / 'shader/hlsl'
KERNEL = r'''
#include "WeatherBand.hlsli"
struct Query { float4 a,b; uint2 identity; float2 dxz; float2 reference; uint cat,pad; };
StructuredBuffer<Query> Items:register(t1);
RWStructuredBuffer<float2> Output:register(u4);
[numthreads(64,1,1)] void Evaluate(uint id:SV_DispatchThreadID) {
    Query q=Items[id];
    Output[id]=float2(WeatherRainBandAmount(q.dxz,q.a,q.b,q.identity),
                      q.b.w * WeatherRainBandWeight(q.dxz,q.a,q.b,q.identity));
}
'''
RUNNER = r'''
int main() {
    std::ifstream f("in.bin",std::ios::binary|std::ios::ate);
    const std::streamsize size=f.tellg(); Require(size>0 && size%4096==0,"invalid queries");
    Harness h; h.Init();
    Buffer in,out; h.Alloc(in,size); h.Alloc(out,size/8);
    f.seekg(0); f.read(static_cast<char*>(in.data),size); Require(bool(f),"reading inputs");
    h.Bind(1,in); h.Bind(4,out); auto pipeline=h.Compile("fx.spv","Evaluate");
    h.Dispatch({{pipeline,static_cast<unsigned>(size/4096)}});
    std::ofstream raw("out.bin",std::ios::binary);
    raw.write(static_cast<char*>(out.data),size/8); Require(bool(raw),"writing results");
}
'''

def main():
    with tempfile.TemporaryDirectory(prefix='weather-band-') as temp:
        wd = Path(temp)
        def run(*args):
            subprocess.run(list(map(str, args)), check=True, cwd=wd,
                           env={**os.environ, 'XDG_CACHE_HOME': str(wd / 'cache')})
        cxx = os.getenv('CXX', 'c++')
        flags = ['-std=c++17', '-O2', '-Wall', '-Wextra', '-Werror', '-pedantic', '-I'+str(ROOT/'source')]
        run(cxx,*flags,ROOT/'tools/weather_band_probe.cpp','-o','probe')
        run(wd/'probe','in.bin')
        dxc=os.getenv('DXC','dxc')
        (wd/'fixture.hlsl').write_text(KERNEL)
        args=['-T','cs_6_0','-E','Evaluate','-I',SH,'-O3','-WX','-Ges','fixture.hlsl']
        run(dxc,*args,'-Fo','fx.dxil')
        run(dxc,*args,'-spirv','-fspv-target-env=vulkan1.2',
            '-fvk-bind-register','t1','0','1','0','-fvk-bind-register','u4','0','4','0','-Fo','fx.spv')
        prefix=(ROOT/'tools/test_unified_field_software_vulkan.cpp').read_text().split('using V3 =')[0]
        (wd/'test.cpp').write_text(prefix+RUNNER)
        run(cxx,*flags,'-I'+os.getenv('VULKAN_INCLUDE','/usr/include'),'test.cpp','-l:libvulkan.so.1','-o','test')
        run(wd/'test')
        rows=list(struct.iter_unpack('<48xffII',(wd/'in.bin').read_bytes()))
        actual=list(struct.iter_unpack('<ff',(wd/'out.bin').read_bytes()))
    assert len(rows)==len(actual)>0
    peak=[0.]*4; rms=[0.]*4; count=[0]*4; leaks=0; prev=None; pair_drift=0.
    for (r,s,g,_),(a,b) in zip(rows,actual):
        assert all(math.isfinite(v) and 0<=v<=1 for v in (a,b))
        error=max(abs(r-a),abs(s-b)); peak[g]=max(peak[g],error); rms[g]+=error**2; count[g]+=1
        if g==3:
            if prev is None: prev=(a,b,r,s)
            else:
                assert (r,s)==prev[2:]
                pair_drift=max(pair_drift,abs(a-prev[0]),abs(b-prev[1])); prev=None
        leaks+=int((r==0 and a>1.e-4) or (s==0 and b>1.e-4))
    for name,p,m,n in zip(('camera','near <=8km/axis','far <=96km/axis','same target / moving observer'),peak,rms,count):
        print(f'{name}: n={n}, max |error|={p:.8g}, RMS={math.sqrt(m/n):.8g}')
    # Absolute intensity error in [0,1], not a relative error on arbitrarily faint tails.
    assert peak[0]<2e-5 and peak[1]<8e-5 and peak[2]<2.5e-3 and peak[3]<4.e-4 and leaks==0,(peak,leaks)
    assert prev is None and pair_drift<4.e-4,pair_drift
    print(f'{count[3]//2} matched moving-camera pairs; max viewpoint drift {pair_drift:.8g}.')
    print(f'{len(rows)} GPU points match native field (rain + snow); no dry-reference leaks above 1e-4.')

if __name__=='__main__': main()
