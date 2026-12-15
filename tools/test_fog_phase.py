"""Exercise the froxel light phase without a graphics device: python tools/test_fog_phase.py.

Compile the production scalar math, one RGB channel at a time. Set DXC to also
compile FogInject and both legacy atmosphere pixel shader variants.
"""
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
HLSL = ROOT / "shader/hlsl"


def test_fog_phase():
    shader = (HLSL / "AdvancedEffectsCS.hlsl").read_text(encoding="utf-8-sig")
    host = (ROOT / "source/rendering/advancedeffects.h").read_text(encoding="utf-8-sig")
    ui = (ROOT / "source/editor/editorsettings.cpp").read_text(encoding="utf-8-sig")

    phase = shader[shader.index("float FogScatteringCosine("):]
    phase = phase[:re.search(r"^float3 FogStorageRadiance\(.*?\n}", phase, re.M | re.S).end()]
    assert shader.count("FogLightResponse(") == shader.count("FogScatteringCosine(") == 3
    assert "float4(FogStorageRadiance(current.rgb), current.a)" in shader
    assert "float4(FogStorageRadiance(accumulated), transmittance)" in shader
    assert "bool FogAnisotropicShafts = false;" in host
    assert 'field("advanced.FogAnisotropicShafts", advanced.FogAnisotropicShafts, 0, 1);' in ui
    flags = host[host.index("        const float mieG ="):host.index("        constants.PrevViewProjection = s_FogHistoryValid")]
    flags += host[host.index("        UINT fogFlags = 0;"):host.index("        constants.Features =")]
    test = PROBE.replace("@MATH@", phase).replace("@FLAGS@", flags)
    with tempfile.TemporaryDirectory(prefix="fog_phase_") as folder:
        work = Path(folder)
        (work / "probe.cpp").write_text(test, encoding="utf-8")
        if shutil.which("cl"):
            cmd = ["cl", "/nologo", "/std:c++20", "/EHsc", "/utf-8", "/O2", "/fp:strict", "probe.cpp"]
        else:
            cmd = [os.environ.get("CXX", "c++"), "-std=c++20", "-O2", "-ffp-contract=off", "probe.cpp", "-o", "probe.exe"]
        subprocess.run(cmd, cwd=work, check=True)
        subprocess.run([work / "probe.exe"], cwd=work, check=True)
        dxc = os.environ.get("DXC") or shutil.which("dxc")
        if dxc:
            check_directional(dxc, work)
            check_composite_storage(dxc, work, shader)
            for source, entry, model, lang, defines in (
                ("AdvancedEffectsCS", "FogInject", "cs_6_5", "2021", []),
                ("AdvancedEffectsCS", "Composite", "cs_6_5", "2021", []),
                ("AtmosphereGBufferPS", "main", "ps_6_0", "2018", []),
                ("AtmosphereGBufferPS", "main", "ps_6_5", "2021", ["-DSHADER_RAYTRACING=1"]),
            ):
                subprocess.run([dxc, "-T", model, "-E", entry, "-HV", lang, "-O3", "-Zpc", *defines,
                                "-Fo", work / "shader.dxil", HLSL / (source + ".hlsl")], check=True)


def check_directional(dxc, work):
    """Constant-fold the shipping light resolver and response against the unhoisted equation."""
    ps = (HLSL / "AtmosphereGBufferPS.hlsl").read_text(encoding="utf-8-sig")
    common = (HLSL / "common.hlsl").read_text(encoding="utf-8-sig")
    functions = []
    for text, name in ((common, "SafeNormalizeCommon"), (common, "RayleighPhaseCommon"),
                       (common, "HenyeyGreensteinCommon"), (common, "ResolveSingleLightCommon"),
                       (ps, "EvaluateAtmosphereLight"), (ps, "DirectionalPhaseResponse")):
        functions.append(re.search(r"^(?:float3?|void) " + name + r"\([^;{]+\)\s*\{.*?\n}", text, re.M | re.S)[0])
    probe = work / "directional.hlsl"
    probe.write_text(r"""
#include "StageLighting.hlsli"
static const float4 AtmosphereParams0 = float4(1, .3, .7, .1);
static const float4 AtmosphereParams1 = float4(0, 1, .76, .35);
static const float4 AtmosphereColor0 = float4(.4, .6, .8, 1);
static const float4 AtmosphereColor1 = float4(1, .5, .25, 1);
""" + "\n".join(functions) + r"""
RWTexture2D<uint> Result;
[numthreads(1, 1, 1)] void Check() {
    uint errors = 0;
    float4 color = float4(.5, 1, 2, 3);
    float3 view = float3(0, 0, -1);
    [unroll] for (int i = -1; i <= 1; ++i) {
        float4 direction = float4(i == 0, 0, i, 10);
        float4 extra = float4(1, .6, i < 0 ? -2.5 : 1.5, 0);
        float3 phase = DirectionalPhaseResponse(view, direction, extra, color);
        float3 dir; float attenuation, volume;
        ResolveSingleLightCommon(0, direction, 0, extra, dir, attenuation, volume);
        [unroll] for (int j = 0; j < 4; ++j) {
            float density = .017 * (4 - j), visibility = j / 3.f;
            float3 ref = EvaluateAtmosphereLight(view, density, dir, attenuation, volume, color, 0, visibility);
            errors += any(abs(phase * density * visibility - ref) > 1e-6 * max(ref, 1e-6));
        }
    }
    Result[uint2(0, 0)] = errors;
}
""", encoding="utf-8")
    asm = work / "directional.ll"
    subprocess.run([dxc, "-T", "cs_6_0", "-E", "Check", "-O3", "-I", HLSL,
                    "-Fo", work / "probe.dxil", "-Fc", asm, probe], check=True)
    store = next(row for row in asm.read_text().splitlines() if "call void @dx.op.textureStore" in row)
    assert "i32 undef, i32 0," in store, store


