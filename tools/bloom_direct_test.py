"""VS x64 developer prompt: python tools/bloom_direct_test.py [--warp].

--warp also needs the project's DXC package and Windows Graphics Tools debug layer.
"""
from pathlib import Path
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[1]
effects = (root / "source/rendering/advancedeffects.h").read_text(encoding="utf-8-sig")
# Exercise the real dispatch decision up to the first full-path upload. No GPU needed.
start = effects.index("    static void Execute(")
stop = effects.index("        if (fog)\n        {\n            GasVolumeTexture::Upload", start)
source = r"""
#include <cstdio>
#include <cassert>
using UINT = unsigned;
struct ID3D12GraphicsCommandList {} list;
struct ID3D12Resource {
    struct Desc { UINT Width, Height, Format; };
    Desc GetDesc() const { return {641, 359, 10}; }
} sceneInput, depthInput, velocityInput, postA;
struct Settings {
    bool FroxelFog, AutoExposure, MotionBlur, DepthOfField, HalfResolutionLens;
} s_Settings;
struct Quality {
    bool WeatherEnabled, DualBloom, LensFlare, SunFlare, Diffusion;
    float RainIntensity, SnowFall, DiffusionAmount;
} quality;
namespace RenderQuality {
    const Quality& Get() { return quality; }
    float GetScreenRain() { return quality.RainIntensity; }
    float GetScreenSnow() { return quality.SnowFall; }
    UINT GetWeatherWorldFlags() { return 0; }
}
namespace RenderProfiler { struct ScopedEvent { ScopedEvent(const char*, void*) {} }; }
namespace MegaLights { bool IsVolumetricGridActive() { return true; } }
namespace GasVolumeTexture { bool gas; bool Wanted() { return gas; } }
constexpr UINT kFrames = 3;
bool s_Available=true, s_BloomAvailable=true, s_BloomRequested=true;
bool s_FogHistoryValid, s_ExposureReset, s_HalfActive, s_MegaLightsFog;
bool targets, chain, full, prepared, combined, copied;
UINT s_Frame, attempts;
bool EnsureTargets(UINT w, UINT h, UINT) { assert(w==641 && h==359); return targets; }
bool EnsureHalfLens() { return true; }
bool EnsureBloomTargets() { ++attempts; return chain; }
void BeginEffectRead(void*, void* scene, void* depth, void* velocity) {
    assert(scene==&sceneInput && depth==&depthInput && !velocity);
    prepared=true;
}
ID3D12Resource* ExecuteBloom(void*, UINT slot, void* input, void* depth, bool dual, bool post) {
    assert(prepared && slot==1 && input==&sceneInput && depth==&depthInput);
    assert(dual==(post && quality.DualBloom && s_BloomRequested));
    combined=true;
    return &postA;
}
void CopyEffectResult(void*, void* scene, void* depth, void* velocity, void* result) {
    assert(combined && scene==&sceneInput && depth==&depthInput && !velocity && result==&postA);
    copied=true;
}
""" + effects[start:stop] + r"""
        full = true;
    }
int main() {
    unsigned failures=0;
    for (UINT mask=0; mask<8192; ++mask) {
        const auto flag=[&](UINT bit) { return (mask & (1u<<bit)) != 0; };
        s_Settings = {flag(0), flag(1), flag(2), flag(3), true};
        GasVolumeTexture::gas = flag(4);
        bool post = flag(5), hasVelocity = flag(6);
        targets = flag(7);
        chain = flag(8);
        quality = {flag(9), flag(10), flag(11), false, flag(12), .7f, 0, .5f};
        prepared=combined=copied=full=false;
        s_ExposureReset=false;
        s_FogHistoryValid=true;
        s_Frame=attempts=0;
        Execute(&list, &sceneInput, &depthInput, hasVelocity ? &velocityInput : nullptr, 4, post);
        bool fog=flag(0)||flag(4);
        bool base=fog || (post && (flag(1) || (flag(2) && hasVelocity) || flag(3)));
        bool bloom=flag(9) || (post && (flag(10) || flag(11) || flag(12)));
        bool active=targets && (base || bloom);
        bool needsMips=post && (quality.DualBloom || quality.LensFlare);
        bool direct=active && !base && (!needsMips || chain);
        failures += copied!=direct || prepared!=direct || combined!=direct || full!=(active && !direct);
        failures += s_Frame!=UINT(active) || s_FogHistoryValid!=fog || s_ExposureReset==(post && flag(1));
        failures += attempts!=UINT(active && !base && needsMips);
        failures += direct && (s_HalfActive || s_MegaLightsFog);
    }
    printf("Bloom direct: 8192 preflights, %u failures\n",failures);
    return failures!=0;
}
"""
with tempfile.TemporaryDirectory() as tmp:
    folder = Path(tmp)
    (folder / "test.cpp").write_text(source, encoding="utf-8")
    if sys.platform == "win32":
        subprocess.run(["cl", "/nologo", "/utf-8", "/std:c++20", "/EHsc", "/O2", "test.cpp"], cwd=folder, check=True)
    else:
        subprocess.run(["c++", "-std=c++20", "-O2", "test.cpp", "-o", "test.exe"], cwd=folder, check=True)
    subprocess.run([folder / "test.exe"], cwd=folder, check=True)

