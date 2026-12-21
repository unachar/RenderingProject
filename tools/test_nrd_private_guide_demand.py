"""Production DXIL primary kernels + old/new software SPIR-V visibility / guide / ray-request parity.
The software probe executes the full trace kernel math. G-buffer values and ray hit answers are
deterministic substitutes (no hardware DXR); NRD guide packing is from the actual configured SDK.
NRD_SDK, DXC, VULKAN_INCLUDE are optional; NRD_PRIVATE_BASELINE may name a git revision.
"""
from pathlib import Path
import os,re,shutil,subprocess,tempfile
ROOT=Path(__file__).resolve().parents[1];HLSL=ROOT/'shader/hlsl';TOOLS=ROOT/'tools'
CPP=r'''
struct Args{float inverse[16],sun[4];uint32_t extent[4];float dist[4];uint32_t modes[4];float view[16],jitter[4],stability[4];};
struct Row{float vis[2],motion[2],normal[4],z,pen,ao;uint32_t key,n;};static_assert(sizeof(Row)==52);
int main(){try{
    constexpr uint32_t W=125,H=47,N=W*H;Harness h;h.Init();Buffer cb,buffer;
    h.Alloc(cb,sizeof(Args));h.Bind(0,cb);h.Alloc(buffer,sizeof(Row)*N);h.Bind(4,buffer);
    uint64_t before=0,after=0,live=0,requests=0;std::vector<Row> ref(N);
    for(const char* mode:{"prod","strict"}){std::string m(mode);
        auto old=h.Compile((m+"old.spv").c_str(),"main"),now=h.Compile((m+"new.spv").c_str(),"main");
        for(uint32_t i=0;i<128;++i){
            auto& c=*cb.As<Args>();c={};c.extent[0]=W;c.extent[1]=H;c.extent[2]=1+i%8;c.extent[3]=i*37;
            c.sun[0]=.12f;c.sun[1]=.92f;c.sun[2]=.36f;c.sun[3]=i&1?1.f:0.f;
            c.modes[0]=i>>1&1;c.modes[1]=i>>2&1;c.modes[2]=(i>>3&1)|((i>>4&1)<<1)|((i>>5&1)<<2);
            c.modes[3]=std::bit_cast<uint32_t>(i%3==0?.6f:50000.f);
            c.dist[0]=43;c.dist[1]=2;c.dist[2]=.015f;c.dist[3]=i%3==0?0.f:.009f;
            for(unsigned k=0;k<4;k++){c.inverse[k*5]=1;c.view[k*5]=1;}
            c.inverse[8]=.4f;c.inverse[14]=.18f;c.inverse[15]=i%3?.01f:1.f;
            c.jitter[0]=.2f;c.jitter[3]=-.3f;c.stability[0]=float(i&64?1:0);
            c.stability[1]=float((i+i/3)%5!=0);c.stability[2]=float((i+i/5)%3!=0);
            bool sun=(c.modes[2]&1)&&c.modes[0]&&c.sun[3]>.5f,ao=(c.modes[2]&1)&&c.modes[1];
            for(unsigned curr=0;curr<2;++curr){
                for(uint32_t k=0;k<N;k++){auto& o=buffer.As<Row>()[k];o={};o.pen=-7321.f;o.ao=-8512.f;}
                h.Dispatch({{curr?now:old,(N+63u)/64u}});auto* rows=buffer.As<Row>();
                if(!curr)std::copy_n(rows,N,ref.begin());
                else for(uint32_t k=0;k<N;k++){const auto &a=ref[k],&b=rows[k];
                    Require(!std::memcmp(&a,&b,9*4),"visibility or shared NRD guide changed");
                    Require(a.n==b.n && a.key==b.key,"ray request count, sequence or direction changed");
                    Require(a.pen!=-7321.f&&a.ao!=-8512.f,"baseline did not write");
                    Require(sun?std::memcmp(&a.pen,&b.pen,4)==0:b.pen==-7321.f,"sun-private guide changed");
                    Require(ao?std::memcmp(&a.ao,&b.ao,4)==0:b.ao==-8512.f,"AO-private guide changed");
                    before+=2;after+=sun+ao;live+=sun&&ao;requests+=b.n;
                }
            }
        }
    }
    Require(after<before&&live>0&&requests>0,"incomplete signal matrix");
    std::printf("PASS %llu lanes; %llu private writes -> %llu; %llu both-active lanes; %llu ray requests preserved.\n",
        (unsigned long long)(before/2),(unsigned long long)before,(unsigned long long)after,
        (unsigned long long)live,(unsigned long long)requests);
}catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 1;}}
'''
STUB=r'''
struct Record{float2 vis,motion;float4 normal;float z,pen,ao;uint key,n;};
RWStructuredBuffer<Record> Result:register(u0);
static uint gIndex,gKey,gCount;
static const uint RAY_TELEMETRY_SHADOW=0u,RAY_TELEMETRY_AO=1u;
float value(uint x){return (SampleHash(x^gIndex)&65535u)/65535.0f;}
float depthInput(){return gIndex%8u ? .000001f+value(7):0.0f;}
float4 normalInput(){return float4(value(1),value(2),value(3),float(int(gIndex%5u)-1));}
float4 materialInput(){return float4(value(20),value(14),value(92),1);}
float4 velocityInput(){return float4(0,0,value(901)-.5f,value(510)-.5f);}
float TraceHitDistance(float3 origin,float3 dir,float distance,bool closest=false,uint mask=1u,uint telemetry=0u,float tMinOverride=-1.f){
    uint3 a=asuint(origin),b=asuint(dir);
    uint k=SampleHash(a.x)^SampleHash(a.y)^SampleHash(a.z)^SampleHash(b.x)^SampleHash(b.y)^SampleHash(b.z)
        ^SampleHash(asuint(distance))^SampleHash(asuint(tMinOverride))^((uint)closest<<19u)^mask^(telemetry<<17u);
    gKey=SampleHash(gKey^k);++gCount;
    return ((k^gIndex)&3u)==0u ? 65504.0f:value(k)*distance;
}
'''

