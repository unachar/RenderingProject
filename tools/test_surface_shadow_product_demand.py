"""Check actual Forward+/Deferred shadow composition with deterministic backend responses.
Compares 4 permutations, including DXR, on a software Vulkan CPU device; work counts are
backend invocations, not a hardware ray count or an RTX time. The scene inputs may have any
IEEE pattern; shadow backends return valid finite nonnegative visibility/transmittance.
"""
import argparse
import array
import os
from pathlib import Path
import re
import subprocess
import tempfile

ROOT=Path(__file__).resolve().parents[1]
SH=ROOT/"shader/hlsl"
COUNT=32768
DECL=r"""
static uint lane;
static uint4 callsA,callsB;
uint mixU(uint v){v^=v>>16;v*=0x7feb352du;v^=v>>15;v*=0x846ca68bu;return v^(v>>16);}
uint gen(uint k){return mixU(lane+0x9e3779b9u*k);}
float fraction(uint k){return (gen(k)&7u)/7.0f;}
float3 spectrum(uint k){
    switch(gen(k)%7u){
        case 0: case 1:return 0;
        case 2:return 1;
        case 3:return float3(fraction(k+1),0,0);
        default:return float3(fraction(k+1),fraction(k+2),fraction(k+3));
    }
}
float3 SampleRasterSurfaceShadow(int i,float3 p,float3 dx,float3 dy,float3 n,float3 l,int r){
    ++callsA.x;return spectrum(41);}
float SampleContactShadow(float3 p,float3 n,float3 l){++callsA.y;return fraction(51);}
float3 TraceSceneSunTransmittance(float3 p,float3 n,float3 l){++callsA.w;return spectrum(61);}
float SampleDistanceFieldShadow(float3 p,float3 n,float3 l){++callsB.x;return fraction(71);}
int CloudSunIndex(){return (gen(72)&3u)!=0u?1:-1;}
float CloudSunVisibility(float3 p){++callsB.y;return fraction(73);}
float HeightFogLightTransmittance(float3 p,float3 d){++callsB.z;return fraction(74);}
struct VisibilityTexture{
    uint unused;
    void GetDimensions(out uint w,out uint h){w=32;h=32;}
    float4 SampleLevel(uint unusedSampler,float2 xy,int lod){++callsA.z;return fraction(54);}
};
static VisibilityTexture RaytracedVisibility;
static uint TextureSampler;
static float3 g_PomShadowOffset,g_PomShadowOffsetDx,g_PomShadowOffsetDy;
static float4 SceneRayFlags;
"""
ENTRY=r"""
RWStructuredBuffer<uint4> Results:register(u0);
[numthreads(64,1,1)] void main(uint3 id:SV_DispatchThreadID) {
    lane=id.x;int i=1; int shadowFilterRadius=2;
    float3 worldPos=0,worldPosDx=0,worldPosDy=0,normal=float3(0,1,0),singleDir=normal;
    float2 pixelPosition=1.0f;
    bool decalLight=(gen(2)&7u)==0u,directionalShadow=(gen(3)&3u)!=0u;
    bool useRayShadow=!decalLight && directionalShadow && ((gen(4)&1u)!=0u);
#ifdef MEGALIGHTS_FORWARD
    useRayShadow=false;
#endif
    SceneRayFlags.x=gen(5)&1u;
    float3 shadowVisibility=spectrum(10);
    switch(lane&31u){
        case 0:shadowVisibility=asfloat(0x80000000u);break; // negative zero (all later factors >=0)
        case 1:shadowVisibility=float3(0,asfloat(1u),0);break; // smallest positive subnormal
        case 2:shadowVisibility=float3(0,asfloat(0x34000000u),0);break;
        case 3:shadowVisibility=float3(0,-0.25f,0);break; // not a zero shortcut
        case 4:shadowVisibility=float3(0,asfloat(0x7fc00420u),0);break;
        case 5:shadowVisibility=float3(asfloat(0x7f800000u),asfloat(0xff800000u),1);break;
    }
    // Half of the lanes stress arbitrary IEEE inputs. The other half model the
    // actual entry state: visibility starts white unless inline DXR supplied it.
    if ((lane & 64u)==0u) {
#ifdef SHADER_RAYTRACING
        shadowVisibility=!decalLight && !useRayShadow && SceneRayFlags.x>.5f ? spectrum(10):1.0f;
#else
        shadowVisibility=1.0f;
#endif
    }
    uint gate=SurfaceShadowMayTransmit(shadowVisibility);
    @PRODUCTION@
    Results[3*lane]=uint4(asuint(shadowVisibility),gate);
    Results[3*lane+1]=callsA;
    Results[3*lane+2]=callsB;
}
"""

