"""Exercise VG frame sizing and the bounds passed to its consumers. C++20, no D3D device."""
import os
from pathlib import Path
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[1]
VG = ROOT / "source/virtualgeometry"


def test_vg_work_capacity():
    traversal = (VG / "virtualgeometrytraversal.cpp").read_text(encoding="utf-8-sig")
    bins = (VG / "virtualgeometrybinning.cpp").read_text(encoding="utf-8-sig")
    mesh = (ROOT / "source/rendering/meshshader/meshshaderrenderer.cpp").read_text(encoding="utf-8-sig")

    def section(src, start, end):
        i = src.index(start)
        return src[i:src.index(end, i)]

    # Replace only the device, registry and history upload. Exercise the actual slot scan,
    # history assignments, allocation requests and dispatch limits, not a second sizing formula.
    code = r"""
#include "virtualgeometrygpu.h"
#include <algorithm>
#include <bit>
#include <cassert>
#include <utility>

namespace GpuScene {
    struct Instance { uint32_t VirtualGeometryAssetIndex = UINT32_MAX; bool alive = true; };
    std::vector<Instance> slots;
    struct Stats { uint32_t InstanceSlots; };
    Stats Statistics() { return {uint32_t(slots.size())}; }
    const Instance* GetInstance(uint32_t i) {
        return i < slots.size() && slots[i].alive ? &slots[i] : nullptr;
    }
    uint64_t InstanceHistoryGeneration(uint32_t) { return 7; }
}
namespace VirtualGeometryResources {
    std::vector<VirtualGeometryGPUAsset> table;
    VirtualGeometryGPUAsset pending;
    void Prepare(int) {
        if (pending.ClusterCount) table[0] = std::exchange(pending, VirtualGeometryGPUAsset{});
    }
    const auto& AssetTable() { return table; }
}
namespace GraphicsDevice { int GetDevice() { return 0; } }
namespace RendererSettings { bool GetTwoPhaseOcclusionEnabled() { return true; } }
namespace OcclusionCulling { bool IsAvailable() { return true; } }
struct GpuSceneBuffer {
    uint32_t requested = 0, physical = 0;
    void BeginFrame(int) {}
    void Ensure(int, uint32_t count, uint32_t, int, const wchar_t*, bool) {
        requested = count;
        physical = std::max({physical, 1024u, std::bit_ceil(count)});
    }
};
struct Frame {
    GpuSceneBuffer States, Queue, Visible, First, Deferred, Second, Combined;
    GpuSceneBuffer Success, Counters, Arguments, TemporalCounters, TemporalArguments;
} frame;
namespace VirtualGeometryTraversal {
""" + section(traversal, "        struct HistoryHeader", "        struct Frame") + r"""
struct State {
    struct { uint32_t MaxSelectedClusters, MaxGroupStates; bool Enabled, TwoPassOcclusion, OcclusionCulling; } Options;
    struct { uint32_t Capacity, StateCapacity, ObjectCapacity; } Parameters;
    std::vector<HistoryHeader> HistoryScratch;
    uint32_t FrameIndex = 0, history = 0, HistoryEpoch = 123;
} data;
auto& Data() { return data; }
void PrepareHistory(int, uint32_t count) { data.history = count; }
""" + section(traversal, "        struct TraversalWork", "        uint64_t PrepareHistory(") + section(
        traversal, "    uint32_t SelectedCapacity()", "    void InvalidateHistory()") + r"""
void check(uint32_t visible, uint32_t scratchExpected, uint32_t history, bool enabled = true, bool two = true,
           uint32_t selectedLimit = 2000000, uint32_t stateLimit = 2000000) {
    int graph = 0;
    struct { uint32_t ObjectCapacity; } inputs{4096};
    auto& state = Data();
    auto& p = state.Parameters;
    state.Options = {selectedLimit, stateLimit, enabled, two, true};
""" + section(traversal, "        auto ensure = [&](GpuSceneBuffer&", "        Initialize();") + section(
        traversal, "        p.Capacity = selectedCapacity;", "        p.Assets =") + r"""
    assert(p.Capacity == visible && p.StateCapacity == scratchExpected && data.history == history);
    assert(frame.Queue.requested == scratchExpected && frame.States.requested == scratchExpected);
    assert(frame.Visible.requested == visible && frame.Success.requested == inputs.ObjectCapacity);
    assert(p.ObjectCapacity == inputs.ObjectCapacity);
    for (auto* buffer : {&frame.First, &frame.Deferred, &frame.Second, &frame.Combined})
        assert(buffer->requested == (enabled && two ? visible : 1));
    struct { uint32_t groups; void Dispatch(uint32_t n, int, int) { groups = n; } } dispatch{};
    auto* list = &dispatch;
""" + section(traversal, "                    list->Dispatch((Data().Parameters.Capacity", "\n") + r"""
    assert(dispatch.groups == (visible + 63) / 64 && dispatch.groups <= 65535);
    {
        struct { uint32_t Capacity; } state{};
""" + section(bins, "            state.Capacity = ", "\n") + section(
        mesh, "                const uint32_t nativeDispatchCapacity =", "\n") + r"""
        assert(state.Capacity == visible && nativeDispatchCapacity == visible);
    }
}
}
int main() {
    using GpuScene::slots;
    using namespace VirtualGeometryResources;
    using namespace VirtualGeometryTraversal;
    table.resize(3);
    table[0].ClusterCount = 8;
    table[0].GroupCount = 2;
    table[1].ClusterCount = 1024;
    check(1, 1, 0);
    slots.assign(3000, {0});
    check(24000, 24000, 6000); // unused large asset must not multiply the command buffer capacity
    slots[0] = {1, false};
    slots[1] = {UINT32_MAX};
    slots[2] = {2}; // not yet installed
    check(23976, 23976, 5994);
    assert(data.HistoryScratch[0].Asset == UINT32_MAX && data.HistoryScratch[0].Generation == 0);
    assert(data.HistoryScratch[1].GroupCount == 0 && data.HistoryScratch[1].Epoch == 123);
    slots[0] = {1, true};
    check(25000, 25000, 5994, true, false);
    slots.assign(3000, {1});
    check(2000000, 2000000, 0);
    slots.assign(1, {0});
    check(8, 8, 2);
    assert(frame.Visible.physical == 2097152); // retained allocation is not a dispatch limit
    check(1, 1, 2, false);
    table[0] = {};
    pending.ClusterCount = 4097;
    pending.GroupCount = 1200;
    check(4097, 4097, 1200); // Prepare publishes metadata before this frame's sizing
    check(63, 4097, 1200, true, true, 63);
    check(65, 65, 0, true, true, 2000000, 65);
    table[0].ClusterCount = 5;
    table[0].GroupCount = 7;
    table[1].ClusterCount = 2;
    table[1].GroupCount = 1;
    slots = {{0}, {1}};
    check(7, 8, 8);
    check(7, 7, 7, true, true, 2000000, 7);
    assert(data.HistoryScratch[1].GroupCount == 0);
    check(1, 1, 1, true, true, 0, 0);
    assert(data.HistoryScratch[0].GroupCount == 0 && data.HistoryScratch[1].GroupCount == 1);
    table[0].ClusterCount = table[0].GroupCount = 1u << 31;
    slots = {{0}, {0}};
    check(4000000, 4000000, 0, true, true, UINT32_MAX, UINT32_MAX);
}
"""
    with tempfile.TemporaryDirectory() as tmp:
        work = Path(tmp)
        (work / "test.cpp").write_text(code, encoding="utf-8")
        if os.name == "nt":
            command = ["cl", "/nologo", "/std:c++20", "/EHsc", "/utf-8", f"/I{VG}", "test.cpp"]
        else:
            command = [os.environ.get("CXX", "c++"), "-std=c++20", f"-I{VG}", "test.cpp", "-o", "test.exe"]
        subprocess.run(command, cwd=work, check=True, timeout=60)
        subprocess.run([work / "test.exe"], cwd=work, check=True, timeout=10)


if __name__ == "__main__":
    test_vg_work_capacity()
