"""Compare the frame-local vertex deformation query with the prior ordered-set union.
Run: python tools/test_deformation_candidates.py (VS x64 developer prompt or $CXX).
"""
import os
from pathlib import Path
import subprocess
import tempfile

SOURCE = Path(__file__).resolve().parents[1] / "source"


def fixture():
    ecs = (SOURCE / "ecs/ecs.h").read_text(encoding="utf-8-sig")
    code = (SOURCE / "procedural/vertexdeformation.cpp").read_text(encoding="utf-8-sig")
    frame = code[code.index("void VertexDeformation::PrepareFrame("):]
    scan = "    for (EntityID entity : candidates)"
    gather = frame[frame.index("    set<GeometryKey> live;"):frame.index(scan)]
    # Keep both map evictions; skip command recording, flush and per-entity reports.
    reports = frame[frame.index(scan, frame.index("FlushPendingDispatches(commandList);")):]
    prune = reports.split("\n    }\n", 1)[1].split("    if (hasDisplacedPlane !=", 1)[0]
    return (HARNESS.replace("@VIEW@", ecs[ecs.index("class EntityView\n"):ecs.index("struct EntityData")])
            .replace("@GATHER@", gather).replace("@PRUNE@", prune))


HARNESS = r"""
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <iterator>
#include <map>
#include <random>
#include <set>
#include <type_traits>
#include <vector>
using namespace std;
using EntityID = uint32_t;
using GeometryKey = unsigned;
using CachedEntityList = const vector<EntityID>*;
constexpr EntityID g_kINVALID_ENTITY = UINT32_MAX;
@VIEW@
struct MaterialComponent { uint64_t RuntimeHandle{}; vector<uint64_t> MaterialSlots; };
struct TerrainChunkComponent { EntityID MeshSource = g_kINVALID_ENTITY; unsigned PlaneLod{}; };
struct ProceduralMotionComponent {};
template<class T> vector<EntityID> ids;
template<class T> map<EntityID,T> components;
namespace World {
    template<class T> EntityView GetView() { return EntityView(&ids<T>); }
}
namespace ComponentManager {
    template<class T> bool HasComponent(EntityID id) { return components<T>.contains(id); }
    template<class T> const T& GetComponentUnchecked(EntityID id) { return components<T>.at(id); }
}

void verify()
{
    auto& tiles = components<TerrainChunkComponent>;
    auto& bindings = components<MaterialComponent>;
    set<EntityID> expected(ids<ProceduralMotionComponent>.begin(), ids<ProceduralMotionComponent>.end());
    for (EntityID id : ids<MaterialComponent>)
        if (!tiles.contains(id) && (bindings.at(id).RuntimeHandle || !bindings.at(id).MaterialSlots.empty()))
            expected.insert(id);

    @GATHER@
    assert(equal(expected.begin(), expected.end(), candidates.begin(), candidates.end()));
    static_assert(contiguous_iterator<decltype(candidates.begin())>, "avoid one tree node per candidate");

    // The two tracking maps can hold different subsets, including stale and first/last keys.
    map<EntityID, bool> g_NativeDisplacement, native;
    map<EntityID, uint32_t> g_ReportedDisplacementLevels, levels;
    for (EntityID id = 0; id < 260; ++id)
    {
        if (id % 3 != 1)
            g_NativeDisplacement[id] = id % 2;
        if (id % 5 != 2)
            g_ReportedDisplacementLevels[id] = id + 3;
    }
    for (EntityID id : expected)
    {
        if (g_NativeDisplacement.contains(id))
            native[id] = g_NativeDisplacement.at(id);
        if (g_ReportedDisplacementLevels.contains(id))
            levels[id] = g_ReportedDisplacementLevels.at(id);
    }
    @PRUNE@
    assert(g_NativeDisplacement == native && g_ReportedDisplacementLevels == levels);
}

int main()
{
    verify();
    mt19937 rng(57);
    for (unsigned frame = 0; frame < 512; ++frame)
    {
        ids<ProceduralMotionComponent>.clear();
        ids<TerrainChunkComponent>.clear();
        ids<MaterialComponent>.clear();
        components<TerrainChunkComponent>.clear();
        components<MaterialComponent>.clear();
        for (EntityID id = 0; id < 257; ++id)
        {
            if (frame % 3 && rng() % 2)
                ids<ProceduralMotionComponent>.push_back(id);
            if (rng() % 4 == 0)
            {
                ids<TerrainChunkComponent>.push_back(id);
                components<TerrainChunkComponent>[id].MeshSource = 4;
            }
            if (frame % 5 && rng() % 2)
            {
                ids<MaterialComponent>.push_back(id);
                auto& mat = components<MaterialComponent>[id];
                mat.RuntimeHandle = rng() % 2;
                if (rng() % 2)
                    mat.MaterialSlots = {0}; // A slot with a zero handle is still a candidate.
            }
        }
        verify();
        // Change bindings without changing view membership. Never retain last frame's union.
        for (auto& [id, mat] : components<MaterialComponent>)
        {
            mat.RuntimeHandle ^= 1u;
            mat.MaterialSlots.clear();
        }
        verify();
    }
}
"""


def test_deformation_candidates():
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
    test_deformation_candidates()
