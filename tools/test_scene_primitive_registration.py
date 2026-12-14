"""Run GPU-scene shared record and primitive registration on the CPU. Requires C++20, not D3D12."""
from pathlib import Path
import os
import shutil
import subprocess
from tempfile import TemporaryDirectory


def test_scene_primitive_registration():
    scene = Path(__file__).resolve().parents[1] / "source/rendering/gpuscene"
    src = (scene / "gpuscene.cpp").read_text(encoding="utf-8-sig")
    # The slots and registration code are real. Count full Data() iterations, not single slot lookups.
    source = r"""
#include <array>
#include <bit>
#include <cassert>
#include <cstdio>
#include <unordered_map>
#include <unordered_set>
#include <vector>
using namespace std;
#include "gpusceneslots.h"
using namespace DirectX;
struct ID3D12Resource {
    uint64_t address;
    uint64_t GetGPUVirtualAddress() const { return address; }
};
namespace GraphicsDevice { uint32_t GetFrameIndex() { return 1; } }
namespace GPUDrivenRenderer { void ReleasePrimitiveGeometry(uint32_t) {} }
struct : GpuSceneSlots {
    size_t scans = 0;
    struct View {
        const vector<GPUInstanceData>& data;
        size_t& scans;
        auto begin() const { ++scans; return data.begin(); }
        auto end() const { return data.end(); }
        const auto& operator[](size_t n) const { return data[n]; }
    };
    View Data() { return {GpuSceneSlots::Data(), scans}; }
} slots;
struct {
    decltype(slots)& Instances = slots;
    vector<GPUMeshData> Meshes;
    vector<uint32_t> NewMeshes, FreePrimitiveMeshes;
    unordered_map<uint32_t, vector<GPUInstanceID>> Entities;
    unordered_map<uint64_t, vector<uint32_t>> MeshLookup;
    unordered_map<uint32_t, array<uint32_t, 3>> PrimitiveLODs;
    vector<ID3D12Resource*> GeometryOwners;
    unordered_map<uint32_t, ID3D12Resource*> PrimitiveOwners;
    array<vector<ID3D12Resource*>, 3> RetiredPrimitiveOwners;
} state;
auto& Scene() { return state; }
""" + src[src.index("    uint64_t Hash("):src.index("    void SetCpuOpaqueEntity(")] + \
        src[src.index("    uint32_t RegisterMesh("):src.index("    void UpdateEntity(")] + r"""
template<class T> void checkSharedRecords() {
    // Slot 0 represents an independently edited asset, not a shared record.
    vector<T> records(1);
    unordered_map<uint64_t, vector<uint32_t>> lookup;
    vector<uint32_t> changes;
    const T original{};
    auto publish = [&](const T& value) { return RegisterShared(value, records, lookup, changes); };
    assert(publish(original) == 1 && publish(original) == 1);
    for (size_t byte = 0; byte < sizeof(T); ++byte) {
        T variant = original;
        reinterpret_cast<unsigned char*>(&variant)[byte] ^= 1;
        const auto id = publish(variant);
        assert(id == byte + 2 && publish(variant) == id);
        assert(changes.back() == id && memcmp(&records[id], &variant, sizeof(T)) == 0);
    }
    // A new lane must not ignore any of the data, even if the final equality check still works.
    assert(lookup.size() == sizeof(T) + 1 && changes.size() == sizeof(T) + 1);
    auto& bucket = lookup.at(Hash(&original, sizeof(T)));
    bucket.insert(bucket.begin(), 2); // Simulate a collision without relying on a particular key.
    changes.clear();
    assert(publish(original) == 1 && changes.empty());
    // Compare representation, not floating-point equality: signed zero and NaN payloads
    // must survive both registration and reuse, even when an unrelated record is considered first.
    for (uint32_t bits : {0u, 0x80000000u, 0x7fc00001u, 0x7fc00002u}) {
        T variant = original;
        memcpy(reinterpret_cast<unsigned char*>(&variant) + sizeof(T) - 4, &bits, sizeof(bits));
        const auto expected = bits ? uint32_t(records.size()) : 1u;
        auto& forced = lookup[Hash(&variant, sizeof(T))];
        forced.insert(forced.begin(), 2);
        assert(publish(variant) == expected && publish(variant) == expected);
        assert(memcmp(&records.at(expected), &variant, sizeof(T)) == 0);
    }
    assert(changes.size() == 3);
    // Records need not be 8-byte aligned.
    alignas(8) unsigned char unaligned[sizeof(T) + 4];
    memcpy(unaligned + 4, &original, sizeof(T));
    assert(Hash(unaligned + 4, sizeof(T)) == Hash(&original, sizeof(T)));
}
int main() {
    checkSharedRecords<GPUMeshData>();
    checkSharedRecords<GPUMaterialData>();
    ID3D12Resource a{0x100000001ull}, b{0x200000001ull}, c{0x300000001ull};
    auto publish = [](uint32_t entity, ID3D12Resource& buffer, float x = 1.f) {
        auto& ids = state.Entities[entity];
        GPUInstanceData data{};
        data.Flags = 1;
        data.Entity = entity;
        data.MeshIndex = RegisterPrimitiveMesh(entity, &buffer, 36, {}, {x,1,1});
        if (ids.empty()) ids.push_back(slots.Register(data));
        else slots.Update(ids.front(), data);
        return data.MeshIndex;
    };
    for (uint32_t i = 0; i < 256; ++i) assert(publish(i, i % 2 ? b : a) == i % 2);
    state.NewMeshes.clear();
    slots.ClearUpdates();
    // Inject an unrelated record into the same bucket: a hash hit alone must not select it.
    auto& bucket = state.MeshLookup.at(Hash(&state.Meshes[0], sizeof(GPUMeshData)));
    bucket.insert(bucket.begin(), 1);
    for (uint32_t i = 0; i < 256; ++i) assert(publish(i, i % 2 ? b : a) == i % 2);
    assert(slots.scans == 0 && slots.Updates().empty() && state.NewMeshes.empty());
    assert(publish(0, b) == 1 && slots.scans == 0); // Switch to another existing mesh.
    assert(state.PrimitiveOwners.at(0) == &a && state.RetiredPrimitiveOwners[1].empty());
    assert(publish(0, b, 2.f) == 2); // Shared old mesh: preserve others' geometry.
    assert(state.PrimitiveOwners.at(1) == &b);
    assert(publish(0, c) == 2); // Exclusive old mesh: reuse and retire the old owner.
    assert(state.PrimitiveOwners.at(2) == &c);
    assert(state.RetiredPrimitiveOwners[1] == vector<ID3D12Resource*>{&b});
    auto id = state.Entities.at(0).front();
    auto generation = slots.Generation(id);
    slots.Remove(id);
    state.Entities.erase(0);
    RetireUnusedPrimitiveMeshes();
    assert(state.FreePrimitiveMeshes == vector<uint32_t>{2});
    assert(state.RetiredPrimitiveOwners[1].back() == &c);
    // New lifetime, same entity and instance IDs. Moving to an existing mesh must leave the free slot alone.
    assert(publish(0, a) == 0 && slots.Generation(id) > generation);
    assert(publish(0, c) == 2 && state.FreePrimitiveMeshes.empty());
    assert((state.NewMeshes == vector<uint32_t>{2,2,2,2}));
}
"""
    compiler = os.environ.get("CXX") or ("cl" if shutil.which("cl") else "c++")
    with TemporaryDirectory() as tmp:
        work = Path(tmp)
        # Keep the layout checks in gpuscenetypes.h; only storage and construction are needed.
        (work / "DirectXMath.h").write_text("""
namespace DirectX {
    struct XMFLOAT3 { float x,y,z; };
    struct XMFLOAT4 { float x,y,z,w; };
    struct XMFLOAT4X4 { float m[4][4]; };
}
""", encoding="utf-8")
        (work / "test.cpp").write_text(source, encoding="utf-8")
        if Path(compiler).stem.lower() == "cl":
            flags = ["/nologo", "/std:c++20", "/EHsc", "/utf-8", "/O2", "/I.", "/I" + str(scene)]
        else:
            flags = ["-std=c++20", "-O2", "-I.", "-I" + str(scene), "-o", "test.exe"]
        subprocess.run([compiler, *flags, "test.cpp"], cwd=work, check=True, timeout=60)
        subprocess.run([str(work / "test.exe")], cwd=work, check=True, timeout=10)


if __name__ == "__main__":
    test_scene_primitive_registration()
