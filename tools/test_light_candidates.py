"""Exercise Forward+/Deferred candidate ranking and intensity packing without a graphics device.
Run: python tools/test_light_candidates.py (VS x64 developer prompt or C++20 compiler on PATH).
"""
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1] / "source"


def fixture():
    def read(name):
        return (ROOT / name).read_text(encoding="utf-8-sig")

    def section(text, start, stop):
        first = text.index(start)
        return text[first:text.index(stop, first)]

    lights = read("rendering/lightingresources.cpp")
    mega = read("rendering/megalights.h")
    body = lights[lights.index("    struct VisibleLightCandidate"):]
    code = HARNESS
    for key, value in {
        "@ENUMS@": section(read("scene/light.h"), "enum class LightType", "class Light\n"),
        "@LIGHT@": section(read("ecs/componentmanager.h"), "struct LightComponent\n", "struct SunComponent"),
        "@GPU@": section(mega, "    struct GpuLight", "    static_assert(sizeof(GpuLight)"),
        "@THRESHOLD@": section(mega, "    static constexpr uint8_t kOcclusionFrames =", ";"),
        "@OCCLUDED@": section(mega, "    static bool IsLightOccluded(", "    static UINT GetOccludedLightCount("),
        "@SELECT@": section(body, "    static vector<VisibleLightCandidate> selectedCandidates;",
                            "    const UINT lightCount = static_cast<UINT>(selectedCandidates.size());"),
        "@CANDIDATE@": section(body, "    struct VisibleLightCandidate", "    g_LightGridStats = {};"),
        "@COLLECT@": section(body, "        VisibleLightCandidate candidate{};", '    profileStep.emplace("Lights: MegaLights'),
        "@UPLOAD@": section(body, "            for (const VisibleLightCandidate& candidate : candidates)",
                            "                if (!MegaLights::AddLight("),
        "@INPUT@": section(read("rendering/lightinstancebuilder.h"), "    struct Input", "    static bool Initialize"),
        "@TILE_STATE@": section(body, "    UINT enabledVolumetricLights = 0;", "    static vector<LightInstanceBuilder::Input>"),
        "@PACK@": section(body, "        const bool enableVolumetrics =", "        float opaqueLightMode ="),
        "@LIMIT@": section(body, "    const UINT tileWriteLimit =", "    bool lightGridAvailable ="),
        "@CB@": section(body, "    for (UINT lightIndex = 0;", "        if (!suns.empty()"),
    }.items():
        code = code.replace(key, value)
    return code