def main():
    ap=argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--baseline-ref",help="Git revision with original shadow composition (otherwise remove only the guards)")
    args=ap.parse_args()
    path=SH/"SurfaceLighting.hlsli"; current=path.read_text(encoding="utf-8-sig")
    helper=re.search(r'^bool SurfaceShadowMayTransmit\(.*?\n}',current,re.M|re.S)[0]
    def block(s):
        s=s[s.index("        // DXR の補助マップ"):]; return s[:s.index("        // POM の凹凸")]
    before=block(subprocess.check_output(["git","show",args.baseline_ref+":shader/hlsl/SurfaceLighting.hlsli"],
                 cwd=ROOT).decode("utf-8-sig")) if args.baseline_ref else block(current).replace(
                     " && SurfaceShadowMayTransmit(shadowVisibility)","").replace("if (SurfaceShadowMayTransmit(shadowVisibility))","if (true)")
    dxc=os.environ.get("DXC","dxc")
    with tempfile.TemporaryDirectory() as temp:
        tmp=Path(temp)
        harness=(ROOT/"tools/test_unified_field_software_vulkan.cpp").read_text().split("int main() {")[0]
        (tmp/"run.cpp").write_text(harness+r"""
int main(int argc,char** argv){
    Harness h;h.Init();Buffer out;h.Alloc(out,48*COUNT);h.Bind(4,out);
    for(int i=1;i<argc;++i){
        const std::string tag=argv[i];auto p=h.Compile((tag+".spv").c_str(),"main");
        h.Dispatch({{p,COUNT/64}});
        std::ofstream dst(tag+".bin",std::ios::binary);dst.write(reinterpret_cast<const char*>(out.data),48*COUNT);
        Require(dst.good(),"readback");
    }
}
""".replace("COUNT",str(COUNT)))
        subprocess.run([os.environ.get("CXX","c++"),"-std=c++20","-O2","-I",os.environ.get("VULKAN_INCLUDE","/usr/include"),
                        "-I",str(ROOT/"source"),"run.cpp","-l:libvulkan.so.1","-o","run"],cwd=tmp,check=True)
        def read(tag):
            buf=array.array("I");buf.frombytes((tmp/(tag+".bin")).read_bytes());assert len(buf)==12*COUNT;return buf
        opts=[]
        for rt in range(2):
            for fw in range(2):
                opts.append((f"{'Forward' if fw else 'Deferred'}{'DXR' if rt else 'Raster'}",
                             (["-DSHADER_RAYTRACING=1"] if rt else [])+(["-DMEGALIGHTS_FORWARD=1"] if fw else [])))
        tags=[]
        for label,defines in opts:
            for name,code in [("old",before),("new",block(current))]:
                tag=label+name;tags.append(tag)
                (tmp/"probe.hlsl").write_text(DECL+helper+ENTRY.replace("@PRODUCTION@",code))
                subprocess.run([dxc,"-spirv","-fspv-target-env=vulkan1.2","-fvk-bind-register","u0","0","4","0",
                                "-Ges","-WX","-Gis","-O3","-T","cs_6_5","-E","main",*defines,
                                "probe.hlsl","-Fo",tag+".spv"],cwd=tmp,check=True)
        subprocess.run([str(tmp/"run"),*tags],cwd=tmp,env={**os.environ,"XDG_CACHE_HOME":str(tmp/"cache")},check=True)
        for label,_ in opts:
            a,b=read(label+"old"),read(label+"new")
            for i in range(COUNT):
                j=12*i
                assert a[j:j+4]==b[j:j+4],(label,i,a[j:j+4],b[j:j+4])
                if (i&64) and (i&31)<=5:assert b[j+3]==int((i&31)!=0),(label,i,b[j+3])
                for k in range(4,11):assert b[j+k]<=a[j+k],(label,i,k)
            pairs=[(sum(a[12*i+k] for i in range(COUNT) if not (i&64)),
                    sum(b[12*i+k] for i in range(COUNT) if not (i&64))) for k in range(4,11)]
            assert pairs[1][0]>pairs[1][1] and pairs[5][0]>pairs[5][1],(label,pairs)
            print(label,": 16384 reachable-entry lanes: raster/contact/denoised/color-rays/distance/cloud/fog",pairs)
        print(f"Matched {len(opts)*COUNT:,} compositions, including mixed RGB, smallest subnormal, signed zeros, NaN and infinity input.")
if __name__=="__main__":main()
