"""CPU regression for the exact host launch, HLSL reservation/guard, and fallback command offsets."""
import os
from pathlib import Path
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[1]


def read(path):
    return (ROOT / path).read_text(encoding="utf-8-sig")


def section(src, start, end):
    first = src.index(start)
    return src[first:src.index(end, first)]


def test_meshlet_cluster_dispatch():
    driver = read("source/rendering/gpudriven/gpudrivenrenderer.cpp")
    renderer = read("source/rendering/meshshader/meshshaderrenderer.cpp")
    header = read("source/rendering/meshshader/meshshaderrenderer.h")
    builder = read("source/rendering/meshlets/meshletbuilder.cpp")
    compact = read("shader/hlsl/GPUDrivenCompactCS.hlsl")
    cluster = read("shader/hlsl/ClusterCullingCS.hlsl")
    reset = read("shader/hlsl/GPUDrivenResetCS.hlsl")
    generate = read("shader/hlsl/GenerateIndirectCommandsCS.hlsl")
    native = read("shader/hlsl/VirtualGeometryTraversalCS.hlsl")

    # Record zero is written by the reset & compact passes. Other consumers bind it read-only
    # or, for command generation, increment only the invalid-command feedback DWORD at +8.
    assert "gCount.Store4(0, 0)" in reset
    assert "gCount.InterlockedAdd(8, 1, unused)" in generate
    assert generate.count("gCount.") == 2 and "gCount.Load(0)" in generate
    assert "ObjectCount.Load(0)" in native and "ObjectCount.Interlocked" not in native
    assert "const uint32_t limits[] = {data.Slots, buffers.Commands.Capacity(), data.Meshes};" in driver
    assert "uint32_t capacity, uint32_t maxPossibleObjects, uint32_t meshes" in header
    assert "p.ObjectCapacity = capacity;" in renderer
    assert "prepare(f.Fallback, capacity, 24);" in renderer
    assert "data.ObjectCapacity,\n                                              Current().Fallback.Resource(), 0, data.Count, 0" in renderer
    assert "const uint slot = id.x;" in compact and "if (slot < Slots)" in compact
    assert compact.count("gCount.InterlockedCompareExchange(") == 1
    assert compact.count("InterlockedAdd(s_GroupVisibleCount, 1u, localOffset)") == 1

    caller = section(driver, "        MeshShaderRenderer::Prepare(", "\n    }")
    bounds = section(driver, "    const uint32_t maxPossibleCommands = ", "\n    graph.AddPass(")
    run = section(renderer, "            [maxPossibleObjects](ID3D12GraphicsCommandList* list) {",
                  ");\n        const bool indirectCull").lstrip()
    launch = section(builder, "    std::array<uint32_t, 3> DispatchDimensions(", "} // 名前空間 Meshlets")
    map_start = cluster.index("    uint object = group")
    map_end = cluster.index(";", cluster.index("uint commandOffset = ", map_start)) + 1
    mapping = cluster[map_start:map_end].replace("return;", "return UINT32_MAX;")
    reservation = section(compact, "    if (groupIndex == 0u && s_GroupVisibleCount", "\n    GroupMemoryBarrier")
    code = r"""
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>
using namespace std;
using uint = uint32_t;
struct uint3 { uint x, y, z; };
struct ID3D12GraphicsCommandList {
    uint x=0,y=0,z=0,calls=0;
    void SetPipelineState(void*) {}
    void Dispatch(uint a,uint b,uint c){ assert(calls==0);++calls;x=a;y=b;z=c; }
};
void BindCompute(ID3D12GraphicsCommandList*) {}
namespace RenderProfiler { struct ScopedEvent { ScopedEvent(const char*,ID3D12GraphicsCommandList*){} }; }
struct Handle { void* Get() const { return nullptr; } };
struct State { Handle ClusterPSO; };
State Data() { return {}; }
namespace Meshlets {
""" + launch + r"""
}
namespace MeshShaderRenderer {
uint expectedCapacity, bound;
ID3D12GraphicsCommandList list{};
void Prepare(int,int,int,int,int,void*,void*,void*,uint32_t capacity,uint32_t maxPossibleObjects,uint32_t) {
    assert(capacity==expectedCapacity);bound=maxPossibleObjects;list={};
    auto run =
""" + run + r""";
    run(&list);
}
}
struct Count {
    uint written=0, overflow=0;
    uint Load(uint addr) { assert(addr==0); return written; }
    void InterlockedCompareExchange(uint addr, uint expected, uint next, uint& observed) {
        assert(addr==0); observed=written; if (observed==expected) written=next;
    }
    void InterlockedAdd(uint addr,uint count,uint& unused) {
        assert(addr==4);unused=overflow;overflow+=count;
    }
};
void reserve(Count& gCount, uint s_GroupVisibleCount, uint Capacity) {
    uint groupIndex=0,s_GroupBaseIndex=0,s_GroupAllowedCount=0;
    const uint before=gCount.written;
""" + reservation + r"""
    if(s_GroupVisibleCount) {
        assert(s_GroupBaseIndex==min(before,Capacity));
        assert(s_GroupAllowedCount==min(Capacity-before,s_GroupVisibleCount));
    }
}
uint64_t offset(uint3 group, Count ObjectCount, uint ObjectCapacity){
""" + mapping + r"""
    return commandOffset;
}
void check(uint slots,uint capacity,uint mode) {
    MeshShaderRenderer::expectedCapacity=capacity;
    struct Buffer { uint size; uint Capacity() const { return size; } void* Resource() const {return nullptr;} };
    struct { Buffer Visible,Count,Commands; } frame{{capacity},{4},{capacity}};
    int graph=0,instances=0,visible=0,count=0,arguments=0,meshes=12;
""" + bounds + "\n" + caller + r"""
    auto list=MeshShaderRenderer::list;
    const uint bound=std::min(slots,capacity);
    assert(MeshShaderRenderer::bound==bound);
    assert(list.calls==(bound!=0));
    assert(list.x==min(bound,65535u));
    if(bound) assert(list.y==(bound+list.x-1)/list.x && list.z==1);
    Count actual{};
    uint accepted=0;
    // Independent masks: all hidden, all active, or mixed holes/non-mesh/imposter slots.
    for(uint begin=0;begin<slots;begin+=64) {
        uint local=0;
        for(uint slot=begin;slot<min(begin+64,slots);++slot)
            local+= mode==1 || (mode==2 && slot%9!=0 && slot%4==0);
        accepted+=local;
        reserve(actual,local,capacity);
    }
    assert(actual.written==min(accepted,capacity));
    assert(actual.overflow==accepted-actual.written && actual.written<=bound);
    uint observed=0;
    for(uint y=0;y<list.y;++y) for(uint x=0;x<list.x;++x) {
        const uint64_t o=offset({x,y,0},actual,capacity);
        if(o!=UINT32_MAX) assert(o==24ull*observed++);
    }
    assert(observed==actual.written);
}
int main() {
    for(uint slots : {0u,1u,3u,63u,64u,65u,1000u,1024u,3000u,65534u,65535u,65536u,131069u,131070u,131071u})
        for(uint capacity : {0u,1u,1024u,4096u,65535u,65536u,262144u})
            for(uint mode=0;mode<3;++mode) check(slots,capacity,mode);
    check(4000000u,4194304u,1); // 2-D launch at production-scale, including its final partial row.
    std::puts("PASS: 316 compact/dispatch cases; exact fallback byte offsets; 1,024->3 and 4,096->3,000 groups");
}
"""
    with tempfile.TemporaryDirectory() as t:
        path = Path(t)
        (path / "test.cpp").write_text(code, encoding="utf-8")
        if os.name == "nt":
            command = ["cl", "/nologo", "/EHsc", "/utf-8", "/std:c++20", "test.cpp"]
        else:
            command = [os.environ.get("CXX", "c++"), "-std=c++20", "-O2", "test.cpp", "-o", "test.exe"]
        subprocess.run(command, cwd=path, check=True, timeout=60)
        subprocess.run([path / "test.exe"], cwd=path, check=True, timeout=20)


if __name__ == "__main__":
    test_meshlet_cluster_dispatch()
