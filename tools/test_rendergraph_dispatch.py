"""Run the real RenderGraph on a recording command list. No Direct3D device required.

python tools/test_rendergraph_dispatch.py (VS x64 developer prompt or C++20 compiler)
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
#include <stdexcept>
#include <vector>
using namespace std;
using UINT = unsigned;
using D3D12_RESOURCE_STATES = UINT;
constexpr UINT D3D12_RESOURCE_STATE_COMMON = 0, D3D12_RESOURCE_STATE_UNORDERED_ACCESS = 8;
constexpr UINT D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES = UINT_MAX;
struct ID3D12Device {};
struct ID3D12Resource { UINT id; };
struct D3D12_RESOURCE_DESC {};
struct D3D12_RESOURCE_BARRIER {
    UINT id, before, after, sub;
    static D3D12_RESOURCE_BARRIER Transition(ID3D12Resource* r, UINT before, UINT after, UINT sub) {
        return {r->id, before, after, sub};
    }
    static D3D12_RESOURCE_BARRIER UAV(ID3D12Resource* r) { return {r->id, 8, 8, UINT_MAX}; }
};
using CD3DX12_RESOURCE_BARRIER = D3D12_RESOURCE_BARRIER;
struct ID3D12GraphicsCommandList {
    UINT width, batches = 0;
    void ResourceBarrier(UINT n, const D3D12_RESOURCE_BARRIER* items) {
        assert(n == width && batches < 3);
        for (UINT i = 0; i < n; ++i) {
            const auto& b = items[i];
            assert(b.id == i && b.before == (batches ? 8u : 0u));
            assert(b.after == (batches == 2 ? 64u : 8u) && b.sub == (batches == 1 ? UINT_MAX : i));
        }
        ++batches;
    }
};
struct TransientArena {
    struct Request { D3D12_RESOURCE_DESC desc; UINT initial, first, last; };
    bool Build(ID3D12Device*, const vector<Request>&) { abort(); }
    void Activate(UINT, ID3D12GraphicsCommandList*) { abort(); }
    ID3D12Resource* Get(UINT) { abort(); }
};
struct Debug { static void Log(const char*, ...) {} };
"""

