"""Exercise RenderGraph's transient intervals and arena indices without a D3D12 device.

Run: python tools/test_rendergraph_transient_lifetimes.py (C++20 or VS x64 developer prompt).
"""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

SOURCE = Path(__file__).resolve().parents[1] / "source" / "rendering"

MOCK = r"""
#pragma once
#include <cassert>
#include <climits>
#include <cstdlib>
#include <new>
#include <vector>
using namespace std;
using UINT = unsigned;
using D3D12_RESOURCE_STATES = UINT;
constexpr UINT D3D12_RESOURCE_STATE_COMMON = 0, D3D12_RESOURCE_STATE_UNORDERED_ACCESS = 8;
constexpr UINT D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES = UINT_MAX;
struct ID3D12Device {};
struct ID3D12Resource { UINT id; };
struct D3D12_RESOURCE_DESC {
    static inline UINT constructions = 0;
    UINT tag;
    UINT padding[13]{}; // Keep request storage distinct from iterator debug bookkeeping.
    D3D12_RESOURCE_DESC(UINT value = 0) : tag(value) { ++constructions; }
    bool operator==(const D3D12_RESOURCE_DESC&) const = default;
};
struct D3D12_RESOURCE_BARRIER {
    UINT id, before, after;
    bool operator==(const D3D12_RESOURCE_BARRIER&) const = default;
    static D3D12_RESOURCE_BARRIER Transition(ID3D12Resource* r, UINT before, UINT after, UINT) {
        return {r->id, before, after};
    }
    static D3D12_RESOURCE_BARRIER UAV(ID3D12Resource* r) { return {r->id, 8, 8}; }
};
using CD3DX12_RESOURCE_BARRIER = D3D12_RESOURCE_BARRIER;
struct ID3D12GraphicsCommandList {
    vector<D3D12_RESOURCE_BARRIER> recorded;
    void ResourceBarrier(UINT n, const D3D12_RESOURCE_BARRIER* items) {
        recorded.insert(recorded.end(), items, items + n);
    }
};
struct TransientArena {
    struct Request {
        D3D12_RESOURCE_DESC desc;
        UINT initial, first, last;
        bool operator==(const Request&) const = default;
    };
    vector<Request> requests;
    vector<ID3D12Resource> resources;
    vector<UINT> activations;
    UINT builds = 0;
    bool accept = true;
    bool Build(ID3D12Device*, const vector<Request>& items) {
        ++builds;
        requests = items;
        activations.clear();
        resources.clear();
        for (const auto& item : items) resources.push_back({item.desc.tag});
        return accept;
    }
    ID3D12Resource* Get(UINT i) { return &resources.at(i); }
    void Activate(UINT i, ID3D12GraphicsCommandList*) { activations.push_back(i); }
};
struct Debug { static void Log(const char*, ...) {} };
"""