def check_composite_storage(dxc, work, shader):
    """Exercise the shipping composite entry with deterministic texture/sample inputs."""
    storage = re.search(r"^float3 FogStorageRadiance\(.*?\n}", shader, re.M | re.S)[0]
    entry = re.search(r"^\[numthreads\([^)]*\)\] void Composite\(.*?\n}", shader, re.M | re.S)[0]
    probe = work / "composite.hlsl"
    probe.write_text(r"""
static const uint4 Extent = uint4(1, 1, 0, 0);
static const float4 FogDepth = float4(0, 100, 0, 0);
static const float4 CloudQuality = float4(0, 0, 1, 0);
static const float4 CameraPosition = 0;
static const float4x4 InvViewProjection = (float4x4)0;
static uint4 Features;
static float4 SceneColor[1], PostAOut[1], integratedFog;
static float SceneDepth[1];
Texture2D<float2> ResolvedCloudDepth;
Texture2D<float4> ResolvedCloud;
SamplerState LinearClamp;
float3 WorldFromDepth(float2 uv, float depth) { return 0.0f; }
float3 CameraRayOrigin(float2 uv, float3 position, float4x4 inverseViewProjection) { return 0.0f; }
float Hash(uint value) { return 0.5f; }
float4 SampleIntegratedFog(float2 uv, float dist) { return integratedFog; }
""" + storage + "\n" + entry.replace("id.xy]", "id.x]") + r"""
RWTexture2D<uint> Result;
[numthreads(1, 1, 1)] void CheckComposite() {
    // Already representable integrated fog plus an emissive scene crosses the half-float bound.
    SceneDepth[0] = 0.0f;
    Features.x = 1u | 16u;
    SceneColor[0] = float4(64, -64, 64, 0.375);
    integratedFog = float4(65504, -65504, 127, 1);
    Composite(0);
    uint errors = any(PostAOut[0] != float4(65504, -65504, 191, 0.375));
    // A legacy fog sum inside the representable range must not be altered, even for negative RGB.
    Features.x = 1u;
    integratedFog = float4(127, -127, 8, 0.5);
    Composite(0);
    errors += any(PostAOut[0] != float4(159, -159, 40, 0.375));
    // No fog and visual sky exclusions are exact copies before UAV conversion.
    SceneColor[0] = float4(70000, -70000, 64, 0.375);
    Features.x = 0;
    Composite(0);
    errors += any(PostAOut[0] != SceneColor[0]);
    Features.x = 1u | 2u;
    Composite(0);
    errors += any(PostAOut[0] != SceneColor[0]);
    Result[uint2(0, 0)] = errors;
}
""", encoding="utf-8")
    asm = work / "composite.ll"
    subprocess.run([dxc, "-T", "cs_6_0", "-E", "CheckComposite", "-O3",
                    "-Fo", work / "probe.dxil", "-Fc", asm, probe], check=True)
    store = next(row for row in asm.read_text().splitlines() if "call void @dx.op.textureStore" in row)
    assert "i32 undef, i32 0," in store, store


