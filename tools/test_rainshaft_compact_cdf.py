"""Run real production rain integrals and camera rays on CPU Vulkan. Compare HDR/tau
and the number of compact primitive calls against the pre-specialization integral.
This is a work-count test, not a GPU frame-time benchmark."""
import os
from pathlib import Path
import struct
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SH = ROOT / 'shader/hlsl'

# Independent fallback: both endpoints always evaluated, including constant and
# linear pieces of the primitive. The cross-cell integration is shared unchanged.
REFERENCE = """    float l = RainShaftPrimitive(lo-li,left);
    if (li == ri)
        return saturate((RainShaftPrimitive(hi-ri,left)-l)*lerp(1,.26/left.x,coarse)/span);

"""

KERNEL = r"""
#include "Rain.hlsli"
RWStructuredBuffer<uint4> Out : register(u1);
uint hashBits(uint s) {
    s ^= s >> 16; s *= 0x85ebca6bu; s ^= s >> 13; s *= 0xc2b2ae35u; return s ^ (s >> 16);
}
float rand01(uint s){ return float(hashBits(s)>>8)*(1.0/16777216.); }
[numthreads(64,1,1)]
void Check(uint id: SV_DispatchThreadID){
  uint seed=id/128u, key=id%128u;
  uint2 identity=uint2(hashBits(seed+5461u),hashBits(seed*5191u));
  float3 rd=normalize(float3(.95*(2*rand01(seed+401u)-1),.39*(2*rand01(seed+9u)-1),1.));
  float drift=(seed%3u)*75.;
  float4 a=float4(.6,.8,1./exp2(4.+float(seed%12u)),1.);
  float4 b=float4(rand01(seed)-.5,rand01(seed+13017u)*6.28,rand01(seed+478u)*6.28,0);
  // Neighbouring invocations follow the same physical ray at different depths:
  // clipped bins, starting inside/outside, horizon, dry/wet and narrow/wide bands.
  float3 o=float3(171.*rand01(seed+1u),530.*rand01(seed*7u),591.*rand01(seed+503u));
  float d=key<4 ? 64.*float(key) : 191.+float(key-4)*64.;
  float tau=WeatherRainShaftDepth(o,rd,d,a,b,identity,float2(-60.,950.),drift);
  float3 hdr=WeatherRainShaft(float3(.15,1.78,.37),o,rd,d,a,b,identity,
                               float2(-60.,950.),float3(.62,.19,.83),drift);
  uint work=CALLS;
  // Isolate near-degenerate spans, both Hermite joins, centre offsets, descending
  // chords, partial spans whose unclipped filter footprint crosses several cells.
  int cell=int(seed%17u)-8;
  float2 shape=WeatherRainBandShape(identity.y+asuint(cell),identity.x);
  float x=cell+shape.y+((key%4u)<2 ? 1.:-1.)*shape.x*((key&1u) != 0 ? .30:1.);
  float e=exp2(-22.+float(seed%20u));
  float left=x+e*(float(key%11u)-5.);
  float right=left+((key&8u)!=0? -1.:1.)*e*(1.+float(key%9u));
  float direct=RainShaftBandIntegral(left,right,(key&16u)!=0? 3.:abs(right-left),identity);
  Out[id*2]=uint4(asuint(tau),asuint(hdr));
  Out[id*2+1]=uint4(asuint(direct),work,CALLS-work,0);
}
"""

def run():
    src=(SH/'WeatherRainShaft.hlsli').read_text()
    # Keep a small reference, not a second copy of the raymarch. It replaces the
    # same-cell specialization and leaves all production paths around it intact.
    begin=src.index('    }\n',src.index('if (span < .0002)'))+6
    end=src.index('    float2 right =',begin)
    old=src[:begin]+REFERENCE+src[end:]
    harness=(ROOT/'tools/test_unified_field_software_vulkan.cpp').read_text().split('using V3 =')[0]
    count=65536
    with tempfile.TemporaryDirectory(prefix='shaft-compact-cdf-') as temp:
        wd=Path(temp)
        args=['-E','Check','-T','cs_6_0','-O3','-WX','-Ges','-I',str(SH)]
        def cmd(*v): subprocess.run(list(map(str,v)),cwd=wd,check=True)
        for name,shader in (('old',old),('new',src)):
            for prof in (False,True):
                version=name+str(int(prof))
                hdr=shader
                if prof:
                    body=hdr.index('{',hdr.index('float RainShaftPrimitive('))+1
                    hdr='static uint calls=0;\n'+hdr[:body]+'\n    ++calls;'+hdr[body:]
                (wd/'Rain.hlsli').write_text(hdr)
                (wd/'fixture.hlsl').write_text(KERNEL.replace('CALLS','calls' if prof else '0u'))
                dxc=os.environ.get('DXC','dxc')
                cmd(dxc,*args,'fixture.hlsl','-Fo',version+'.dxil')
                cmd(dxc,*args,'-spirv','-fspv-target-env=vulkan1.2','-fvk-bind-register',
                    'u1','0','4','0','fixture.hlsl','-Fo',version+'.spv')
        (wd/'run.cpp').write_text(harness+r"""
int main() {
    Harness h; h.Init(); Buffer out; h.Alloc(out,NN*32); h.Bind(4,out);
    for(auto ver:{"old0","new0","old1","new1"}) {
        auto p=h.Compile(std::string(ver)+".spv","Check");
        h.Dispatch({{p,NN/64}});
        std::ofstream f(std::string(ver)+".bin",std::ios::binary);
        Require(bool(f.write(static_cast<char*>(out.data),NN*32)),"readback");
    }
}
""".replace('NN',str(count)).replace('std::string(ver)+".spv"','(std::string(ver)+".spv").c_str()'))
        cmd(os.environ.get('CXX','c++'),'-std=c++17','-O2','-I'+os.getenv('VULKAN_INCLUDE','/usr/include'),
            '-I'+str(ROOT/'source'),'run.cpp','-l:libvulkan.so.1','-o','run')
        cmd(wd/'run')
        def load(v): return list(struct.iter_unpack('<5f3I',(wd/(v+'.bin')).read_bytes()))
        old0,new0,old1,new1=map(load,('old0','new0','old1','new1'))
    drift=[max(abs(a[i]-b[i]) for a,b in zip(old0,new0)) for i in range(5)]
    diffs=[sum(a[i]!=b[i] for a,b in zip(old0,new0)) for i in range(5)]
    work=[sum(v[5] for v in rows) for rows in (old1,new1)]
    direct=[sum(v[6] for v in rows) for rows in (old1,new1)]
    print(f'{count} HDR/tau rays + {count} focused integrals; absolute deltas {drift}, changed {diffs}; '
          f'primitive calls on rays {work}; on focused integrals {direct}',flush=True)
    assert min(v[0] for v in new0)==0 and max(v[0] for v in new0)>.4
    assert all(max(abs(v[i]-z[i]) for v,z in zip(one,two))<1e-5
               for one,two in ((old0,old1),(new0,new1)) for i in range(5))
    assert max(drift[:4])<3e-6 and drift[4]<3e-6, 'changed output'
    assert work[1]<work[0]*.92 and direct[1]<direct[0]*.92, 'no material reduction in CDF evaluation'

if __name__=='__main__': run()
