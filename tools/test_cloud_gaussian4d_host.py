"""Portable replay of project settings and production 4D cloud mode setup (without a GPU)."""
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def test_cloud_gaussian4d_host():
    host = (ROOT / "source/rendering/cloud/cloudrenderer.cpp").read_text(encoding="utf-8-sig")
    editor = (ROOT / "source/editor/editorsettings.cpp").read_text(encoding="utf-8-sig")

    def section(src, start, stop):
        begin = src.index(start)
        return src[begin:src.index(stop, begin)]

    def line(src, needle):
        return next(row for row in src.splitlines() if needle in row)

    # Real load ordering matters: a hot reload of an old config must not keep a previously loaded 4D mode.
    load = section(editor, "bool ImGuiManager::LoadProjectSettings()", "    stream.close();")
    assert load.index("GetSettings().RenderMode = ") < load.index("while (getline(stream, line))")
    # A transition drops the outgoing panorama before the reflection pass binds it.
    assert "const bool panoramaHistory = g_PanoramaValid && !g_GaussianActive" in host
    assert "g_Settings.TemporalAccumulation && normal && !gaussian" in host
    assert "FillTemporalConstants(constants, index, cloudWidth, cloudHeight, gaussian)" in host
    assert "buffer.Sun = PrepareSunVolume(constants)" in host
    assert "memcpy(g_Mapped + index * kConstantStride, &buffer, sizeof(buffer))" in host
    assert "sizeof(CloudBuffer) == 480" in host
    # Only the first procedural layer exposes the hybrid controls. Simulation overrides
    # must leave the raymarch labels in place, including before the first simulation snapshot.
    ui = section(host, "void CloudRenderer::DrawDebugUI()", 'if (!simulation && ImGui::TreeNode("Wind"))')
    assert "const bool gaussianMode = g_Settings.UsesGaussianSplats(simulationSelected);" in ui
    assert "const bool gaussianLayer = gaussianMode && index == 0;" in ui
    for label, member in (("大きな模様の細かさ", "BaseScale"), ("細部の細かさ", "DetailScale"),
                          ("ノイズの強さ", "DetailStrength")):
        assert 'gaussianLayer ? "' + label in line(ui, "&layer." + member)

    code = r'''
#include "cloudsettings.h"
#include "configvalue.h"
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <limits>
#include <sstream>
#include <string>
using UINT = unsigned;
struct XMFLOAT4 { float x,y,z,w; };
struct XMUINT4 { UINT x,y,z,w; };
struct XMFLOAT4X4 { float m[16]; };
CloudSettings g_Settings;
namespace CloudRenderer {
    constexpr UINT kParameterStride = 512;
    CloudSettings& GetSettings() { return g_Settings; }
}
namespace Science {
    struct ScienceEngine {
        static inline bool has{};
        struct Model { bool Enabled; };
        static bool HasSceneSettings(){return has;}
        static Model& CloudModel(){static Model m{}; return m;}
    };
}
@LAYOUT@
@GLOBALS@
@USESIM@
bool g_HistoryReady=false, g_PanoramaValid=false, g_SunVolumeComplete=false;
void history(bool x){g_HistoryReady=x; g_PanoramaValid=x; g_SunVolumeComplete=x;}
bool allHistory(bool x){return g_HistoryReady==x&&g_PanoramaValid==x&&g_SunVolumeComplete==x;}
CloudBuffer frame(float deltaTime) {
    const bool simulation=UsesSimulatedClouds();
    CloudBuffer buffer{};
    Constants& constants=buffer.Medium;
    @SHAPE@
    constants.Quality.w=simulation ? 1u : static_cast<UINT>(g_Settings.LayerCount);
    @PREPARE@
    return buffer;
}
SunConstants gaussianSun(const Constants& medium) {
    bool g_SunVolume = true;
    @SUN@
    assert(false); return sun; // The experimental renderer must not consume the cached raymarch grid.
}
void persist(std::ostream* out, const std::string& key, const std::string& text){
    auto& cloud = g_Settings;
    auto field = [&](const char* name, auto& setting, long double low, long double high) {
        EditorConfig::Value(out, key, text, name, setting, low, high);
    };
    @KEY@
}
void loadCfg(std::string cfg){
    @RESET@
    std::istringstream in(cfg);
    for(std::string row;std::getline(in,row);) {
        auto eq=row.find('='); assert(eq!=std::string::npos);
        try { persist(nullptr, row.substr(0,eq),row.substr(eq+1)); } catch(const std::invalid_argument&) {}
    }
    g_Settings.Validate();
}
int main(){
    static_assert(offsetof(CloudBuffer, Gaussian)==464 && sizeof(CloudBuffer)==480 && kConstantStride==512);
    g_Settings.LayerCount=4;
    assert(g_Settings.RenderMode==CloudRenderMode::Raymarch);
    std::ostringstream initial; persist(&initial,"",""); assert(initial.str().starts_with("cloud.RenderMode=0\n"));
    auto off=frame(1.0f);
    assert(off.Gaussian.x==0 && off.Gaussian.y==0 && off.Gaussian.z==0 && off.Gaussian.w==0 && off.Medium.Quality.w==4);
    g_Settings.RenderMode=CloudRenderMode::GaussianSplat4D;
    std::ostringstream saved; persist(&saved,"",""); assert(saved.str().starts_with("cloud.RenderMode=1\n"));
    loadCfg("cloud.ShapeSource=0\n"); assert(g_Settings.RenderMode==CloudRenderMode::Raymarch);
    for (const char* bad:{"2","-1","1.1","nan","1oops"}) {
        g_Settings.RenderMode=CloudRenderMode::GaussianSplat4D;
        loadCfg(std::string("cloud.RenderMode=")+bad); assert(g_Settings.RenderMode==CloudRenderMode::Raymarch);
    }
    g_Settings.RenderMode=static_cast<CloudRenderMode>(6);g_Settings.Validate();
    assert(!g_Settings.UsesGaussianSplats(false));
    loadCfg(saved.str()); history(true);g_Settings.Seed=1337;
    auto on=frame(0.25f);
    assert(allHistory(false) && on.Medium.Quality.w==1 && on.Gaussian.x==1);
    assert(on.Gaussian.y==0.25f && on.Gaussian.z==1600.0f && on.Gaussian.w==1337.0f);
    assert(on.Medium.Shape.x==.006f && on.Medium.Shape.y==.04f && on.Medium.Shape.z==.18f);
    g_Settings.Layer(0).BaseScale=.0125f;g_Settings.Layer(0).DetailScale=.25f;g_Settings.Layer(0).DetailStrength=.75f;
    g_Settings.Layer(1).BaseScale=.5f;g_Settings.Layer(1).DetailScale=2;g_Settings.Layer(1).DetailStrength=.9f;
    std::ostringstream hybrid;persist(&hybrid,"","");
    loadCfg("cloud.BaseScale=0.5\ncloud.DetailScale=2\ncloud.DetailStrength=0");
    auto pure=frame(0);
    assert(pure.Gaussian.x==0 && pure.Medium.Shape.z==0);
    g_Settings.RenderMode=CloudRenderMode::GaussianSplat4D;
    pure=frame(0);
    assert(pure.Gaussian.x==1 && pure.Medium.Shape.x==.5f && pure.Medium.Shape.y==2 && pure.Medium.Shape.z==0);
    loadCfg(hybrid.str());auto mixed=frame(0);
    assert(mixed.Gaussian.x==1 && mixed.Medium.Shape.x==.0125f && mixed.Medium.Shape.y==.25f && mixed.Medium.Shape.z==.75f);
    g_Settings.SunOpticalDepthScale=1.25f; g_Settings.ShaftSteps=96;g_Settings.MultipleScattering=.5f;
    on.Medium.Trace.z=1; on.Medium.Shape.w=.12f;
    auto sun=gaussianSun(on.Medium);
    assert(sun.Sampling.x==0 && sun.Sampling.y==0 && sun.Sampling.z==96 && sun.Sampling.w==.5f && sun.Light.w==1.25f);
    history(true); frame(0);assert(allHistory(true)); // stable identity: no hard cut
    assert(frame(128.0f).Gaussian.y==0.25f && frame(127.875f).Gaussian.y==0.125f);
    for (float dt:{0.0f,-1.0f,std::numeric_limits<float>::infinity(),std::numeric_limits<float>::quiet_NaN()})
        assert(frame(dt).Gaussian.y==0.125f);
    assert(frame(std::numeric_limits<float>::max()).Gaussian.y==.125f);
    g_Settings.Seed+=0x10000u; auto changed=frame(0);
    assert(changed.Gaussian.w!=1337.0f && changed.Gaussian.w<=65535.0f && allHistory(false));
    for(uint32_t seed:{0u,1u,65535u,65536u,0xffffffffu}){
        g_Settings.Seed=seed; float f=frame(0).Gaussian.w;
        assert(static_cast<float>(static_cast<uint32_t>(f))==f && f>=0 && f<=65535 && frame(0).Gaussian.w==f);
    }
    // The scene's active physical simulation overrides a procedural preference, before any snapshot arrives.
    history(true);Science::ScienceEngine::has=true; Science::ScienceEngine::CloudModel().Enabled=true;
    assert(frame(1).Gaussian.x==0 && allHistory(false) && g_Settings.RenderMode==CloudRenderMode::GaussianSplat4D);
    history(true);Science::ScienceEngine::CloudModel().Enabled=false; assert(frame(0).Gaussian.x==1 && allHistory(false));
    history(true);loadCfg("cloud.ShapeSource=0\n");assert(frame(0).Gaussian.x==0 && allHistory(false));
    history(true);loadCfg(saved.str());assert(frame(0).Gaussian.x==1 && allHistory(false));
    g_Settings.ShapeSource=CloudShapeSource::Simulation;Science::ScienceEngine::has=false;
    assert(frame(0).Gaussian.x==0);
    Science::ScienceEngine::has=true;assert(frame(0).Gaussian.x==0);
    std::cout<<"PASS: cloud 4D ABI, round-trip, old/rejected cfg, bounded phase/seed, both cut directions, physical override, hybrid noise controls and optical settings\n";
}
'''
    for marker, value in {
        "@LAYOUT@": section(host, "    struct LayerConstants", "    struct FrameResources"),
        "@GLOBALS@": section(host, "    bool g_GaussianActive", "    bool UsesSimulatedClouds()"),
        "@USESIM@": section(host, "    bool UsesSimulatedClouds()", "    bool CloudsEnabled()"),
        "@PREPARE@": section(host, "    const bool gaussian = g_Settings.UsesGaussianSplats(simulation);",
                             "    FillTemporalConstants(constants, index, cloudWidth, cloudHeight, gaussian);"),
        "@SUN@": section(host, "        SunConstants sun{};", "        const auto direction = AtmosphereLut::"),
        "@SHAPE@": line(host, "constants.Shape = {g_Settings.BaseScale,"),
        "@KEY@": "\n".join(line(editor, f'field("cloud.{name}",') for name in
                          ("RenderMode", "BaseScale", "DetailScale", "DetailStrength")),
        "@RESET@": line(load, "GetSettings().RenderMode = "),
    }.items():
        code = code.replace(marker, value)
    with tempfile.TemporaryDirectory(prefix="cloud4d_host_") as directory:
        work = Path(directory)
        (work / "test.cpp").write_text(code, encoding="utf-8")
        cxx = os.environ.get("CXX", "cl" if os.name == "nt" else "c++")
        inc = [str(ROOT / "source/rendering/cloud"), str(ROOT / "source/editor")]
        if Path(cxx).stem.lower() in ("cl", "clang-cl"):
            args = ["/nologo", "/std:c++20", "/EHsc", "/utf-8", "/I" + inc[0], "/I" + inc[1], "test.cpp"]
        else:
            args = ["-std=c++20", "-O2", "-I" + inc[0], "-I" + inc[1], "test.cpp", "-o", "test.exe"]
        subprocess.run([cxx, *args], cwd=work, check=True)
        subprocess.run([str(work / "test.exe")], cwd=work, check=True)


if __name__ == "__main__":
    test_cloud_gaussian4d_host()