# Optional integration pass: exercise the production DX12 transitions, descriptors and
# shader chain on WARP, keeping all compiled outputs in a temporary directory.
def test_warp():
    import xml.etree.ElementTree as ET

    def section(begin, end):
        first = effects.index(begin)
        return effects[first:effects.index(end, first)]

    props = ET.parse(root / "config/msbuild/Directory.Build.props")
    version = props.findtext(".//{*}DirectXShaderCompilerPackageVersion")
    dxc = root / "packages" / f"Microsoft.Direct3D.DXC.{version}" / "build/native/bin/x64/dxc.exe"
    production = (
        section("    static constexpr D3D12_RESOURCE_STATES kRead =", "    static constexpr UINT kFrames =")
        + section("    static constexpr UINT kMaxBloomLevels =", "    // b3: per-fence-slot upload")
        + section("    static inline UINT s_BloomLevels =", "    static constexpr float kSunAngularRadius")
        + section("    static void Barrier(", "    static void UavBarrier(")
        + section("    static bool EnsureBloomTargets()", "    static UINT BindWeatherBloom(")
        + section("    static UINT BloomMipSize(", "    static D3D12_CPU_DESCRIPTOR_HANDLE Cpu(")
        + section("    static bool IsDualBloomActive()", "    static void SetBloomRequested(")
    )
    arena = (root / "source/rendering/transientarena.h").read_text(encoding="utf-8-sig")
    with tempfile.TemporaryDirectory() as tmp:
        folder = Path(tmp)
        (folder / "production.inl").write_text(production, encoding="utf-8")
        (folder / "arena.inl").write_text(arena.replace('#include "pch.h"', ''), encoding="utf-8")
        for entry in ("Composite", "Resolve", "BloomDownsample", "BloomUpsample", "BloomCombine", "BloomVisibility", "BloomCombineCached"):
            shader = "BloomCS.hlsl" if entry.startswith("Bloom") else "AdvancedEffectsCS.hlsl"
            subprocess.run([dxc, root / "shader/hlsl" / shader, "-T", "cs_6_5", "-E", entry,
                            "-HV", "2021", "-O3", "-Fo", folder / f"{entry}.dxil"], cwd=root, check=True)
        subprocess.run(["cl", "/nologo", "/utf-8", "/std:c++20", "/O2", "/EHsc",
                        f"/I{root / 'source'}", f"/I{folder}", root / "tools/bloom_direct_warp.cpp",
                        "d3d12.lib", "dxgi.lib"], cwd=folder, check=True)
        subprocess.run([folder / "bloom_direct_warp.exe"], cwd=folder, check=True)


if "--warp" in sys.argv:
    test_warp()
