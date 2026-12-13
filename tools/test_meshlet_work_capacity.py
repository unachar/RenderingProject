"""CPU regression for the meshlet work bound and work-graph routing. C++20; no D3D device."""
import os
from pathlib import Path
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[1]


def test_meshlet_work_capacity():
    cpp = (ROOT / "source/rendering/meshshader/meshshaderrenderer.cpp").read_text(encoding="utf-8-sig")
    nodes = (ROOT / "source/virtualgeometry/virtualgeometrymeshnodes.h").read_text(encoding="utf-8-sig")

    def section(source, start, end):
        first = source.index(start)
        return source[first:source.index(end, first)]

    preparation = section(cpp, "        s.Options.MaxMeshlets = clamp(", "            VirtualGeometryTraversal::Prepare(")
    before, work = preparation.split("        try\n        {")
    params = section(cpp, "        p.VP = GPUVisibility::CullingViewProjection();", "        p.Meshes = meshes;")
    launch = section(cpp, "                    if (VirtualGeometryMeshNodes::Ready(meshletVariant))",
                     "                        RenderProfiler::ScopedEvent nodeProfile")
    # Extract the same preparation, dispatch and draw arguments that share the GPU counters.
    code = r"""
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <vector>
using namespace std;
namespace GpuScene {
    struct Stats { uint32_t InstanceSlots, ActiveInstances; } stats;
    Stats Statistics() { return stats; }
}
namespace MeshletManager {
    struct Range { uint32_t MeshletCount; };
    vector<Range> testRanges;
    const auto& Ranges() { return testRanges; }
    void Prepare(int, uint32_t) {}
}
namespace VirtualGeometryMeshNodes {
""" + section(nodes, "    inline constexpr uint32_t ChunkClusters", "    enum class Variant") + r"""
    uint32_t dispatched;
    bool DispatchPipline(int, int, uint32_t count) {
        dispatched = count;
        return count <= MaxClusters;
    }
}
struct State {
    struct { uint32_t MaxMeshlets; } Options;
    struct { uint32_t Capacity, ObjectCapacity; } Parameters;
""" + section(cpp, "            uint32_t FrameIndex = 0, ObjectCapacity", "            uint64_t ComputeSerial") + r"""
} s;
auto& Data() { return s; }
struct Buffer {
    uint32_t requested = 0;
    uint32_t Capacity() const {
        uint32_t n = 1024;
        while (n < requested) n *= 2;
        return n;
    }
};
struct { Buffer Candidates, Visible, Counters, Arguments, Fallback; } f;
auto& Current() { return f; }
struct List { uint32_t groups; void Dispatch(uint32_t x, int, int) { groups = x; } };
void check(uint32_t slotsIn, uint32_t capacity, uint32_t limit, uint32_t expected) {
    auto& data = s;
    GpuScene::stats = {slotsIn, slotsIn};
    s.Options.MaxMeshlets = limit;
    s.ObjectCapacity = capacity;
    int graph = 0, commands = 0, meshletVariant = 0;
    uint32_t meshes = static_cast<uint32_t>(MeshletManager::testRanges.size());
    auto prepare = [](Buffer& buffer, uint32_t count, uint32_t stride) { buffer.requested = count; };
    auto& p = s.Parameters;
""" + before.split("auto& f = Current();")[0] + work + params.split("}")[-1] + r"""
    assert(p.Capacity == expected && f.Candidates.requested == expected && f.Visible.requested == expected);
    assert(f.Fallback.requested == capacity && p.ObjectCapacity == capacity);
    List commandsList{};
    auto* list = &commandsList;
""" + section(cpp, "                list->Dispatch((Data().Parameters.Capacity", "\n") + r"""
    assert(list->groups == (expected + 63) / 64 && list->groups <= 65535);
    bool meshletNodes = false;
""" + launch.split("{", 1)[1] + section(cpp, "                        meshletNodes =", "\n                    }") + r"""
    assert(meshletNodes && VirtualGeometryMeshNodes::dispatched == expected);
}
int main() {
    using namespace MeshletManager;
    check(0, 1024, 2000000, 1);
    testRanges = {{0}, {3}, {8}, {1}};
    check(3000, 4096, 2000000, 24000);
    check(3000, 4096, 1, 1);  // whole-object fallback
    testRanges = {{0}, {1}};     // an older prepared range can still be larger
    check(3000, 4096, 2000000, 24000);
    check(3000, 1024, 2000000, 8192);
    s = {};
    testRanges = {{1}};
    for (uint32_t n : {1u, 63u, 64u, 65u, 65535u, 65536u, 131069u, 131070u, 131071u})
        check(n, n, 2000000, n);
    testRanges = {{1024}};
    check(4096, 4096, 4000000, 4000000); // rounded allocation exceeds 32 work-graph chunks
    testRanges = {{65536}};
    check(65536, 65536, UINT32_MAX, 4000000); // 32-bit multiply would wrap to zero
    check(65536, 65536, 0, 1);
}
"""
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp)
        (path / "test.cpp").write_text(code, encoding="utf-8")
        if os.name == "nt":
            command = ["cl", "/nologo", "/std:c++20", "/EHsc", "/utf-8", "test.cpp"]
        else:
            command = [os.environ.get("CXX", "c++"), "-std=c++20", "test.cpp", "-o", "test.exe"]
        subprocess.run(command, cwd=path, check=True, timeout=60)
        subprocess.run([path / "test.exe"], cwd=path, check=True, timeout=10)


if __name__ == "__main__":
    test_meshlet_work_capacity()