def main():
    source=(HLSL/'RaytracingCS.hlsl').read_text()
    before=source.replace('const bool writeSunGuide = (Features.z & 1u) != 0u && sunActive;','const bool writeSunGuide = true;').replace(
        'const bool writeAmbientGuide = (Features.z & 1u) != 0u && Features.y != 0;','const bool writeAmbientGuide = true;')
    revision=os.getenv('NRD_PRIVATE_BASELINE')
    if revision:before=subprocess.check_output(['git','show',revision+':shader/hlsl/RaytracingCS.hlsl'],cwd=ROOT).decode('utf-8-sig')
    assert before!=source
    host=(ROOT/'source/rendering/raytracing.cpp').read_text()
    assert 'const bool denoise = g_Settings.Denoise && UsesRaytracedShadows() && g_SunDirection.w > 0.5f;' in host
    assert 'if (g_Settings.Denoise && UsesRaytracedAmbientOcclusion() &&' in host
    assert 'NrdDenoiser::IsCompiled() && g_Settings.Denoise' in host
    assert 'for (UINT index = 0; index < 3; ++index)' in host[host.index('bool Raytracing::GetNrdGuides'):]
    assert 'guides[3].' not in (ROOT/'source/rendering/rayreflections.cpp').read_text()
    sdk=Path(os.getenv('NRD_SDK',ROOT/'External/NRD/sdk'))
    with tempfile.TemporaryDirectory(prefix='nrd-private-') as td:
        wd=Path(td)
        def run(*a):subprocess.run(list(map(str,a)),cwd=wd,check=True,env={**os.environ,'XDG_CACHE_HOME':str(wd/'cache')})
        inc=wd/'layout/shader/hlsl';inc.mkdir(parents=True);sdkinc=wd/'layout/External/NRD/sdk/Shaders';sdkinc.mkdir(parents=True)
        for f in ('NRD.hlsli','NRDConfig.hlsli'):shutil.copyfile(sdk/'Shaders'/f,sdkinc/f)
        flags=['-T','cs_6_5','-HV','2021','-E','main','-O3','-Ges','-WX','-I',HLSL,'-I',inc]
        dxc=os.getenv('DXC','dxc');src=wd/'probe.hlsl'
        for label,body in [('old',before),('new',source)]:
            src.write_text(body)
            for flag in (0,1):
                for tele in (0,1):
                    run(dxc,*flags,'-DUSE_NRD='+str(flag),'-DENABLE_RAY_TELEMETRY='+str(tele),src,'-Fo','primary.dxil')
            cb=body[body.index('cbuffer RaytracingConstants'):body.index('#include "../../source/rendering/stablesampling.h"')]
            middle=body[body.index('float Random('):body.index('#include "RayTelemetry.hlsli"')]
            fn=body[body.index('[numthreads(8, 8, 1)] void main('):body.index('#if USE_NRD\nbool InDenoiseRange')]
            s=fn.replace('[numthreads(8, 8, 1)]','[numthreads(64, 1, 1)]').replace('uint2 pixel = dispatchId.xy;',
                'gIndex=dispatchId.x;uint2 pixel=uint2(gIndex%ExtentSamples.x,gIndex/ExtentSamples.x);gKey=0;gCount=0;')
            for res,field in [('Visibility','vis'),('NrdMotion','motion'),('NrdNormalRoughness','normal'),('NrdViewZ','z'),('NrdPenumbra','pen'),('NrdAmbient','ao')]:
                s=s.replace(res+'[pixel]', 'Result[gIndex].'+field)
            for res in ('Depth','Normal','Velocity','Material'):s=s.replace(res+'.Load(int3(pixel, 0))',res.lower()+'Input()')
            s=s.replace('float depth = depthInput();','float depth = depthInput();Result[gIndex].key=0;Result[gIndex].n=0;')
            s=s[:s.rindex('}')]+ 'Result[gIndex].key=gKey;Result[gIndex].n=gCount;\n}'
            # Keep the actual STBN sequence computation, supply a deterministic sample table.
            stbn=(HLSL/'Stbn.hlsli').read_text().replace('ByteAddressBuffer StbnSamples : register(t0, space16);',
                'struct StbnInput {uint dummy;uint Load(uint a){return a? SampleHash(a):1u;}};static StbnInput StbnSamples;')
            probe=cb+'#include "../../source/rendering/stablesampling.h"\n#include "../../External/NRD/sdk/Shaders/NRD.hlsli"\n#include "RayShadowDifferentials.generated.hlsli"\n'+stbn+middle+STUB+s
            src.write_text(probe)
            for mode,prec in [('prod',[]),('strict',['-Gis'])]:
                run(dxc,*flags,*prec,'-DUSE_NRD=1','-spirv','-fspv-target-env=vulkan1.2','-fvk-use-dx-layout',
                    '-fvk-bind-register','u0','0','4','0','-fvk-bind-register','b0','0','0','0',src,'-Fo',mode+label+'.spv')
        h=(TOOLS/'test_unified_field_software_vulkan.cpp').read_text().split('using V3 =')[0]
        (wd/'test.cpp').write_text('#include <bit>\n'+h+CPP)
        run(os.getenv('CXX','c++'),'-O2','-std=c++20','-Wall','-Wextra','-Werror','-I'+str(ROOT/'source'),
            '-I'+os.getenv('VULKAN_INCLUDE','/usr/include'),'test.cpp','-l:libvulkan.so.1','-o','run')
        run(wd/'run')
if __name__=='__main__':main()
