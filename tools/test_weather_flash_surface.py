"""Native strike-light packet and shader guard/finite shadow-ray probes (no DX12 runtime required)."""
from pathlib import Path
import os, re, subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
SH = ROOT/'shader/hlsl'
def between(s,start,end):
    a=s.index(start)
    return s[a:s.index(end,a)]
def run(*args,**kw):
    subprocess.run(list(map(str,args)),check=True,**kw)
def main():
  with tempfile.TemporaryDirectory(prefix="weather-flash-") as d:
    wd=Path(d)
    cc=os.environ.get('CXX','c++'); dxc=os.environ.get('DXC','dxc')
    flags=['-std=c++20','-Wall','-Wextra','-Werror','-I'+str(ROOT/'source')]
    run(cc,*flags,ROOT/'tools/weather_flash_surface_fixture.cpp','-o',wd/'anchors'); run(wd/'anchors')
    native=(ROOT/'source/rendering/lightingresources.cpp').read_text('utf-8-sig')
    append=between(native,'    UINT flashCount = 0;', '    const UINT slotsPerTile =')
    (wd/'record.cpp').write_text(r'''
#include "rendering/weatherflashsurface.h"
#include <cassert>
#include <cstdio>
#include <vector>
using UINT=unsigned;
struct XMFLOAT3 {float x{},y{},z{};};
struct F {float x{},y{},z{},w{};};
struct XMUINT4 {UINT x{},y{},z{},w{};};
enum class LightType:UINT {Point=1,Capsule=5};
struct LightComponent {LightType Type{};float Range{};};
namespace LightInstanceBuilder {struct Input {XMUINT4 TileBounds,Metadata;};}
bool rt=true, onscreen=true, tile=true, flag=false, issued=false;
unsigned valid=512,mode=0;
namespace RenderQuality {
Science::WeatherLightning::StrikeGpu s{};
unsigned GetWeatherWorldFlags(){return valid;}
float GetWeatherMetersPerUnit(){return 2;}
auto GetWeatherObserverWorld(){return XMFLOAT3{20,2,50};}
const auto& GetWeatherLightning(){return s;}
}
namespace Raytracing {
bool UsesRaytracedShadows(){return rt;}
void SetLightShadowFlag(UINT slot,bool v){assert(slot==2);flag=v;}
}
bool calculateTileBounds(const LightComponent& p,const XMFLOAT3&,UINT& a,UINT& b,UINT& c,UINT& d){
 assert(p.Type==LightType::Point && p.Range>0);a=1;b=2;c=6;d=9;return onscreen;
}
struct Prefix {bool TryAdd(const XMUINT4&,UINT){return tile;}} physicalPrefix;
int main() {
 auto &s=RenderQuality::s; s.Signal={1,1,0,1};s.Start[0].y=550;s.End[8].y=-50;
 s.Start[3]={120,350,80,.3f};s.End[3]={140,290,90,.4f};
 for (mode=0;mode<12;++mode){
 unsigned lightCount=2,g_kMAX_SHADER_LIGHTS=160,selectedPhysicalLights=2;
 unsigned screenLightBudget=32,physicalTileLightBudget=8;float deferredLightStrength=1;
 valid=512;rt=onscreen=tile=true;flag=false;s.Signal.x=1;
 if(mode==1)lightCount=0;if(mode==2)screenLightBudget=2;
 if(mode==3)g_kMAX_SHADER_LIGHTS=2;if(mode==4)physicalTileLightBudget=0;
 if(mode==5)deferredLightStrength=0;if(mode==6)valid=0;if(mode==7)rt=false;
 if(mode==8)s.Signal.x=.4f;if(mode==9)onscreen=false;if(mode==10)tile=false;
 if(mode==11)valid=256;
 struct {F LightPositionTypes[4],LightDirections[4],LightColors[4],LightFlags[4],LightShadowData[4];} constants{};
 struct {unsigned GpuVisibleLights=2,GpuPhysicalLights=2;} g_LightGridStats;
 std::vector<LightInstanceBuilder::Input> lightInstances;
''' + append + r'''
 assert((flashCount!=0)==(mode==0));assert((!lightInstances.empty())==(mode==0));assert(flag==(mode==0));
 assert(!constants.LightPositionTypes[0].w && !constants.LightPositionTypes[1].w);
 assert(g_LightGridStats.GpuVisibleLights==2+flashCount && g_LightGridStats.GpuPhysicalLights==2+flashCount);
 if (!flashCount) {assert(constants.LightPositionTypes[2].w==0);continue;}
 auto v=constants.LightPositionTypes[2];assert(v.w==6 && v.x==85 && v.y==162 && v.z==92.5f);
 auto m=lightInstances[0].Metadata;assert(m.x==2 && m.y==0 && m.z==8 && m.w==0);
 assert(constants.LightFlags[2].z==0 && constants.LightShadowData[2].x==-1 && constants.LightDirections[2].w>0);
 }
 puts("12 native light packet/slot/budget/tiling gates passed");
}
''',encoding='utf-8')
    run(cc,*flags,'-Wno-misleading-indentation',wd/'record.cpp','-o',wd/'record'); run(wd/'record')
    common=(SH/'common.hlsl').read_text('utf-8-sig')
    surface=(SH/'SurfaceLighting.hlsli').read_text('utf-8-sig')
    guard=between(surface,'    const bool weatherFlash =','    float3 singleDir;')
    generic=between(common,'    if (lightType == 6)','    if (lightType == 0)')
    blocked=between(surface,'    if (weatherFlash && !any(shadowVisibility','    float3 singleColor')
    segment=between(common,'        if (LightPositionTypes[index].w == 6.0f)','        return TraceSceneLocalShadowColor')
    for rt in (False,True):
        frag=r'''
static float4 SceneRayFlags,SceneRayParameters;
static uint4 SceneShadowLights[160];
static float4 LightPositionTypes[160];
static float gPlane;
#define MAX_SHADER_LIGHTS 160
void Guard(float4 lightPositionType,int cbIndex, bool decalLight,float visibilityOverride,inout float result){
''' +guard+r'''
 result=lightPositionType.w;
}
void Generic(int lightType,inout float attenuation){
''' +generic+r'''
}
void Accum(bool weatherFlash,float3 shadowVisibility,inout uint writes){
''' +blocked+r'''
 ++writes;
}
float3 SceneShadowOrigin(float3 p,float3 n,float3 l){return p+n*SceneRayParameters.y;}
float3 TraceSceneShadowRayColor(RayDesc ray){
 float t=(gPlane-ray.Origin.y)/ray.Direction.y;
 return t>=ray.TMin && t<=ray.TMax ? 0 : 1;
}
float3 Visibility(uint index,float3 worldPos,float3 normal,float3 lightDir){
''' +segment+r'''
 return 1;
}
RWStructuredBuffer<uint> R:register(u0);
[numthreads(1,1,1)] void main(){
 uint bad=0;SceneRayFlags=1; SceneRayParameters=float4(16,.02,0,0);
 LightPositionTypes[2]=float4(0,1200,0,6);SceneShadowLights[2].x=1;
 [unroll] for(int i=0;i<9;++i){
   float4 marker=float4(0,0,0,6);int slot=i==4?-1:2;float outType=0;
   SceneRayFlags=float4(i!=1,i!=2,i!=3,1);SceneShadowLights[2].x=i!=5;
   if(i==8) marker.w=1;
   Guard(marker,slot,i==6,i==7?1:-1,outType);
#ifdef SHADER_RAYTRACING
   bad+=outType!=((i==0 || i==8)?1:0);
#else
   bad+=outType!=(i==8?1:0);
#endif
 }
 float reject=1,plain=1;Generic(6,reject);Generic(1,plain);bad+=(reject!=0 || plain!=1);
 // A roof at 3m and a ridge at 800m both occlude the 1200m source; geometry behind it does not.
 [unroll] for(int k=0;k<5;++k){gPlane=k==0?3:k==1?800:k==2?1201:k==3?-10:3000;
   bad+=any(Visibility(2,0,float3(0,1,0),float3(0,1,0))!=(k<2?0:1));}
 uint n=0;Accum(true,0,n);bad+=(n!=0);Accum(true,float3(0,.2,0),n);bad+=(n!=1);Accum(false,0,n);bad+=(n!=2);
 R[0]=bad;
}
'''
        file=wd/'test.hlsl';file.write_text(frag)
        run(dxc,'-E','main','-T','cs_6_5','-O3','-Ges','-WX',*(['-DSHADER_RAYTRACING=1'] if rt else []),file,'-Fo',wd/'test.dxil','-Fc',wd/'test.asm')
        asm=(wd/'test.asm').read_text()
        stores=[i for i in asm.splitlines() if 'call void @dx.op.rawBufferStore.i32' in i]
        assert len(stores)==1 and re.search(r'i32 0, i32 undef, i32 undef, i32 undef, i8 1,',stores[0]),stores
    print('36 DXC-folded production raster/DXR guard, full-segment shadow, dark weight & generic fallback cases passed')
if __name__=='__main__':main()