PROBE = r"""
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <numbers>
using std::abs;
using std::clamp;
using std::max;
using UINT = unsigned;
using float3 = float; // Collinear directions and one independent radiance channel.
float dot(float a, float b) { return a * b; }
float rsqrt(float x) { return 1.0f / std::sqrt(x); }
struct { UINT x; } Features;
struct { float x, y, z, w; } FogMedium0, FogMedium1;
struct { float rgb; } FogRayleighColor, FogMieColor;
@MATH@
namespace CloudRenderer { bool IsActive() { return true; } }
float s_PrevShaftG = 0.f;
bool s_FogHistoryValid = true;
UINT flags(bool fog, bool gasOnly, bool enabled, float g)
{
    struct { bool FogAnisotropicShafts; } settings{enabled};
    struct { bool Enabled, PhysicalSky; float MieG; } air{true, true, g};
    bool gasVolume = gasOnly;
    @FLAGS@
    return fogFlags;
}
int main()
{
    constexpr double pi = std::numbers::pi;
    assert(flags(false, false, true, .76f) == 0u && flags(true, true, true, .76f) == 13u);
    assert(flags(true, false, false, .76f) == 7u && flags(true, false, true, .76f) == 23u);
    assert(!s_FogHistoryValid);
    s_FogHistoryValid = true;
    assert(flags(true, false, true, .76f) == 23u && s_FogHistoryValid);
    assert(flags(true, false, true, -.76f) == 23u && !s_FogHistoryValid);
    s_FogHistoryValid = true;
    assert(flags(true, false, true, 0.f) == 7u && !s_FogHistoryValid);
    // Camera rays travel toward +Z, outgoing radiance back toward the camera along -Z.
    const float ahead = FogScatteringCosine(1.f, -1.f), behind = FogScatteringCosine(-1.f, -1.f);
    assert(ahead == 1.f && behind == -1.f);
    assert(FogScatteringCosine(1.000001f, -1.f) == 1.f && FogScatteringCosine(-1.000001f, -1.f) == -1.f);
    const float peak = 20.f * 30.f * .16f * HenyeyGreenstein(ahead, PrepareFogHG(.95f));
    assert(FogStorageRadiance(peak) == peak && FogStorageRadiance(peak * 12.f) == 65504.f);
    assert(FogStorageRadiance(-70000.f) == -65504.f);
    constexpr int bins = 1 << 17;
    double worst = 0;
    for (float g : {-1.f, -.95f, -.85f, -.4f, 0.f, .4f, .76f, .85f, .95f, 1.f})
    {
        FogMedium1.z = g;
        FogMedium0.w = .3f;
        FogRayleighColor.rgb = .4f; FogMieColor.rgb = .5f;
        FogMedium1.x = FogMedium1.y = 1.f;
        Features.x = flags(true, false, false, g);
        auto off = PrepareFogLightPhase(.125f), offClear = PrepareFogLightPhase(0.f);
        Features.x = flags(true, false, true, g);
        auto on = PrepareFogLightPhase(.125f), onClear = PrepareFogLightPhase(0.f);
        const double t = clamp(g, -.95f, .95f);
        double energy = 0, mean = 0;
        for (int i = -1; i <= bins; ++i)
        {
            float u = clamp(2.f * (i + .5f) / bins - 1.f, -1.f, 1.f);
            double ref = (1 - t*t) / (4*pi*std::pow(1 + t*t - 2*t*u, 1.5));
            float hg = HenyeyGreenstein(u, on.HG);
            worst = max(worst, abs(hg / ref - 1));
            if (i >= 0 && i < bins) { energy += hg; mean += u * hg; }
            float medium = FogLightResponse(u, off, 0.f);
            assert(abs(medium / ((.4*.0596831*(1 + u*u) + .5*ref) * .125*.3) - 1.) < 2e-6);
            for (float density : {.025f, .16f})
            {
                float old = FogLightResponse(u, offClear, density);
                assert(old == .0795775f * density);
                float shaft = FogLightResponse(u, onClear, density);
                assert(abs(shaft / (density * ref) - 1) < 2e-6);
                assert(g != 0 || old == shaft);
                assert(medium == FogLightResponse(u, on, 0.f));
                assert(abs(FogLightResponse(u, on, density) - (medium + shaft)) < 1e-5);
            }
        }
        assert(abs(energy * (4*pi/bins) - 1) < 1.e-5 && abs(mean * (4*pi/bins) - t) < 1.e-5);
        if (g != 0) assert((HenyeyGreenstein(ahead, on.HG) > HenyeyGreenstein(behind, on.HG)) == (g > 0));
    }
    std::printf("Froxel HG: 10 x %d angles, worst relative error %.3g\n", bins + 2, worst);
    assert(worst < 2e-6);
}
"""
if __name__ == "__main__":
    test_fog_phase()
