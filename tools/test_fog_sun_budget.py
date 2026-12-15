"""Exercise the production sun selection branch and fog upload with a mock ECS and upload heap.
Run: python tools/test_fog_sun_budget.py (VS x64 developer prompt, or a C++20 compiler on PATH).
"""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def test_fog_sun_budget():
    def section(source, start, stop):
        first = source.index(start)
        return source[first:source.index(stop, first)]

    def source(name):
        return (ROOT / "source" / name).read_text(encoding="utf-8-sig")

    effects = source("rendering/advancedeffects.h")
    lighting = source("rendering/lightingresources.cpp")
    fixture = (ROOT / "tools/fog_sun_budget_fixture.cpp.in").read_text(encoding="utf-8")
    for key, body in {
        "@TYPES@": section(source("scene/light.h"), "enum class LightType", "class Light\n"),
        "@LIGHT@": section(source("ecs/componentmanager.h"), "struct LightComponent\n", "template <typename T> struct ComponentStorage"),
        "@SERIALS@": section(lighting, "    uint64_t g_FrameSerial =", "    uint64_t g_ShadowConstantsSerial"),
        "@FIND_SHADOW@": section(lighting, "    int FindShadowLightIndex(", "    const RuntimeLightState& GetCachedLightState"),
        "@SHADOW_SLOT@": section(lighting, "UINT LightingResources::GetCurrentDirectionalShadowSlot(", "EntityID LightingResources::GetCurrentSkySunEntity("),
        "@PUBLISH_SHADOW@": section(lighting, "            if (light.Type == LightType::Directional && light.CastShadow)", "            constants.LightViewProjections[lightIndex]"),
        "@GETTER@": section(lighting, "EntityID LightingResources::GetCurrentSkySunEntity()", "void LightingResources::UpdateLightConstantBuffer"),
        "@RESET@": section(lighting, "    g_CurrentSkySunEntity = g_kINVALID_ENTITY;", "    UINT enabledVolumetricLights"),
        "@PUBLISH@": section(lighting, "        if (!suns.empty() && candidate.Entity", "        constants.LightPositionTypes[lightIndex]"),
        "@FOG@": section(effects, "    static constexpr UINT kMaxLights =", "    struct alignas(16) Constants"),
        "@STRIDE@": section(effects, "    static constexpr UINT kLightStride =", "\n"),
        "@COMPILE@": section(effects, "    static HRESULT CompileEffectsShader(", "    static bool EnsureHalfLens("),
        "@UPLOAD@": section(effects, "    static UINT UploadLights(", "    static void UploadConstants("),
    }.items():
        fixture = fixture.replace(key, body)
    with tempfile.TemporaryDirectory(prefix="fog_sun_") as tmp:
        work = Path(tmp)
        (work / "test.cpp").write_text(fixture, encoding="utf-8")
        if shutil.which("cl"):
            cmd = ["cl", "/nologo", "/std:c++20", "/utf-8", "/EHsc", "test.cpp", "/Fetest.exe"]
        else:
            cmd = [os.environ.get("CXX", "c++"), "-std=c++20", "-O2", "test.cpp", "-o", "test.exe"]
        subprocess.run(cmd, cwd=work, check=True)
        subprocess.run([work / "test.exe"], cwd=work, check=True)


if __name__ == "__main__":
    test_fog_sun_budget()
