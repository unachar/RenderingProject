"""C++20: exercise solid teardown before the frame's MaterialGraphGpu::Execute.

The editor thread cannot record a pending bake while joining its worker. Keep
the real queue, polling loop, fallback decision, async launch and teardown.
Use a virtual worker clock, synthetic graph, fence and readback; no D3D12.
"""
import os
from pathlib import Path
import shutil
import subprocess
from tempfile import TemporaryDirectory


def test_solid_scene_switch():
    root = Path(__file__).resolve().parents[1] / "source"
    scene = (root / "procedural/proceduralscene.cpp").read_text(encoding="utf-8-sig")
    gpu = (root / "rendering/materialgraphshader.cpp").read_text(encoding="utf-8-sig")
    bake = (root / "editor/materialgraphbake.cpp").read_text(encoding="utf-8-sig")

    def part(text, start, end):
        i = text.index(start)
        return text[i:text.index(end, i)]

    waits = part(gpu, "    std::shared_ptr<Job> Submit(", "    void Execute(")
    waits = waits.replace("std::chrono::steady_clock::now()", "VirtualNow()")
    waits = waits.replace("std::this_thread::sleep_for(", "Poll(")
    source = r"""
#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>
using namespace std;
atomic<int> parked{}, polls{}, fallback{}, reads{}, failures{};
atomic<bool> proceed{};
thread_local int ticks;
auto VirtualNow() { return chrono::milliseconds(ticks); }
void Poll(chrono::milliseconds delay) {
    if (!ticks) ++parked;
    while (!proceed.load()) this_thread::yield();
    ticks += static_cast<int>(delay.count());
    ++polls;
}
struct CD3DX12_RANGE { size_t a,b; };
struct D3D12_PLACED_SUBRESOURCE_FOOTPRINT { size_t Offset{}; struct { size_t RowPitch=256; } Footprint; };
using SIZE_T = size_t;
bool FAILED(int hr) { return hr != 0; }
struct ID3D12Resource {
    float data[16*16*4]{};
    struct Desc { size_t Width; };
    Desc GetDesc() { return {sizeof(data)}; }
    int Map(int, const CD3DX12_RANGE*, void** dst) { *dst = data; ++reads; return 0; }
    void Unmap(int, const CD3DX12_RANGE*) {}
};
template<class T> using ComPtr = shared_ptr<T>;
namespace GraphicsDevice { uint64_t GetCompletedFence() { return 11; } }
namespace MaterialGraphGpu {
    using Texels = vector<array<float,4>>;
    struct Job;
    struct BakeDesc { Texels Program{1}; bool Custom{}; int Resolution=16; };
    constexpr int kProgramWidth=1024;
    mutex g_Mutex;
    atomic<bool> g_Cancelled{};
    struct { bool Failed{}; vector<shared_ptr<Job>> Pending; } g_State;
}
""" + part(gpu, "struct MaterialGraphGpu::Job", "namespace MaterialGraphGpu") + """
namespace MaterialGraphGpu {
""" + waits + part(gpu, "    bool IsCancelled()", "    void Shutdown()") + r"""
}
namespace ProcStudio { struct Image { int Width, Height; MaterialGraphGpu::Texels Pixels; }; }
struct NodeRequest { shared_ptr<MaterialGraphGpu::Job> Gpu; int Resolution=16; };
struct NodeResult { bool Success{}; string Error; };
NodeResult RunNode(const NodeRequest& request) {
    NodeResult result;
""" + part(bake[bake.index("    NodeResult RunNode("):], "        const int resolution =",
           "        if (!gpuDone && request.Graph.UsesCustomHlsl") + r"""
    if (!gpuDone) ++fallback;
    return {true, {}};
}
namespace MaterialGraphEditor {
    bool PrepareSolid(int, NodeRequest& request, string&) {
        request.Gpu = MaterialGraphGpu::Submit({});
        return true;
    }
}
struct SolidShape {};
struct TerrainStream {};
using SolidBuild = NodeResult;
""" + part(scene, "    struct SolidStream", "    map<EntityID, SolidStream>") + r"""
map<int,SolidStream> g_Solids;
SolidBuild BuildSolid(const NodeRequest& request) {
    ticks = 0;
    auto result = RunNode(request);
    if (!result.Success && !result.Error.empty()) ++failures;
    return result;
}
void Start(int material) {
    auto& state = g_Solids[material];
    NodeRequest request;
""" + part(scene, "            if (MaterialGraphEditor::PrepareSolid(", "\n        }\n    }") + r"""
}
int g_TerrainBuild;
void ClearSolid(TerrainStream&) { proceed = true; }
namespace ProceduralScene { void ShutdownTerrainChunks(); }
""" + part(scene, "void ProceduralScene::ShutdownTerrainChunks()", "    if (g_ChunksLoaded") + r"""
}
int main() {
    using namespace MaterialGraphGpu;
    const auto unrelated = Submit({});
    Start(7);
    const auto old = g_State.Pending.back();
    Start(8);
    const auto another = Submit({});
    while (parked != 2) this_thread::yield();
    ProceduralScene::ShutdownTerrainChunks(); // Joins the two workers before EndDraw.
    printf("two pending solids: polls=%d CPU fallback=%d withdrawn=%d\n",
           polls.load(), fallback.load(), failures.load());
    fflush(stdout);
    assert(failures == 2 && !fallback && !reads && polls == 2 && g_Solids.empty());
    assert(!IsCancelled() && g_State.Pending.size() == 2);
    assert(g_State.Pending[0] == unrelated && g_State.Pending[1] == another);
    assert(!unrelated->State && !another->State && !RunNode({old}).Success);

    proceed = false;
    Start(7); // A new scene reuses the entity ID, not the pending job.
    while (parked != 3) this_thread::yield();
    const auto active = g_State.Pending.back();
    g_State.Pending.pop_back();
    active->Readback = make_shared<ID3D12Resource>();
    active->Slices = 1;
    active->Fence = 11;
    active->State = 1; // Recorded by a previous frame; scene idle wait has succeeded.
    ProceduralScene::ShutdownTerrainChunks();
    assert(active != old && active->State == 1 && reads == 1 && failures == 2 && !fallback);

    Start(7); // A real timeout still falls back, and is not mistaken for a discarded bake.
    auto timedOut = g_State.Pending.back();
    g_Solids.at(7).Job.wait();
    ProceduralScene::ShutdownTerrainChunks();
    assert(timedOut->State == 2 && fallback == 1 && failures == 2 && !IsCancelled());
    assert(RunNode({}).Success && fallback == 2); // No GPU path.
}
"""
    compiler = os.environ.get("CXX") or ("cl" if shutil.which("cl") else "c++")
    with TemporaryDirectory() as tmp:
        work = Path(tmp)
        (work / "test.cpp").write_text(source, encoding="utf-8")
        flags = (["/nologo", "/std:c++20", "/EHsc", "/utf-8", "/O2"] if Path(compiler).stem.lower() == "cl"
                 else ["-std=c++20", "-O2", "-pthread", "-o", "test.exe"])
        subprocess.run([compiler, *flags, "test.cpp"], cwd=work, check=True, timeout=60)
        subprocess.run([str(work / "test.exe")], cwd=work, check=True, timeout=10)


if __name__ == "__main__":
    test_solid_scene_switch()
