"""Compile the actual HeightFogShader::Build and EvaluateWeather functions with
portable host services. No GPU/DX12 coverage is implied.
"""
from pathlib import Path
import os, shutil, subprocess, tempfile

ROOT = Path(__file__).resolve().parents[1]
MOCK = r"""
#pragma once
#include <cstdint>
using UINT=unsigned;
struct XMFLOAT2 {float x=0,y=0;};
struct XMFLOAT3 {float x=0,y=0,z=0;};
struct XMFLOAT4 {float x=0,y=0,z=0,w=0;};
inline float XMConvertToRadians(float d){return d*.01745329252f;}
struct AtmosphereLut {struct Settings{ float AerialDistanceScale=1; };
static Settings GetSettings(){return {};} static bool IsAerialPerspectiveActive(){return true;}};
struct DayNightCycle {struct Settings{float Hours=17.5f;}; static Settings GetSettings(){return {};} };
namespace Science {struct Air {float SurfaceTemperatureCelsius=25,SurfaceRelativeHumidityPercent=40,
    WindSpeedMetersPerSecond=0,WindDirectionDegrees=0,MetersPerWorldUnit=1,GroundWorldHeight=0;};
struct ScienceEngine { static Air& Atmosphere(){static Air a;return a;} };}
struct RenderQuality {struct Sample{float Fog=0,WindX=0,WindZ=0;}; static inline bool active=false;
static bool HasProceduralWeather(){return active;} static Sample& GetWeatherSample(){static Sample s;return s;} };
struct World { static inline float dt=.125f; static float GetRawDeltaTime(){return dt;} };
"""
TEST = r"""
#include "heightfogconstants.h"
#include "temporalhistorycontext.h"
#include <cstdio>
#include <cstdlib>
#include <cmath>
static unsigned checks;
void check(bool v,const char* why){++checks;if(!v){std::fprintf(stderr,"FAIL: %s\n",why);std::exit(1);}}
bool near(float a,float b){return std::abs(a-b)<= 2e-5f*(1+std::abs(a)+std::abs(b));}
int main(){
    AtmosphereParameters air; air.HeightFogEnabled=true; air.HeightFogWeatherDriven=true;
    air.HeightFogDiurnalRange=0; air.HeightFogBaseHeight=8; air.HeightFogWindSpeed=0;
    air.HeightFogNoiseScale=100; air.HeightFogShaftDistance=320; air.HeightFogMaxDistance=2240;
    const HeightFogShader::FroxelCoverage covered{true,23,45};
    auto& s=RenderQuality::GetWeatherSample(); auto& surface=Science::ScienceEngine::Atmosphere();
    auto build=[&](){return HeightFogShader::Build(air,covered);};
    const auto legacy=build(); s.Fog=1; s.WindX=6; s.WindZ=-8;
    auto off=build();check(off.Params[0].y==legacy.Params[0].y,"procedural off: unchanged extinction");
    RenderQuality::active=true;
    auto high=build();check(high.Params[0].y>10*legacy.Params[0].y,"local dense fog decreases visibility");
    s.Fog=0; check(build().Params[0].y==legacy.Params[0].y,"no local fog preserves physical haze");
    for(float meters : {.01f,.25f,1.f,3.f,10.f,1000.f}){
        surface.MetersPerWorldUnit=meters; surface.GroundWorldHeight=4;
        float prev=1e9f;
        for(unsigned i=0;i<=100;++i){
            s.Fog=i/100.f; const auto c=build(); const auto w=HeightFogShader::EvaluateWeather(air,17.5f);
            check(c.Params[0].x==1,"enabled");
            check(w.VisibilityMeters<=prev && w.VisibilityMeters>=200,"monotone optical weather signal");prev=w.VisibilityMeters;
            check(near(std::exp(-double(c.Params[0].y)*(w.VisibilityMeters/meters)),.02f),"2% contrast at diagnostic visibility");
            check(near((c.Params[0].z-surface.GroundWorldHeight)*meters,8),"metric altitude");
            check(near(c.Params[0].w*meters,air.HeightFogScaleHeight),"metric scale height");
            check(near(c.Params[3].y/meters,.01f),"metric noise scale");
            check(near(c.Params[2].x*meters,320) && near(c.Params[2].y*meters,2240),"metric integration distance");
            check(c.Params[4].y==23&&c.Params[4].z==45,"froxel limits already in world units");
        }
    }
    TemporalHistory::Context::BeginFrame(1920,1080);
    auto phaseA=build();auto phaseB=build();check(phaseA.Params[3].z==phaseB.Params[3].z&&phaseA.Params[3].w==phaseB.Params[3].w,"shared pass phase");
    TemporalHistory::Context::BeginFrame(1920,1080);
    auto next=build();check(near(next.Params[3].z-phaseA.Params[3].z,-.125f*6/100)&&near(next.Params[3].w-phaseA.Params[3].w,.125f*8/100),"downwind noise per elapsed frame");
    World::dt=std::numeric_limits<float>::quiet_NaN();
    TemporalHistory::Context::BeginFrame(1920,1080);
    auto hitch=build();check(hitch.Params[3].z==next.Params[3].z && hitch.Params[3].w==next.Params[3].w,"invalid time cannot poison future frames");
    World::dt=.125f;
    TemporalHistory::Context::NotifySceneChanged(); TemporalHistory::Context::BeginFrame(1920,1080);
    auto reset=build();check(near(reset.Params[3].z,-.125f*6/100)&&near(reset.Params[3].w,.125f*8/100),"previous scene wind offset is not inherited");
    air.HeightFogEnabled=false;check(build().Params[0].x==0,"does not turn on height fog");
    air.HeightFogEnabled=true; air.Enabled=false;check(build().Params[0].x==0,"does not turn on atmosphere");
    air.Enabled=true;air.HeightFogWeatherDriven=false;
    auto manual=build();check(near(manual.Params[0].y,3.912f/air.HeightFogVisibility)&&manual.Params[0].z==8,"manual fog wins");
    // Ground fog denser than the arriving field is not replaced or added twice.
    air.HeightFogWeatherDriven=true;air.HeightFogDiurnalRange=24; surface.SurfaceRelativeHumidityPercent=100;
    surface.WindSpeedMetersPerSecond=0; s.WindX=s.WindZ=0; s.Fog=0;
    float physical=HeightFogShader::EvaluateWeather(air,5.5f).VisibilityMeters;
    s.Fog=1;check(physical<200&&HeightFogShader::EvaluateWeather(air,5.5f).VisibilityMeters==physical,"do not double-count dense radiation fog");
    std::printf("%u shared height-fog weather checks passed\n",checks);
}
"""

def main():
    with tempfile.TemporaryDirectory() as directory:
        path=Path(directory)
        for file in ("heightfogconstants.h","temporalhistorycontext.h","temporalhistory.h"):
            shutil.copy(ROOT/"source/rendering"/file,path/file)
        shutil.copy(ROOT/"source/scene/atmosphere.h",path/"atmosphere.h")
        for f in ("main.h","renderquality.h","atmospherelut.h","daynightcycle.h","world.h","science/core/scienceengine.h"):
            p=path/f; p.parent.mkdir(exist_ok=True,parents=True); p.write_text('#include "mock.h"\n')
        (path/"mock.h").write_text(MOCK); (path/"test.cpp").write_text(TEST)
        cmd=[os.environ.get("CXX","c++"),"-std=c++20","-O2","-Wall","-Wextra","-Werror","-I",str(path),str(path/"test.cpp"),"-o",str(path/"test")]
        subprocess.run(cmd,check=True)
        subprocess.run([str(path/"test")],check=True)
if __name__=="__main__": main()
