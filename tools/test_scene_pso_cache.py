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

    # Compile production path resolution, both cache levels, warmup and reset. Replace only the D3D work.
    begin = source.rindex("namespace", 0, source.index("struct FastPsoKey"))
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
struct ID3D12PipelineState {};
deque<ID3D12PipelineState> objects; // keep addresses distinct across resets
struct Handle { ID3D12PipelineState* p; ID3D12PipelineState* Get() const { return p; } };
int clears, lookups;
struct Owners : unordered_map<string, Handle> {
    void clear();
    auto find(const string& key) { ++lookups; return unordered_map<string, Handle>::find(key); }
} m_PsoCache;
struct PsoManager {
    static void ClearScenePipelineCache();
    static bool IsDeferredMrtScenePass();
    static bool PrepareOpaqueMeshPipeline();
    static ID3D12PipelineState* GetOrCreateGraphicsPso(const ShaderDescription&);
    static ID3D12PipelineState* GetOrCreateGraphicsPsoSlow(const ShaderDescription&, bool, bool);
};
""" + paths[paths.index("bool RendererPathEndsWith("):] + source[begin:create] + r"""
    if (fail) return nullptr;
    Handle newPso{&objects.emplace_back()};
""" + source[store:end] + r"""
void Owners::clear() {
    assert(FastPsoCache().empty());
    unordered_map<string, Handle>::clear();
    ++clears;
}
int main() {
    ShaderDescription mesh{};
    auto lookup = [&] { return PsoManager::GetOrCreateGraphicsPso(mesh); };
    auto* opaque = lookup();
    assert(opaque && lookup() == opaque && lookups == 1);
    mesh.frontCounterClockwise = true;
    auto* other = lookup();
    assert(other && other != opaque && lookup() == other && lookups == 2);
    assert(FastPsoCache().size() == 2);
    PsoManager::ClearScenePipelineCache();
    assert(clears == 1 && FastPsoCache().empty());
    fail = true;
    assert(!lookup() && lookups == 3 && FastPsoCache().empty());
    fail = false;
    auto* retry = lookup();
    assert(retry && retry != other && lookup() == retry && lookups == 4);
    PsoManager::ClearScenePipelineCache();
    PsoManager::ClearScenePipelineCache();
    assert(clears == 3);

    // These VS/PS pairs used to concatenate to the same owner key.
    m_RenderMode = RenderMode::FORWARD;
    mesh = {"shader/試験 1/A_VS.cso", "B_VS.csoC_PS.cso"};
    auto* first = lookup();
    mesh = {"shader/試験 1/A_VS.csoB_VS.cso", "C_PS.cso"};
    auto* second = lookup();
    assert(first && second && first != second && m_PsoCache.size() == 2);
    assert(lookup() == second);
    mesh = {"shader/試験 1/A_VS.cso", "B_VS.csoC_PS.cso"};
    assert(lookup() == first);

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
    assert(seen.size() == 192 && FastPsoCache().size() == 192 && m_PsoCache.size() == 192);

    // Requests with the same resolved shader/pass should still share the owning PSO.
    PsoManager::ClearScenePipelineCache();
    mesh = {};
    m_RenderMode = RenderMode::DEFERRED;
    visibility = true;
    assert(PsoManager::PrepareOpaqueMeshPipeline() && m_PsoCache.size() == 2);
    auto* mrt = lookup();
    mesh.psPath = "shader/hlsl/build/modellightingPS.cso";
    mesh.enableAlphaBlend = true;
    oit = false;
    sceneFormat = 10;
    assert(lookup() == mrt);
    compute = true;
    auto* visible = lookup();
    assert(visible && visible != mrt && m_PsoCache.size() == 2);
    mesh.psPath = nullptr;
    assert(lookup() == visible);
    mesh.psPath = "shader/hlsl/build/ImpostorPS.cso";
    assert(lookup() != visible && m_PsoCache.size() == 3);
    m_IsDeferredGeometryPass = false;
    auto* forward = lookup();
    assert(forward && forward != mrt && forward != visible && m_PsoCache.size() == 4);
    PsoManager::ClearScenePipelineCache();
    assert(lookup() != forward && m_PsoCache.size() == 1);
    mesh.vsPath = nullptr;
    assert(!lookup());
    mesh = {};
    mesh.psPath = nullptr;
    assert(!lookup() && m_PsoCache.size() == 1);
}
"""
    compiler = os.environ.get("CXX") or ("cl" if shutil.which("cl") else "c++")
    with tempfile.TemporaryDirectory() as tmp:
        work = Path(tmp)
        (work / "test.cpp").write_text(fixture, encoding="utf-8")
        if Path(compiler).stem.lower() == "cl":
            flags = ["/nologo", "/std:c++20", "/EHsc", "/utf-8", "/O2"]
        else:
            flags = ["-std=c++20", "-O2", "-o", "test.exe"]
        subprocess.run([compiler, *flags, "test.cpp"], cwd=work, check=True, timeout=60)
        subprocess.run([str(work / "test.exe")], cwd=work, check=True, timeout=10)
    print("Scene PSO cache: distinct path pairs, 192 states, warmup aliases, four reset sites and retry passed")


if __name__ == "__main__":
    test_scene_pso_cache()
