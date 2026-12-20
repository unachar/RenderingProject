"""Compile the actual ECS dirty queue and GPU-scene occlusion decision without a D3D device."""
from pathlib import Path
import os
import shlex
import subprocess
import tempfile


GPU = Path(__file__).resolve().parents[1] / "source/rendering/gpuscene"


def test_gpu_scene_change_batch():
    source = (GPU / "gpuscene.cpp").read_text(encoding="utf-8-sig")
    start = source.index("    auto pending = GpuSceneChanges::Take();")
    end = source.index("    if (occluderChanged)", start)
    decision = source[start:end]

    fixture = r"""
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdio>
#include <map>
#include <random>
#include <set>
#include <vector>
using std::vector, std::array;
#include "gpuscenechanges.h"

using Flags = GpuSceneDirtyFlags;
struct StaticModelComponent {};
struct CountedSet {
    std::set<uint32_t> values;
    size_t calls = 0;
    bool contains(uint32_t id) {
        ++calls;
        return values.count(id) != 0;
    }
};
struct ComponentManager {
    static inline CountedSet statics;
    template<class T> static bool HasComponent(uint32_t id) { return statics.contains(id); }
};

GpuSceneChanges::PendingChanges consume(CountedSet& entities, bool& invalidated) {
    struct { CountedSet& Entities; } scene{entities};
    // The engine checks this snapshot before UpdateEntity or removal alters scene membership.
    @DECISION@
    invalidated = occluderChanged;
    return pending;
}

int main() {
    CountedSet scene;
    bool invalidated = false;
    for (unsigned i=0; i<4096; ++i) GpuSceneChanges::Notify(i);
    scene.values = {0};
    auto first = consume(scene, invalidated);
    assert(invalidated && first.Changed.size() == 4096);
    std::printf("4096 changes, first ID present: scene lookups %zu, ECS lookups %zu\n",
                scene.calls, ComponentManager::statics.calls);
    assert(scene.calls == 1 && ComponentManager::statics.calls == 0);

    for (bool reset : {false, true}) {
        if (reset) GpuSceneChanges::Reset();
        else GpuSceneChanges::Destroy(52);
        for (unsigned i=0; i<4096; ++i) GpuSceneChanges::Notify(i);
        scene.calls = ComponentManager::statics.calls = 0;
        const auto batch = consume(scene, invalidated);
        assert(batch.Changed.size() == 4096 && invalidated);
        assert(scene.calls == 0 && ComponentManager::statics.calls == 0);
    }
    // Cheap misses cannot change membership. Test a late hit through each source
    // as well as no hit at all, independently of the randomized reset/delete traffic.
    for (unsigned path=0; path<3; ++path) {
        scene.values.clear();
        ComponentManager::statics.values.clear();
        if (path == 0) scene.values.insert(4095);
        if (path == 1) ComponentManager::statics.values.insert(4095);
        for (unsigned i=4096; i>0; --i) GpuSceneChanges::Notify(i - 1);
        scene.calls = ComponentManager::statics.calls = 0;
        const auto batch = consume(scene, invalidated);
        assert(invalidated == (path < 2) && batch.Changed.front().first == 0 &&
               batch.Changed.back().first == 4095);
        assert(scene.calls == 4096 && ComponentManager::statics.calls == 4096 - (path == 0));
    }
    // Destroy+reuse, duplicate flags, reset, sorted/reverse/random IDs, misses and empty batches.
    std::mt19937 rng(0xF1A9);
    uint64_t operations = 0;
    for (unsigned frame=0; frame<900; ++frame) {
        std::map<uint32_t,Flags> ref;
        std::vector<uint32_t> deaths;
        bool reset = false;
        scene.values.clear();
        ComponentManager::statics.values.clear();
        const unsigned count = rng()%300;
        for (unsigned i=0; i<count; ++i) {
            const uint32_t id = frame%3 == 0 ? i : frame%3 == 1 ? count-1-i : rng()%128;
            const auto op = rng()%64;
            if (op == 0) {
                GpuSceneChanges::Reset();
                ref.clear(); deaths.clear(); reset = true;
            } else if (op < 9) {
                GpuSceneChanges::Destroy(id);
                ref.erase(id); deaths.push_back(id);
            } else {
                auto flags = static_cast<Flags>(rng() & 31);
                GpuSceneChanges::Notify(id, flags);
                if (flags != Flags::None) ref[id] = ref[id] | flags;
                if (op%5 == 0) {
                    GpuSceneChanges::Notify(id, Flags::Mesh); ref[id] = ref[id] | Flags::Mesh;
                }
            }
            if (frame%5 != 0 && rng()%16 == 0) scene.values.insert(id);
            if (frame%7 != 0 && rng()%16 == 0) ComponentManager::statics.values.insert(id);
            ++operations;
        }
        GpuSceneChanges::Notify(UINT32_MAX);
        bool expected = reset || !deaths.empty();
        size_t queries = 0, ecs = 0;
        for (auto& [id, flags] : ref) {
            if (expected) break;
            ++queries;
            if (scene.values.count(id)) expected = true;
            else { ++ecs; expected = ComponentManager::statics.values.count(id) != 0; }
        }
        scene.calls = ComponentManager::statics.calls = 0;
        auto batch = consume(scene, invalidated);
        assert(batch.ResetScene == reset && batch.Destroyed == deaths);
        assert(batch.Changed.size() == ref.size());
        auto out = batch.Changed.begin();
        for (auto [id, flags] : ref) { assert(out->first == id && out->second == flags); ++out; }
        assert(invalidated == expected);
        assert(scene.calls == queries && ComponentManager::statics.calls == ecs);
    }
    std::printf("PASS: 900 differential batches, %llu queue operations\n",
                static_cast<unsigned long long>(operations));
}
""".replace("@DECISION@", decision)

    with tempfile.TemporaryDirectory() as tmp:
        folder = Path(tmp)
        (folder / "DirectXMath.h").write_text(
            "#pragma once\nnamespace DirectX {struct XMFLOAT4 { float x,y,z,w; };"
            "struct XMFLOAT4X4 { float m[4][4]; };}\n", encoding="utf-8")
        src = folder / "fixture.cpp"
        src.write_text(fixture, encoding="utf-8")
        exe = folder / "fixture.exe"
        if os.name == "nt":
            command = ["cl", "/nologo", "/std:c++20", "/O2", "/EHsc", "/utf-8",
                       f"/I{folder}", f"/I{GPU}", str(src), f"/Fe:{exe}"]
        else:
            command = [*shlex.split(os.environ.get("CXX", "c++")), "-std=c++20", "-O2", "-Wall", "-Wextra",
                       "-Werror", "-I", str(folder), "-I", str(GPU), str(src), "-o", str(exe)]
        subprocess.run(command, cwd=folder, check=True)
        subprocess.run([str(exe)], cwd=folder, check=True)


if __name__ == "__main__":
    test_gpu_scene_change_batch()