TEST = r"""
#include "rendergraph.cpp"

static size_t allocations;
void* operator new(size_t bytes) {
    ++allocations;
    if (void* p = malloc(bytes ? bytes : 1)) return p;
    throw bad_alloc();
}
void operator delete(void* p) noexcept { free(p); }
void operator delete(void* p, size_t) noexcept { free(p); }

static size_t RegisterWithHint(UINT width, size_t hint) {
    ID3D12Resource resources[128]{};
    RenderGraph graph;
    const auto start = allocations;
    graph.ReserveResources(hint);
    for (UINT i = 0; i < width; ++i) {
        resources[i].id = i;
        assert(graph.ImportResource({"input", &resources[i], 0, 64, true, true, i}).Index == i);
    }
    graph.AddPass("write", [&](auto& b) {
        for (UINT i = 0; i < width; ++i) b.Read({i}, 8).Write({i}, 8);
    }, [](auto* list) { assert(list->batches == 1); }, hint);
    graph.AddPass("read", [&](auto& b) {
        for (UINT i = 0; i < width; ++i) b.Read({i}, 8);
    }, [](auto* list) { assert(list->batches == 2); }, hint);
    const auto registrationAllocations = allocations - start;
    ID3D12GraphicsCommandList list{width};
    assert(graph.Compile() && graph.Execute(&list) && list.batches == 3);
    return registrationAllocations;
}

int main() {
    for (UINT width : {7u, 9u, 17u, 128u}) {
        const auto unhinted = RegisterWithHint(width, 0);
        const auto hinted = RegisterWithHint(width, width + 2);
        RegisterWithHint(width, 1); // An underestimated hint does not cap the graph.
        assert(hinted < unhinted);
    }

    // Capacity failures don't register a partial pass or invalidate an existing schedule.
    RenderGraph graph;
    bool executed = false;
    graph.AddPass("old", nullptr, [&](auto*) { executed = true; });
    assert(graph.Compile());
    auto expectTooLarge = [&](auto reserve) {
        bool threw = false;
        try {
            reserve();
        } catch (const length_error&) {
            threw = true;
        }
        executed = false;
        assert(threw && graph.GetPassCount() == 1 && graph.GetLastError().empty());
        assert(graph.Execute(nullptr) && executed);
    };
    expectTooLarge([&] { graph.ReserveResources(SIZE_MAX); });
    expectTooLarge([&] {
        graph.AddPass("new", [](auto&) { abort(); }, [](auto*) { abort(); }, SIZE_MAX);
    });
    graph.Reset();

    graph.AddPass(nullptr, nullptr, nullptr, 9);
    assert(!graph.Compile() && graph.GetLastError() == "RenderGraph pass 'Unnamed Pass' has no execute callback.");
    graph.Reset();
    graph.AddPass("invalid", [](auto& b) { b.Read({}); }, [](auto*) { abort(); }, 9);
    assert(!graph.Compile() && graph.GetLastError() == "RenderGraph pass 'invalid' referenced an invalid resource.");
    ID3D12Resource resources[128]{};
    for (UINT width : {0u, 1u, 15u, 16u, 17u, 128u}) {
        graph.Reset();
        for (UINT i = 0; i < width; ++i) {
            resources[i].id = i;
            graph.ImportResource({"input", &resources[i], 0, 64, true, true, i});
        }
        bool nested = false;
        graph.AddPass("write", [&](auto& b) {
            for (UINT i = 0; i < width; ++i) b.Read({i}, 8).Write({i}, 8);
        }, [&](auto* list) {
            if (width) assert(list->batches == 1);
            if (!nested) {
                nested = true;
                ID3D12GraphicsCommandList inner{width};
                assert(graph.Execute(&inner) && inner.batches == (width ? 3u : 0u));
                nested = false;
            }
        });
        graph.AddPass("read", [&](auto& b) {
            for (UINT i = 0; i < width; ++i) b.Read({i}, 8);
        }, [&](auto* list) { if (width) assert(list->batches == 2); });
        assert(graph.Compile());
        for (UINT repeat = 0; repeat < 3; ++repeat) {
            ID3D12GraphicsCommandList list{width};
            assert(graph.Execute(&list) && list.batches == (width ? 3u : 0u));
        }
        assert(graph.Execute(nullptr) == !width);
    }

    // The final batch may exceed the widest individual pass.
    graph.Reset();
    for (UINT i = 0; i < 32; ++i) {
        auto h = graph.ImportResource({"unused", &resources[i], 0, 8, true, true, i});
        graph.AddPass("logical only", nullptr, [](auto*) {});
        assert(graph.GetResource(h) == &resources[i]);
    }
    ID3D12GraphicsCommandList tail{32};
    assert(graph.Compile() && graph.Execute(&tail) && tail.batches == 1);

    // One automatic resource plus logical inputs of increasing width: one scratch allocation, not one per pass.
    graph.Reset();
    auto target = graph.ImportResource({"output", resources, 0, 8, true, true, 0});
    for (UINT i = 1; i <= 8; ++i) {
        graph.CreateLogicalResource("logical");
        graph.AddPass("pass", [&](auto& b) {
            for (UINT j = 1; j <= i; ++j) b.Read({j});
            if (i == 8) b.Write(target, 8);
        }, [](auto*) {});
    }
    assert(graph.Compile());
    ID3D12GraphicsCommandList list{1};
    allocations = 0;
    assert(graph.Execute(&list) && list.batches == 1);
#if !defined(_ITERATOR_DEBUG_LEVEL) || _ITERATOR_DEBUG_LEVEL == 0
    assert(allocations <= 1);
#endif
}
"""


def test_rendergraph_dispatch():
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
    test_rendergraph_dispatch()
