"""Exercise the resolved material projection in raytracingscene.cpp with cl or c++."""
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1] / 'source'


def test_reflection_component_material():
    scene = (ROOT / 'rendering/raytracingscene.cpp').read_text(encoding='utf-8')
    # ECS, texture, graph and material-system interactions are stubbed. Use a
    # fresh geometry as in GatherRaytracingGeometry and AppendModel.
    first = scene.index('slot);', scene.index('    void SetMaterial(')) + len('slot);')
    last = scene.index('            geometry.CastShadow = ', first)
    projection = scene[first:last]
    first = scene.index('        geometry.BakedEmission = geometry.Emission;', scene.index('    void ApplyDynamicEmission('))
    bake = scene[first:scene.index('\n    }', first)]
    fixture = r'''
#include <algorithm>
#include <array>
#include <cassert>
struct XMFLOAT3 { float x, y, z; };
struct XMFLOAT4 { float x, y, z, w; };
struct NoiseDesc { unsigned Width = 0; };
enum class MaterialSurface { Opaque, Masked, Transparent };
enum class MaterialShadowMode { None, Opaque, AlphaTest, Transmittance };
struct Material {
    int RuntimeHandle = 0;
    bool LiveSurfaceOverride = false, Transparent = false;
    MaterialSurface AssetSurface = MaterialSurface::Opaque;
    MaterialShadowMode ShadowMode = MaterialShadowMode::Opaque;
    XMFLOAT4 BaseColor{.2f,.6f,.7f,1};
    XMFLOAT3 EmissiveColor{.5f,.25f,1}, AbsorptionCoefficient{};
    float EmissiveIntensity = 3, Alpha = 1, NormalScale = 1, ParallaxDepth = 0;
    float IOR = 1.5f, Transmission = .7f, Thickness = .1f, TransmissionRoughness = .1f;
    float Fresnel = .04f, Roughness = .5f, Metallic = .2f;
    int EmissiveTextureID = 8, HeightTextureID = -1;
    std::array<NoiseDesc,3> Noise{};
};
struct Geometry {
    XMFLOAT4 BaseColor{1,1,1,1}, Emission{}, BakedEmission{};
    int EmissionRevision = 0;
    std::array<NoiseDesc,3> Noise{};
    XMFLOAT3 Absorption{};
    bool UsesAssetMaterial = false, Graph = false;
    float NoiseNormalScale, ParallaxDepth, IOR, Transmission, Thickness;
    float TransmissionRoughness, Fresnel, Roughness, Metallic;
    int EmissionTexture = 0, EmissionResidentMip, HeightTexture, HeightResidentMip;
};
namespace TextureManager {
    int GetTextureResource(int id) { return id >= 0 ? id : 0; }
    void TouchTexture(int) {}
    int GetTextureResidentMip(int) { return 0; }
}
namespace MaterialSystem {
    bool IsTransparentMaterial(const Material& m) { return m.Transparent || m.Alpha < .999f; }
    bool CastsShadow(const Material& m) { return m.ShadowMode != MaterialShadowMode::None; }
    MaterialShadowMode ResolveShadowMode(const Material& m) { return m.ShadowMode; }
}
void ApplyDynamicEmission(Geometry& geometry, int, int slot) {
    if (slot == 1) {
        struct { int Texture, Revision; } texture{17, 33};
''' + bake + r'''
    }
}
void SetMaterialGraph(Geometry& g, int, const Material&) { g.Graph = true; }
Geometry project(const Material& material, int slot = 0, Geometry geometry = {}) {
    const int entity = 42;
''' + projection + r'''
    return geometry;
}
void check(XMFLOAT4 actual, XMFLOAT4 expected) {
    assert(actual.x == expected.x && actual.y == expected.y && actual.z == expected.z && actual.w == expected.w);
}
int main() {
    Material m{};
    auto plain = project(m);
    check(plain.BaseColor, m.BaseColor);
    check(plain.Emission, {.5f,.25f,1,3});
    assert(!plain.Graph && !plain.UsesAssetMaterial && !plain.EmissionTexture);
    m.ShadowMode = MaterialShadowMode::None;
    check(project(m).BaseColor, m.BaseColor);
    for (float intensity : {-1.f, 0.f}) {
        m.EmissiveIntensity = intensity;
        check(project(m).Emission, {});
    }
    m.EmissiveIntensity = 2;
    m.EmissiveColor = {};
    check(project(m).Emission, {});
    m.EmissiveColor = {-1.f, 0.f, -.5f};
    check(project(m).Emission, {});
    for (int mode = 0; mode < 7; ++mode) {
        Material excluded{};
        if (mode == 0) excluded.LiveSurfaceOverride = true;
        if (mode == 1) excluded.Transparent = true;
        if (mode == 2) excluded.AssetSurface = MaterialSurface::Masked;
        if (mode == 3) excluded.ShadowMode = MaterialShadowMode::Transmittance;
        if (mode == 4) excluded.Alpha = .4f;
        if (mode == 5) excluded.BaseColor.w = 0;
        if (mode == 6) excluded.ShadowMode = MaterialShadowMode::AlphaTest;
        auto g = project(excluded, 0, plain); // No prior tint or emission may leak through.
        check(g.BaseColor, {1,1,1,excluded.Alpha});
        check(g.Emission, {});
        assert(!g.Graph && !g.UsesAssetMaterial && !g.EmissionTexture);
    }
    Material asset{};
    asset.RuntimeHandle = 17;
    asset.BaseColor.w = .5f;
    asset.Alpha = .5f;
    auto g = project(asset);
    check(g.BaseColor, {.2f,.6f,.7f,.25f});
    check(g.Emission, {.5f,.25f,1,3});
    assert(g.Graph && g.UsesAssetMaterial && g.EmissionTexture == 8);
    auto dynamic = project(asset,1);
    check(dynamic.Emission, {1,1,1,1});
    check(dynamic.BakedEmission, g.Emission);
    assert(dynamic.EmissionTexture == 17 && dynamic.EmissionResidentMip == 0 && dynamic.EmissionRevision == 33);
}
'''
    with tempfile.TemporaryDirectory(prefix='ray_component_') as tmp:
        path = Path(tmp) / 'test.cpp'
        path.write_text(fixture, encoding='utf-8')
        exe = path.with_suffix('.exe')
        args = (['cl', '/nologo', '/std:c++20', '/EHsc', '/utf-8', path, f'/Fe:{exe}']
                if os.name == 'nt' else ['c++', '-std=c++20', path, '-o', exe])
        subprocess.run(args, cwd=tmp, check=True)
        subprocess.run([exe], cwd=tmp, check=True)
    print('PASS: opaque scene tint, emission, vertex flag, transmission exclusions, asset texture and dynamic bake')


if __name__ == '__main__':
    test_reflection_component_material()
