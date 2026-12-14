"""Exercise the render-thread scene PSO keys, lookup and reset with dummy PSOs (C++20, no GPU)."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1] / "source/rendering"


def test_scene_pso_cache():
    source = (ROOT / "psomanager.cpp").read_text(encoding="utf-8")
    paths = (ROOT / "shaderpaths.cpp").read_text(encoding="utf-8")
    for filename, functions in (
        ("graphicsdevice.cpp", ["GraphicsDevice::Uninit"]),
        ("renderconfiguration.cpp", [
            "RenderConfiguration::ApplyPendingRenderMode",
            "RenderConfiguration::InvalidateScenePipelineCache",
            "RenderConfiguration::ApplyPendingHdr",
        ]),
    ):
        caller = (ROOT / filename).read_text(encoding="utf-8")
        assert "m_PsoCache.clear()" not in caller
        for function in functions:
            start = caller.index("void " + function + "()")
            assert "PsoManager::ClearScenePipelineCache();" in caller[start:caller.index("\n}", start)]

    # Compile production path resolution, canonical lookup/ownership, warmup and reset. Replace only the D3D work.
    begin = source.rindex("namespace", 0, source.index("struct ScenePsoLookup"))
    create = source.index("    ComPtr<ID3DBlob> vsBlob;", begin)
    end = source.index("\n}", create) + 2
    store = source.rindex("\n\n", create, end) + 2
    fixture = r"""
#include <cassert>
#include <cstdint>
#include <cstring>
#include <deque>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>
using namespace std;
using UINT = unsigned;
using DXGI_FORMAT = unsigned;
constexpr DXGI_FORMAT DXGI_FORMAT_UNKNOWN = 0;
enum class RenderMode { FORWARD, DEFERRED };
RenderMode m_RenderMode = RenderMode::DEFERRED;
bool m_IsDeferredGeometryPass = true;
bool compute, visibility, oit, fail;
DXGI_FORMAT sceneFormat = 10;
namespace RendererSettings { bool GetComputeGBufferEnabled() { return compute; } }
namespace VisibilityBuffer { bool IsAvailable() { return visibility; } }
namespace TransparencyEffects { bool IsOitPassActive() { return oit; } }
DXGI_FORMAT GetForwardRtvFormat() { return sceneFormat; }
struct ShaderDescription {
    const char *vsPath = "shader/hlsl/build/modelshaderVS.cso", *psPath = "shader/hlsl/build/modelshaderPS.cso";
    bool isModel = true, frontCounterClockwise = false, enableAlphaBlend = false, depthWrite = true;
    int cullMode = 3;
};
struct ID3D12PipelineState { bool live = true; };
deque<ID3D12PipelineState> objects; // keep addresses distinct across resets
int clears, attempts, live;
template<class T> struct ComPtr {
    T* p;
    explicit ComPtr(T* value) : p(value) { ++live; }
    ComPtr(ComPtr&& other) noexcept : p(exchange(other.p, nullptr)) {}
    ~ComPtr() { if (p) { assert(p->live); p->live = false; --live; } }
    T* Get() const { assert(p && p->live); return p; }
};
struct NamedOwners { void clear(); } m_PsoCache;
struct ConstantHash {
    using is_transparent = void;
    template<class Key> size_t operator()(const Key&) const noexcept { return 0; }
};
struct PsoManager {
    static void ClearScenePipelineCache();
    static bool IsDeferredMrtScenePass();
    static bool PrepareOpaqueMeshPipeline();
    static ID3D12PipelineState* GetOrCreateGraphicsPso(const ShaderDescription&);
    static ID3D12PipelineState* GetOrCreateGraphicsPsoSlow(const ShaderDescription&, bool, bool);
};
""" + paths[paths.index("bool RendererPathEndsWith("):] + source[begin:create] + r"""
    assert(string_view(owned.Vs.data()) == lookup.Vs && string_view(owned.Ps.data()) == lookup.Ps);
    ++attempts;
    if (fail) return nullptr;
    ComPtr<ID3D12PipelineState> newPso{&objects.emplace_back()};