TEST = r"""
#include "rendergraph.cpp"

static bool failRequestAllocation = false;
void* operator new(size_t bytes) {
    if (failRequestAllocation && bytes >= sizeof(TransientArena::Request) &&
        bytes % sizeof(TransientArena::Request) == 0) {
        failRequestAllocation = false;
        throw bad_alloc();
    }
    if (void* memory = malloc(bytes ? bytes : 1)) return memory;
    throw bad_alloc();
}
void operator delete(void* memory) noexcept { free(memory); }
void operator delete(void* memory, size_t) noexcept { free(memory); }

int main() {
    RenderGraph graph;
    TransientArena arena;
    ID3D12Device device;
    ID3D12Resource input{42};
    const auto source = graph.ImportResource({"source", &input, 64});
    const auto logical = graph.CreateLogicalResource("logical");
    assert(D3D12_RESOURCE_DESC::constructions == 0); // No transient descriptors in the import path.

    auto a = graph.CreateTransientResource("a", {10}, 64);
    auto gap = graph.CreateTransientResource("gap", {20});
    auto b = graph.CreateTransientResource("b", {30}, 8);
    auto noop = [](auto*) {};
    graph.AddPass("outer", [&](auto& outer) {
        outer.Read(b, 8).Read(source, 64);
        graph.AddPass("inner", [&](auto& inner) { inner.Read(b, 8).Read(logical); }, noop);
        outer.Write(b, 8); // The first usage becomes ReadWrite after a later pass is registered.
    }, noop);
    graph.AddPass("a", [&](auto& p) { p.Write(a, 8); }, noop);
    // Repeated mode must not cache transient addresses or skip per-execution arena activation.
    assert(graph.CompileForRepeatedExecution());
    using Requests = vector<TransientArena::Request>;
    for (int i = 0; i < 2; ++i) {
        assert(graph.AllocateTransients(&device, arena));
        assert((arena.requests == Requests{{{10}, 64, 2, 2}, {{30}, 8, 0, 1}}));
        assert(graph.GetResource(a) == arena.Get(0) && !graph.GetResource(gap));
        assert(graph.GetResource(b) == arena.Get(1) && graph.GetResource(source) == &input);
        ID3D12GraphicsCommandList list;
        assert(graph.Execute(&list));
        assert((arena.activations == vector<UINT>{1, 1, 0}));
        assert((list.recorded == vector<D3D12_RESOURCE_BARRIER>{{30, 8, 8}, {10, 64, 8}}));
    }

    // Using a previously skipped resource must renumber the compact arena, not the graph handles.
    graph.AddPass("extend", [&](auto& p) { p.Write(gap, 8).Read(a, 64); }, noop);
    assert(graph.Compile() && graph.AllocateTransients(&device, arena));
    assert((arena.requests == Requests{{{10}, 64, 2, 3}, {{20}, 0, 3, 3}, {{30}, 8, 0, 1}}));
    assert(graph.GetResource(gap) == arena.Get(1) && graph.GetResource(b) == arena.Get(2));
    ID3D12GraphicsCommandList list;
    assert(graph.Execute(&list));
    assert((arena.activations == vector<UINT>{2, 2, 0, 1, 0}));

    // Catch an allocation failure before the arena is rebuilt. Inspect the legacy
    // intermediate indices with the mock; a real caller must retry before submitting GPU work.
    failRequestAllocation = true;
    bool allocationThrew = false;
    try {
        graph.AllocateTransients(&device, arena);
    } catch (const bad_alloc&) {
        allocationThrew = true;
    }
    assert(allocationThrew && arena.builds == 3 && graph.Compile());
    arena.activations.clear();
    assert(graph.Execute(&list));
    assert((arena.activations == vector<UINT>{UINT_MAX, UINT_MAX, 0, UINT_MAX, 0}));
    assert(graph.AllocateTransients(&device, arena));
    assert(graph.GetResource(gap) == arena.Get(1) && graph.GetResource(b) == arena.Get(2));

    // Diagnostics retain declaration order rather than the order of the first bad reads.
    graph.Reset();
    a = graph.CreateTransientResource("a", {40});
    b = graph.CreateTransientResource("b", {50});
    graph.AddPass("read b", [&](auto& p) { p.Read(b); }, noop);
    graph.AddPass("read a", [&](auto& p) { p.Read(a); }, noop);
    assert(graph.Compile() && !graph.AllocateTransients(&device, arena));
    assert(graph.GetLastError() == "Transient resource must be written before reading: a");
    assert(arena.builds == 4);

    graph.Reset();
    assert(graph.Compile() && graph.AllocateTransients(&device, arena));
    assert(arena.requests.empty() && arena.builds == 5);
    assert(graph.Execute(nullptr));
    graph.Reset();
    auto only = graph.CreateTransientResource("only", {60});
    graph.AddPass("write", [&](auto& p) { p.Write(only); }, noop);
    arena.accept = false;
    assert(graph.Compile() && !graph.AllocateTransients(&device, arena));
    assert(graph.GetLastError() == "Transient arena allocation failed" && !graph.GetResource(only));
}
"""


def test_rendergraph_transient_lifetimes():
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp)
        for name in ("rendergraph.h", "rendergraph.cpp"):
            shutil.copyfile(SOURCE / name, path / name)
        (path / "pch.h").write_text(MOCK, encoding="utf-8")
        for name in ("d3d12.h", "transientarena.h"):
            (path / name).write_text('#include "pch.h"\n', encoding="utf-8")
        (path / "test.cpp").write_text(TEST, encoding="utf-8")
        if os.name == "nt":
            command = ["cl", "/nologo", "/utf-8", "/EHsc", "/std:c++20", "/I.", "test.cpp"]
        else:
            command = [os.environ.get("CXX", "c++"), "-std=c++20", "-I.", "test.cpp", "-o", "test.exe"]
        subprocess.run(command, cwd=path, check=True, timeout=60)
        subprocess.run([path / "test.exe"], cwd=path, check=True, timeout=10)


if __name__ == "__main__":
    test_rendergraph_transient_lifetimes()
