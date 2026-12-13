"""Exercise the render-thread scene PSO lookup and reset with static dummy PSOs (C++20, no GPU)."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1] / "source/rendering"


def test_scene_pso_cache():
    source = (ROOT / "psomanager.cpp").read_text(encoding="utf-8")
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

    # Compile production keying, lookup and reset. Observe reset order at the owner boundary.
    begin = source.rindex("namespace", 0, source.index("struct FastPsoKey"))
    end = source.index("bool PsoManager::PrepareOpaqueMeshPipeline(")
    fixture = r"""
#include <cassert>
#include <cstdint>
#include <unordered_map>
using std::unordered_map;
enum class RenderMode { DEFERRED };
constexpr RenderMode m_RenderMode = RenderMode::DEFERRED;
bool m_IsDeferredGeometryPass = true;
namespace RendererSettings { bool GetComputeGBufferEnabled() { return false; } }
namespace VisibilityBuffer { bool IsAvailable() { return false; } }
namespace TransparencyEffects { bool IsOitPassActive() { return false; } }
int GetForwardRtvFormat() { return 1; }
struct ShaderDescription {
    const char *vsPath = "meshVS", *psPath = "meshPS";
    bool isModel = true, frontCounterClockwise = false, enableAlphaBlend = false, depthWrite = true;
    int cullMode = 3;
};
struct ID3D12PipelineState {} opaque, other;
struct Owners { void clear(); } m_PsoCache;
int clears, lookups;
ID3D12PipelineState* result = &opaque;
struct PsoManager {
    static void ClearScenePipelineCache();
    static bool IsDeferredMrtScenePass();
    static ID3D12PipelineState* GetOrCreateGraphicsPso(const ShaderDescription&);
    static ID3D12PipelineState* GetOrCreateGraphicsPsoSlow(const ShaderDescription&, bool, bool) {
        ++lookups;
        return result;
    }
};
""" + source[begin:end] + r"""
void Owners::clear() {
    assert(FastPsoCache().empty());
    ++clears;
}
int main() {
    ShaderDescription mesh{};
    auto lookup = [&] { return PsoManager::GetOrCreateGraphicsPso(mesh); };
    assert(lookup() == &opaque && lookup() == &opaque && lookups == 1);
    mesh.frontCounterClockwise = true;
    result = &other;
    assert(lookup() == &other && lookup() == &other && lookups == 2);
    assert(FastPsoCache().size() == 2);
    PsoManager::ClearScenePipelineCache();
    assert(clears == 1 && FastPsoCache().empty());
    result = nullptr;
    assert(!lookup() && lookups == 3 && FastPsoCache().empty());
    result = &other;
    assert(lookup() == &other && lookup() == &other && lookups == 4);
    PsoManager::ClearScenePipelineCache();
    PsoManager::ClearScenePipelineCache();
    assert(clears == 3);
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
    print("Scene PSO cache: four reset sites, warm hits, variants, reset order and retry passed")


if __name__ == "__main__":
    test_scene_pso_cache()