""" + source[store:end] + r"""
void NamedOwners::clear() {
    assert(ScenePsoCache().empty());
    assert(live == 0);
    ++clears;
}
int main() {
    ShaderDescription mesh{};
    auto lookup = [&] { return PsoManager::GetOrCreateGraphicsPso(mesh); };
    auto* opaque = lookup();
    assert(opaque && lookup() == opaque && attempts == 1);
    mesh.frontCounterClockwise = true;
    auto* other = lookup();
    assert(other && other != opaque && lookup() == other && attempts == 2);
    assert(ScenePsoCache().size() == 2);
    PsoManager::ClearScenePipelineCache();
    assert(clears == 1 && ScenePsoCache().empty() && !opaque->live && !other->live);
    fail = true;
    assert(!lookup() && attempts == 3 && ScenePsoCache().empty());
    fail = false;
    auto* retry = lookup();
    assert(retry && retry != other && lookup() == retry && attempts == 4);
    PsoManager::ClearScenePipelineCache();
    PsoManager::ClearScenePipelineCache();
    assert(clears == 3);

    // These VS/PS pairs used to concatenate to the same owner key.
    m_RenderMode = RenderMode::FORWARD;
    mesh = {"shader/試験 1/A_VS.cso", "B_VS.csoC_PS.cso"};
    auto* first = lookup();
    mesh = {"shader/試験 1/A_VS.csoB_VS.cso", "C_PS.cso"};
    auto* second = lookup();
    assert(first && second && first != second && ScenePsoCache().size() == 2);
    assert(lookup() == second);
    mesh = {"shader/試験 1/A_VS.cso", "B_VS.csoC_PS.cso"};
    assert(lookup() == first);

    // Short and long, unaligned names with common prefixes, changed/freed immediately after use.
    vector<ID3D12PipelineState*> recorded;
    for (int pass = 0; pass < 2; ++pass) {
        for (int i = 0; i < 128; ++i) {
            string vs = "#" + string(i / 2, 'v') + "VS.cso";
            string ps = "#" + string(i % 2, 'p') + "PS.cso";
            mesh = {vs.c_str() + 1, ps.c_str() + 1};
            auto* result = lookup();
            assert(result && lookup() == result);
            if (pass == 0) recorded.push_back(result);
            else assert(result == recorded[i]);
            vs.assign(1024, 'x');
            ps.assign(1024, 'y');
        }
        assert(ScenePsoCache().size() == 130 && live == 130);
    }
    mesh = {"shader/試験 1/A_VS.cso", "B_VS.csoC_PS.cso"};
    assert(lookup() == first);
    mesh = {"shader/試験 1/A_VS.csoB_VS.cso", "C_PS.cso"};
    assert(lookup() == second);

    // Vary layout, winding, alpha, depth write, OIT, format and culling independently.
    PsoManager::ClearScenePipelineCache();
    mesh = {};
    unordered_set<ID3D12PipelineState*> seen;
    for (unsigned bits = 0; bits < 64; ++bits) {
        mesh.isModel = bits & 1;
        mesh.frontCounterClockwise = bits & 2;
        mesh.enableAlphaBlend = bits & 4;
        mesh.depthWrite = bits & 8;
        oit = bits & 16;
        sceneFormat = bits & 32 ? 28 : 10;
        for (mesh.cullMode = 1; mesh.cullMode <= 3; ++mesh.cullMode) {
            auto* variant = lookup();
            assert(variant && seen.insert(variant).second && lookup() == variant);
        }
    }
    assert(seen.size() == 192 && ScenePsoCache().size() == 192 && live == 192);

    // Requests with the same resolved shader/pass should still share the owning PSO.
    PsoManager::ClearScenePipelineCache();
    mesh = {};
    m_RenderMode = RenderMode::DEFERRED;
    visibility = true;
    assert(PsoManager::PrepareOpaqueMeshPipeline() && ScenePsoCache().size() == 2);
    auto* mrt = lookup();
    mesh.psPath = "shader/hlsl/build/modellightingPS.cso";
    mesh.enableAlphaBlend = true;
    oit = false;
    sceneFormat = 10;
    assert(lookup() == mrt);
    compute = true;
    auto* visible = lookup();
    assert(visible && visible != mrt && ScenePsoCache().size() == 2);
    mesh.psPath = nullptr;
    assert(lookup() == visible);
    mesh.psPath = "shader/hlsl/build/ImpostorPS.cso";
    assert(lookup() != visible && ScenePsoCache().size() == 3);
    m_IsDeferredGeometryPass = false;
    auto* forward = lookup();
    assert(forward && forward != mrt && forward != visible && ScenePsoCache().size() == 4);
    PsoManager::ClearScenePipelineCache();
    assert(lookup() != forward && ScenePsoCache().size() == 1);
    mesh.vsPath = nullptr;
    assert(!lookup());
    mesh = {};
    mesh.psPath = nullptr;
    assert(!lookup() && ScenePsoCache().size() == 1);

    // The old fast hash could not distinguish a null path from an empty name.
    mesh = {"", ""};
    assert(lookup());
    mesh.vsPath = nullptr;
    assert(!lookup());
    mesh = {"", nullptr};
    assert(!lookup());
    PsoManager::ClearScenePipelineCache();

    // Preserve the owning resolver API, including all deferred aliases and exact suffixes.
    for (const auto& [name, resolved] : vector<pair<string, string>>{
             {"colorshaderPS", "colorshaderPS_MRT"}, {"colorshader3dPS", "colorshader3dPS_MRT"},
             {"ImpostorPS", "ImpostorPS_MRT"}, {"modelshaderPS", "DeferredPS"},
             {"modellightingPS", "DeferredPS"}, {"modellighingspeculerPS", "DeferredPS"}}) {
        string path = "custom/" + name + ".cso";
        assert(ResolvePixelShaderPathForRenderMode(path, RenderMode::FORWARD) == path);
        assert(ResolvePixelShaderPathForRenderMode(path, RenderMode::DEFERRED) ==
               "shader/hlsl/build/" + resolved + ".cso");
        path += ".old";
        assert(ResolvePixelShaderPathForRenderMode(path, RenderMode::DEFERRED) == path);
    }
}
"""
    compiler = os.environ.get("CXX") or ("cl" if shutil.which("cl") else "c++")
    with tempfile.TemporaryDirectory() as tmp:
        work = Path(tmp)
        if Path(compiler).stem.lower() == "cl":
            flags = ["/nologo", "/std:c++20", "/EHsc", "/utf-8", "/O2"]
        else:
            flags = ["-std=c++20", "-O2", "-o", "test.exe"]
        collisions = fixture.replace("ScenePsoHash, ScenePsoEqual", "ConstantHash, ScenePsoEqual")
        assert collisions != fixture
        for variant in (fixture, collisions):
            (work / "test.cpp").write_text(variant, encoding="utf-8")
            subprocess.run([compiler, *flags, "test.cpp"], cwd=work, check=True, timeout=60)
            subprocess.run([str(work / "test.exe")], cwd=work, check=True, timeout=10)
    print("Scene PSO cache: normal + forced collision, 130 path pairs, 192 states, aliases, release and retry passed")


if __name__ == "__main__":
    test_scene_pso_cache()