HARNESS = r"""
#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <vector>
using namespace std;
using UINT = unsigned;
using EntityID = UINT;
constexpr UINT g_kMAX_ENTITIES = 16384, g_kINVALID_ENTITY = ~0u;
constexpr float XM_PI = 3.14159265f;
struct XMUINT4 { UINT x, y, z, w; };
namespace LightInstanceBuilder {
    @INPUT@
}
struct XMFLOAT3 { float x, y, z; };
struct XMFLOAT4 { float x, y, z, w; };
@ENUMS@
@LIGHT@
namespace MegaLights {
    @GPU@
    @THRESHOLD@;
    array<uint8_t, 7> s_OccludedFrames{};
    @OCCLUDED@
    struct { bool Translucency; } settings;
    auto& GetSettings() { return settings; }
}
namespace RenderCulling {
    struct { bool LightOcclusionCulling; } settings;
    struct { UINT LightsOccluded; } stats;
    auto& GetSettings() { return settings; }
    auto& MutableStats() { return stats; }
}
namespace FrameConstants { constexpr int g_kTEXTURE_SRV_START_INDEX = 1, g_kMAX_SRVS = 512; }
namespace TextureManager { int LoadTexture(const char*) { return 8; } }
namespace ComponentManager {
    array<LightComponent, 7> lights;
    template<class T> const T& GetComponentUnchecked(EntityID entity) { return lights.at(entity); }
}
XMFLOAT3 NormalizeFloat3(XMFLOAT3 d, XMFLOAT3) { return d; }
int FindShadowLightIndex(EntityID) { return -1; }
float GetShadowSourceRadius(const LightComponent&) { return 0; }
XMFLOAT4 GetIesProfileParameters(const LightComponent&) { return {}; }

int main()
{
    @CANDIDATE@
    constexpr UINT tileCountX = 1, tileCountY = 1;
    constexpr float deferredLightStrength = 1.5f;
    constexpr float authored[] = {8, 3, 1, 0, 2, 9, 8};
    constexpr float weights[] = {.125f, 1, 1, 1, .5f, 1, .5f};
    auto calculateTileBounds = [](auto&&...) { return true; };
    struct { UINT OnScreenLights{}, VolumetricLights{}, ShadowedLights{}; } g_LightGridStats;
    vector<VisibleLightCandidate> candidates;
    auto& lights = ComponentManager::lights;
    lights[2].Type = LightType::Directional;
    lights[4].AffectsVolumetrics = true;
    lights[4].AreaTexturePath = "asset/lighting/area_texture.dds";
    lights[5].RenderMode = LightRenderMode::Decal;
    lights[6].AffectsForward = false;
    for (EntityID entity : {6u, 5u, 4u, 3u, 2u, 1u, 0u})
    {
        auto& light = lights.at(entity);
        if (entity != 2)
            light.Type = entity == 4 ? LightType::Rect : LightType::Point;
        light.Intensity = authored[entity];
        light.IesProfilePath = "asset/lighting/photometric_profile.ies";
        struct { XMFLOAT3 Position; } transform{{float(entity), 0, 4}};
        const float cullWeight = weights[entity];
        @COLLECT@
    // Physical first, then directional, volume, authored score (not faded), entity tie breaker.
    const vector<EntityID> order{2, 4, 0, 6, 1, 3, 5};
    assert(candidates.size() == order.size());
    vector<EntityID> uploaded;
    @UPLOAD@
        const EntityID id = candidate.Entity;
        uploaded.push_back(id);
        assert(gpuLight.PositionType.x == float(id));
        assert(gpuLight.Color.w == deferredLightStrength * authored[id] * weights[id]);
        assert(gpuLight.Flags.w == authored[id] * weights[id]);  // fog excludes deferred strength
    }
    assert((uploaded == vector<EntityID>{4, 0, 6, 1}));
    const auto& selectedCandidates = candidates;
    const UINT lightCount = static_cast<UINT>(selectedCandidates.size());
    struct { XMFLOAT4 LightDirections[7], LightColors[7]; } constants;
    @CB@
        const EntityID id = order.at(lightIndex);
        assert(candidate.Entity == id);
        assert(constants.LightColors[lightIndex].w == deferredLightStrength * authored[id] * weights[id]);
        assert(lights[id].Intensity == authored[id]);
    }
    // The GPU feedback is opaque-only. IDs 0 and 6 are hidden, but only 0 affects Forward.
    // ID 4 remains eligible for volumetrics. ID 1 ranks below 0 but is visible.
    array<bool, 7> megaLightEntities{};
    for (auto id : uploaded)
    {
        megaLightEntities[id] = true;
        if (id != 1)
            MegaLights::s_OccludedFrames[id] = MegaLights::kOcclusionFrames;
    }
    auto selectLights = [&](UINT screenLightBudget, bool m7, bool cull) {
        constexpr UINT decalLightBudget = 1, g_kMAX_SHADER_LIGHTS = 160;
        MegaLights::settings.Translucency = m7;
        RenderCulling::settings.LightOcclusionCulling = cull;
        @SELECT@
        vector<EntityID> ids;
        for (const auto& candidate : selectedCandidates)
            ids.push_back(candidate.Entity);
        return ids;
    };
    const vector<EntityID> visible{2, 4, 1, 3, 5};
    assert(selectLights(6, true, true) == visible);
    assert(RenderCulling::stats.LightsOccluded == 2);
    assert(selectLights(4, false, true) == visible);  // full: never evict a visible light
    assert((selectLights(6, false, true) == vector<EntityID>{2, 4, 1, 3, 5, 0}));
    assert(RenderCulling::stats.LightsOccluded == 1);
    assert(selectLights(6, false, false) == order);

    // A fog-only light sorts before ordinary points, but must not take their only surface slot.
    // The builder treats a nonempty [y,z) as a tile candidate and w independently as a fog flag.
    array<XMUINT4, 7> bounds{};
    auto pack = [&](bool forwardGrid, UINT volumetricLightBudget, UINT expectedLimit,
                    UINT count = 3, UINT physicalTileLightBudget = 1) {
        constexpr UINT decalTileLightBudget = 1;
        @TILE_STATE@
        vector<LightInstanceBuilder::Input> lightInstances;
        for (UINT lightIndex = 0; lightIndex < count; ++lightIndex)
        {
            VisibleLightCandidate candidate{};
            candidate.Entity = lightIndex;
            const auto& b = bounds[lightIndex];
            candidate.MinTileX = b.x;
            candidate.MinTileY = b.y;
            candidate.MaxTileX = b.z;
            candidate.MaxTileY = b.w;
            const auto& light = lights[lightIndex];
            @PACK@
        }
        @LIMIT@
        assert(tileWriteLimit == expectedLimit);
        return lightInstances;
    };
    lights[0].Type = LightType::Volume;
    lights[0].AffectsOpaque = lights[0].AffectsForward = false;
    lights[0].AffectsVolumetrics = true;
    lights[0].VolumeDensity = .35f;
    lights[2].Type = LightType::Point;
    lights[2].RenderMode = LightRenderMode::Decal;
    megaLightEntities.fill(false);
    for (bool m7 : {false, true})
    {
        const auto instances = pack(m7, 1, 2);
        assert(instances.size() == 3);
        const auto fog = instances[0].Metadata, point = instances[1].Metadata, decal = instances[2].Metadata;
        assert(fog.x == 0 && fog.y == fog.z && fog.w == 1);
        assert(point.x == 1 && point.y == 0 && point.z == 1 && point.w == 0);
        assert(decal.x == 2 && decal.y == 1 && decal.z == 2 && decal.w == 0);
        assert(pack(m7, 0, 2).size() == 2);
        megaLightEntities[1] = true; // M7 off: keep the point for Forward. M7 on: grid only.
        assert(pack(m7, 1, m7 ? 1u : 2u).size() == (m7 ? 2u : 3u));
        // Volume is also allowed to illuminate surfaces when explicitly enabled.
        for (UINT mask : {1u, 2u, 3u})
        {
            lights[0].AffectsOpaque = (mask & 1u) != 0;
            lights[0].AffectsForward = (mask & 2u) != 0;
            const auto mixed = pack(m7, 1, 2);
            assert(!mixed.empty());
            const auto both = mixed.front().Metadata;
            assert(both.x == 0 && both.y == 0 && both.z == 1 && both.w == 1);
        }
        lights[0].AffectsOpaque = lights[0].AffectsForward = false;
        megaLightEntities[1] = false;
    }
    lights[1].AffectsOpaque = lights[1].AffectsForward = false;
    lights[2].AffectsOpaque = lights[2].AffectsForward = false;
    const auto fogOnly = pack(false, 1, 0);
    assert(fogOnly.size() == 1 && fogOnly[0].Metadata.w == 1);
    assert(pack(false, 0, 0).empty());

    // Two physical slots overlap on [2,2]..[7,5]; one decal slot is independent.
    // Fully covered fog must survive, and late Forward fallback must retain its original CB index.
    for (auto& light : lights)
    {
        light = {};
        light.Type = LightType::Point;
        light.AffectsOpaque = light.AffectsForward = true;
        light.AffectsVolumetrics = false;
    }
    lights[2].RenderMode = lights[3].RenderMode = LightRenderMode::Decal;
    lights[5].AffectsVolumetrics = true;
    lights[5].VolumeDensity = .5f;
    megaLightEntities[6] = true;
    bounds = {{{2, 1, 8, 5}, {1, 2, 7, 6}, {1, 1, 8, 7}, {1, 1, 8, 7},
               {2, 2, 7, 5}, {3, 3, 5, 4}, {2, 2, 7, 5}}};
    auto covered = pack(false, 1, 3, 7, 2);
    assert(covered.size() == 4 && covered[0].Metadata.x == 0 && covered[1].Metadata.x == 1);
    assert(covered[2].Metadata.x == 2 && covered[3].Metadata.x == 5 && covered[3].Metadata.w == 1);
    for (auto edge : {XMUINT4{1, 2, 7, 5}, XMUINT4{2, 1, 7, 5}, XMUINT4{2, 2, 8, 5}, XMUINT4{2, 2, 7, 6}})
    {
        bounds[6] = edge;
        auto exposed = pack(false, 1, 3, 7, 2);
        assert(exposed.size() == 5 && exposed.back().Metadata.x == 6);
        assert(pack(true, 1, 3, 7, 2).size() == 4); // M7 takes the fallback instead.
    }
    bounds[0] = {0, 0, 0, 0}; // Disjoint leading lights cannot saturate any shared tile.
    assert(pack(false, 1, 3, 7, 2).size() == 6);

    // An owning component (three string paths) would reintroduce per-frame copies.
    return is_trivially_copyable_v<VisibleLightCandidate> ? 0 : 1;
}
"""


def test_light_candidates():
    with tempfile.TemporaryDirectory() as directory:
        root = Path(directory)
        (root / "test.cpp").write_text(fixture(), encoding="utf-8")
        if os.name == "nt":
            command = ["cl", "/nologo", "/std:c++20", "/EHsc", "/utf-8", "test.cpp", "/Fetest.exe"]
        else:
            command = [os.environ.get("CXX", "c++"), "-std=c++20", "-O2", "test.cpp", "-o", "test.exe"]
        subprocess.run(command, cwd=root, check=True)
        subprocess.run([root / "test.exe"], cwd=root, check=True)


if __name__ == "__main__":
    test_light_candidates()
