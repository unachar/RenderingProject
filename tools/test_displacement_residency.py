"""Exercise production GPU-scene texture touches with a counted CPU texture manager."""
import os
from pathlib import Path
import shutil
import subprocess
from tempfile import TemporaryDirectory


def section(source, start, end):
    first = source.index(start)
    return source[first:source.index(end, first)]


root = Path(__file__).resolve().parents[1] / "source"
scene = (root / "rendering/gpuscene/gpuscene.cpp").read_text(encoding="utf-8-sig")
materials = (root / "assets/materialmanager.cpp").read_text(encoding="utf-8-sig")
fixture = r"""
#include <array>
#include <bitset>
#include <cassert>
#include <cstdint>
#include <unordered_set>
#include <utility>
#include <vector>
using namespace std;
using UINT = unsigned;
namespace FrameConstants { constexpr UINT g_kTEXTURE_SRV_START_INDEX = 100, g_kMAX_SRVS = 8; }
struct Runtime {
    array<int, 6> TextureDescriptors;
    int DisplacementTextureDescriptor = -1, Binding = 0, Revision = 0, Uses = 0;
};
vector<Runtime> runtimes(2);
bool sceneHasAssets = false;
int runtimeCacheGeneration = 0;
namespace MaterialManager {
    Runtime& GetRuntime(int handle) { return runtimes.at(handle); }
    void MarkUsed(Runtime& runtime) { ++runtime.Uses; }
    void Shutdown();
    bool MayBeSurfaceTexture(int);
}
""" + section(materials, "    std::bitset<FrameConstants::g_kMAX_SRVS>", "\n\n") + section(
    materials, "bool MaterialManager::MayBeSurfaceTexture(", "std::vector<ID3D12Resource*> MaterialManager::"
) + section(materials, "void MaterialManager::Shutdown()", "void MaterialManager::PrepareStartupAssets()") + r"""
void publish(Runtime& runtime, array<int, 6> descriptors) {
""" + section(materials, "        runtime.TextureDescriptors = descriptors;", "    }\n}") + r"""
}
namespace RenderConfiguration { int monitor = -1; int GetMonitorTextureIndex() { return monitor; } }
namespace TextureManager {
    array<int, 8> touches{};
    void TouchTexture(int d) { ++touches.at(d - 100); }
}
namespace MaterialBindings { int BuildGpuSceneMaterial(int id) { return id; } }
struct Record { int Index, Revision; unordered_set<int> Users; };
struct {
    array<pair<int, Record>, 2> AssetMaterials;
    array<int, 2> Materials;
    vector<int> NewMaterials;
} scene;
void draw() {
    TextureManager::touches.fill(0);
    scene.NewMaterials.clear();
""" + section(scene, "    scene.Stats.Meshes =", "    scene.Stats.Materials =").split("\n", 1)[1] + r"""
}
int main() {
    using TextureManager::touches;
    auto& first = runtimes[0];
    auto& second = runtimes[1];
    publish(first, {100, -1, -1, -1, -1, -1});
    publish(second, {-1, -1, -1, -1, -1, -1});
    first.DisplacementTextureDescriptor = second.DisplacementTextureDescriptor = 101;
    scene.AssetMaterials[0] = {0, {0, 1, {1, 2}}};
    scene.AssetMaterials[1] = {1, {1, 1, {3}}};
    auto& users = scene.AssetMaterials[0].second.Users;
    users.erase(1);
    draw();
    assert(touches[1] == 2 && first.Uses == 1);
    users.erase(2);
    draw();
    assert(touches[1] == 1 && first.Uses == 1);
    scene.AssetMaterials[1].second.Users.clear();
    first.Binding = 42;
    ++first.Revision;
    draw();
    assert(!touches[1] && touches[0] == 1 && first.Uses == 1);
    assert(scene.Materials[0] == 42 && scene.NewMaterials == vector<int>{0});
    users.insert(4);
    draw();
    assert(touches[1] == 1 && first.Uses == 2 && scene.NewMaterials.empty());
    users.clear();
    RenderConfiguration::monitor = 101;
    draw();
    assert(touches[1] == 2);
    RenderConfiguration::monitor = -1;
    // A timeline may hold the old AO and height descriptors even after the source was edited.
    publish(second, {-1, -1, -1, 101, -1, 107});
    publish(second, {-1, -1, -1, -1, -1, -1});
    second.DisplacementTextureDescriptor = 107;
    draw();
    assert(touches[1] == 1 && touches[7] == 1);
    assert(MaterialManager::MayBeSurfaceTexture(99) && MaterialManager::MayBeSurfaceTexture(108));
    MaterialManager::Shutdown();
    assert(!MaterialManager::MayBeSurfaceTexture(101) && !MaterialManager::MayBeSurfaceTexture(107));
}
"""


def test_displacement_residency():
    compiler = os.environ.get("CXX") or ("cl" if shutil.which("cl") else "c++")
    with TemporaryDirectory() as tmp:
        work = Path(tmp)
        (work / "test.cpp").write_text(fixture, encoding="utf-8")
        if Path(compiler).stem.lower() == "cl":
            flags = ["/nologo", "/std:c++20", "/EHsc", "/utf-8", "/O2"]
        else:
            flags = ["-std=c++20", "-O2", "-o", "test.exe"]
        subprocess.run([compiler, *flags, "test.cpp"], cwd=work, check=True, timeout=60)
        subprocess.run([str(work / "test.exe")], cwd=work, check=True, timeout=10)


if __name__ == "__main__":
    test_displacement_residency()
