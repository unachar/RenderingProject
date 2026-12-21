"""Validate exact masked/transmission shadow mip and texel selection for all D3D12 texture extents.
Software Vulkan exercises the actual production address computation with instrumented SRV dimensions/loads;
no real shadow rays or hardware timing. DXC/VULKAN_INCLUDE configure a local shader toolchain.
"""
import os,re,subprocess,tempfile
from pathlib import Path
ROOT=Path(__file__).resolve().parents[1];TOOLS=ROOT/'tools';SH=ROOT/'shader/hlsl'
OLD='''    const float lod = max(ceil(log2(max((float)max(width, height), 1.0f) / 1024.0f)), 0.0f);
    const uint mip = min((uint)lod, max(levels, 1u) - 1u);
'''
DECL='''
cbuffer Params:register(b0){uint count,fullMode,ix,unused;}
RWStructuredBuffer<uint4> Outputs:register(u0);
static uint lane,baseW,baseH,baseLevels;
struct SeenTexture {
 uint unused;
 void GetDimensions(uint m,out uint w,out uint h,out uint l){w=baseW;h=baseH;l=baseLevels;}
 float4 Load(int3 p){return asfloat(uint4(p,0x12345678u));}
};
static SeenTexture SyntheticViews[1];
#define RSM_TEXTURES SyntheticViews
#define NonUniformResourceIndex(x) 0
'''
ENTRY='''
[numthreads(64,1,1)]void Eval(uint i:SV_DispatchThreadID){
 if(i>=count)return;
 uint dim=1u+(i&16383u),v=i*747796405u+2891336453u;
 uint small=1u+((v>>12u)%dim);baseW=(ix&1u)?small:dim;baseH=(ix&1u)?dim:small;
 baseLevels=(i>>14u)&15u;
 float2 uv=float2((v&65535u)/1015.0f-23.4f,float(v>>16u)*.00003f-.573f);
 if(fullMode!=0u){uint edge=((i/16384u)+ix)%5u;
  if(edge==0u)baseW=0;if(edge==1u)baseH=0;
  if(edge==2u) uv=float2(0,1);
  if(edge==3u) uv=float2(asfloat(0x3f7fffffu),asfloat(0xbf800001u));
  if(edge==4u) uv=float2(123456.5,-12344.0078125);
 }
 Outputs[i]=asuint(RayShadowLoadTexture(0,uv));
}
'''
def test_address():
    source=(SH/'RayShadowMaterial.hlsli').read_text()
    f=source[source.index('float4 RayShadowLoadTexture('):].split('\n}',1)[0]+'\n}\n'
    a=f.index('    const uint longest =');b=f.index('    const uint2 size',a)
    old=f[:a]+OLD+f[b:]
    with tempfile.TemporaryDirectory(prefix='rp-shadow-mip-') as td:
        w=Path(td)
        def run(*args):subprocess.run(list(map(str,args)),cwd=w,check=True,env={**os.environ,'XDG_CACHE_HOME':str(w/'cache')})
        dxc=os.getenv('DXC','dxc')
        for s,code in [('old',old),('now',f)]:
            (w/'mip.hlsl').write_text(DECL+code+ENTRY)
            for mode,prec in [('prod',[]),('strict',['-Gis'])]:
                tag=mode+s
                flags=[dxc,'-T','cs_6_5','-E','Eval','-O3','-WX','-Ges','-HV','2021',*prec]
                run(*flags,'mip.hlsl','-Fo',tag+'.dxil','-Fc',tag+'.ll')
                ll=(w/(tag+'.ll')).read_text()
                assert bool(re.search(r'@dx.op.unary.f32\(i32 23,',ll))==(s=='old')
                assert ('FirstbitHi(value)' in ll)==(s=='now')
                run(*flags,'-spirv','-fspv-target-env=vulkan1.2','-fvk-bind-register','b0','0','0','0',
                    '-fvk-bind-register','u0','0','4','0','mip.hlsl','-Fo',tag+'.spv')
        h=(TOOLS/'test_unified_field_software_vulkan.cpp').read_text().split('using V3 =')[0]
        (w/'run.cpp').write_text('#include <chrono>\n#include <cstdlib>\n'+h+r'''
int main(){try{constexpr uint32_t N=16384u*16;Harness h;h.Init();Buffer cb,data;h.Alloc(cb,16);h.Alloc(data,N*16);
    h.Bind(0,cb);h.Bind(4,data);std::vector<std::array<uint32_t,4>> before(N);uint64_t rows=0;
    for(const char* m:{"prod","strict"}){std::string t(m);
        const auto old=h.Compile((t+"old.spv").c_str(),"Eval"),now=h.Compile((t+"now.spv").c_str(),"Eval");
        for(uint32_t axis=0;axis<2;axis++)for(uint32_t extra=0;extra<2;extra++){
            *cb.As<std::array<uint32_t,4>>()={N,extra,axis,0};h.Dispatch({{old,N/64}});std::memcpy(before.data(),data.data,N*16);
            h.Dispatch({{now,N/64}});Require(!std::memcmp(before.data(),data.data,N*16),"mip, texel, or null behavior changed");
            for(uint32_t i=0;i<N&&!extra;i++){uint32_t w=1u+(i&16383u),levels=i/16384u,lod=0;
                while((1024u<<lod)<w)++lod;
                Require(before[i][2]==std::min(lod,std::max(levels,1u)-1u)&&before[i][3]==0x12345678u,"mip reference");
            }rows+=N;
            if(!extra&&!axis&&t=="prod"&&std::getenv("RAY_SHADOW_MIP_BENCH")){
                std::vector<double> times[2],ratios;
                for(unsigned j=0;j<23;j++){double a[2];for(unsigned k=0;k<2;k++){
                    unsigned v=k^(j&1);auto st=std::chrono::steady_clock::now();h.Dispatch({{v?now:old,N/64}});
                    a[v]=std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-st).count();
                }if(j>=6){times[0].push_back(a[0]);times[1].push_back(a[1]);ratios.push_back(a[1]/a[0]);}}
                for(auto& a:times){std::sort(a.begin(),a.end());}std::sort(ratios.begin(),ratios.end());
                std::printf("llvmpipe 262144 synthetic addresses: %.1f -> %.1f us, paired ratio %.3f\n",times[0][8],times[1][8],ratios[8]);
            }
        }}
    std::printf("PASS %llu identical texel/mip or null outputs; extents 1..16384; 0..15 reported mips; axes, NPOT/edges and wrapped UVs.\n",(unsigned long long)rows);
}catch(const std::exception&e){std::fprintf(stderr,"%s\n",e.what());return 1;}}
''')
        run(os.getenv('CXX','c++'),'-std=c++20','-O2','-Wall','-Wextra','-Werror','-I'+str(ROOT/'source'),
            '-I'+os.getenv('VULKAN_INCLUDE','/usr/include'),'run.cpp','-l:libvulkan.so.1','-o','run')
        run(w/'run')
if __name__=='__main__':test_address()
