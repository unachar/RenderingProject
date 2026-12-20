"""Record actual FramePipeline declarations through the live and cached RenderGraph paths.

Only replaces engine pass *bodies* with markers; no D3D12 device or SDK required.
Run: python tools/test_rendergraph_replay.py  (VS x64 prompt or C++20 compiler)
"""
import os
import re
import shutil
import subprocess
import tempfile
from pathlib import Path

from test_rendergraph_dispatch import MOCK as DISPATCH_MOCK, SOURCE


def frame_declarations():
    pipeline = (SOURCE / "framepipeline.cpp").read_text(encoding="utf-8-sig")
    begin = pipeline.index("RenderGraph::ImportedResource shadowDepthResource")
    end = pipeline.index("\n        }", begin)
    body = pipeline[begin:end].replace("importedShadow.Get()", "shadow")
    labels = iter(range(9))
    body, count = re.subn(
        r"\[\]\(ID3D12GraphicsCommandList\* \w+\) \{.*?\n                \}\);",
        lambda _: f"[](auto* list) {{ list->Mark({next(labels)}); }});",
        body, flags=re.S,
    )
    assert count == 9 and "RenderProfiler" not in body
    assert "graphReady = graph.CompileForRepeatedExecution();" in pipeline
    return body


RECORDER = r"""
constexpr UINT D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE = 128, D3D12_RESOURCE_STATE_DEPTH_WRITE = 16;
static UINT constructed = 0;
struct ID3D12Resource { UINT id; };
struct D3D12_RESOURCE_BARRIER {
    UINT kind, id, before, after, sub;
    bool operator==(const D3D12_RESOURCE_BARRIER&) const = default;
    static D3D12_RESOURCE_BARRIER Transition(ID3D12Resource* r, UINT before, UINT after, UINT sub) {
        ++constructed; return {1, r->id, before, after, sub};
    }
    static D3D12_RESOURCE_BARRIER UAV(ID3D12Resource* r) {
        ++constructed; return {2, r->id, 0, 0, UINT_MAX};
    }
};
using CD3DX12_RESOURCE_BARRIER = D3D12_RESOURCE_BARRIER;
struct ID3D12GraphicsCommandList {
    vector<D3D12_RESOURCE_BARRIER> trace;
    void ResourceBarrier(UINT n, const D3D12_RESOURCE_BARRIER* items) {
        assert(n); trace.push_back({3, n});
        trace.insert(trace.end(), items, items + n);
    }
    void Mark(UINT i) { trace.push_back({4, i}); }
};
"""
start = DISPATCH_MOCK.index("struct ID3D12Resource")
end = DISPATCH_MOCK.index("struct TransientArena")
MOCK = DISPATCH_MOCK[:start] + "struct D3D12_RESOURCE_DESC {};\n" + RECORDER + DISPATCH_MOCK[end:]

TEST = r"""
#include <cstdio>
#include <optional>
#include "rendergraph.cpp"
static size_t allocations;
void* operator new(size_t bytes) {
    ++allocations;
    if (void* p = malloc(bytes ? bytes : 1)) return p;
    throw bad_alloc();
}
void operator delete(void* p) noexcept { free(p); }
void operator delete(void* p, size_t) noexcept { free(p); }

void frame(RenderGraph& graph, ID3D12Resource* shadow) {
#include "frame_declarations.inc"
}

int main() {
    constexpr unsigned repeats = 4096;
    ID3D12Resource a{41}, b{57};
    RenderGraph live, cached;
    ID3D12GraphicsCommandList left, right;
    left.trace.reserve(256); right.trace.reserve(256);
    for (auto* shadow : {&a, &b}) {
        live.Reset(); cached.Reset();
        frame(live, shadow); frame(cached, shadow);
        assert(live.Compile() && cached.CompileForRepeatedExecution());
        size_t alloc[2]{}, builds[2]{};
        for (unsigned i = 0; i < repeats; ++i) {
            left.trace.clear(); right.trace.clear();
            auto n = allocations; auto c = constructed;
            assert(live.Execute(&left));
            alloc[0] += allocations - n; builds[0] += constructed - c;
            n = allocations; c = constructed;
            assert(cached.Execute(&right));
            alloc[1] += allocations - n; builds[1] += constructed - c;
            assert(left.trace == right.trace && right.trace.size() == 13);
            UINT called = 0;
            for (const auto& t : right.trace) {
                if (t.kind == 4) { assert(t.id == called); ++called; }
                if (t.kind == 1) {
                    assert(t.id == shadow->id && t.sub == UINT_MAX);
                    if (called == 1) { assert(t.before == 128 && t.after == 16); }
                    else { assert(called == 2 && t.before == 16 && t.after == 128); }
                }
            }
            assert(called == 9);
        }
        assert(builds[0] == 2 * repeats && builds[1] == 0);
#if !defined(_ITERATOR_DEBUG_LEVEL) || _ITERATOR_DEBUG_LEVEL == 0
        // This small live graph now fits the inline barrier batch too.
        assert(alloc[0] == 0 && alloc[1] == 0);
#endif
        printf("%u frames: scratch allocations %zu -> %zu, barrier constructions %zu -> %zu; "
               "all 9 pass callbacks and both recorded transitions match each frame.\n",
               repeats, alloc[0], alloc[1], builds[0], builds[1]);
    }

    // A two-resource pre-pass batch, mixed subresources, UAV read/write hazards, unused final-state
    // imports and an empty final-state batch (above) must retain the exact call boundaries.
    live.Reset(); cached.Reset();
    auto mixed = [&](auto& g) {
        auto h = g.ImportResource({"a", &a, 0, 64, true, true, 5});
        auto k = g.ImportResource({"b", &b, 0, 64, true, true, 3});
        g.ImportResource({"tail", &b, 0, 64, true, true, 4});
        g.AddPass("write", [&](auto& p) { p.Read(h, 8).Write(h, 8).Write(k, 8); }, [](auto* l) {l->Mark(7);});
        for (int i = 0; i < 2; ++i) {
            g.AddPass("read", [&](auto& p) { p.Read(k, 8).Read(h, 8); }, [](auto* l) {l->Mark(8);});
        }
    };
    mixed(live); mixed(cached);
    assert(live.Compile() && cached.CompileForRepeatedExecution());
    left.trace.clear(); right.trace.clear();
    assert(live.Execute(&left) && cached.Execute(&right) && left.trace == right.trace);
    assert((left.trace == vector<D3D12_RESOURCE_BARRIER>{
        {3,2},{1,41,0,8,5},{1,57,0,8,3},{4,7},
        {3,2},{2,57,0,0,UINT_MAX},{2,41,0,0,UINT_MAX},{4,8},{4,8},
        {3,3},{1,41,8,64,5},{1,57,8,64,3},{1,57,0,64,4}
    }));
    assert(!cached.Execute(nullptr));
    assert(cached.GetLastError() == "RenderGraph automatic barriers require a command list.");

    // Null/disabled imports, idle automatic imports, nested executions, and builder invalidation.
    cached.Reset();
    auto noop = [](auto*) {};
    auto null = cached.ImportResource({"null", nullptr, 0, 64, true});
    auto manual = cached.ImportResource({"manual", &a, 0, 64, true, false});
    cached.AddPass("logical", [&](auto& p){ p.Write(null, 8).Write(manual, 8); }, noop);
    assert(cached.CompileForRepeatedExecution() && cached.Execute(nullptr));
    cached.ImportResource({"idle", &a});
    assert(cached.CompileForRepeatedExecution() && !cached.Execute(nullptr));
    cached.Reset();
    auto fresh = cached.ImportResource({"fresh", &b, 0, 0, false, true, 7});
    optional<RenderGraph::PassBuilder> retained;
    bool nested = false;
    cached.AddPass("reenter", [&](auto& p){ retained.emplace(p); }, [&](auto* list) {
        if (!nested) {
            nested = true; ID3D12GraphicsCommandList inner;
            assert(cached.Execute(&inner) && inner.trace == list->trace); nested = false;
        }
    });
    assert(cached.CompileForRepeatedExecution());
    right.trace.clear(); assert(cached.Execute(&right) && right.trace.empty());
    retained->Write(fresh, 8);
    assert(cached.Execute(&right));
    assert((right.trace == vector<D3D12_RESOURCE_BARRIER>{{3,1},{1,57,0,8,7}}));
}
"""


def test_rendergraph_replay():
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp)
        for name in ("rendergraph.h", "rendergraph.cpp"):
            shutil.copyfile(SOURCE / name, path / name)
        (path / "pch.h").write_text(MOCK, encoding="utf-8")
        for name in ("d3d12.h", "transientarena.h"):
            (path / name).write_text('#include "pch.h"\n', encoding="utf-8")
        (path / "frame_declarations.inc").write_text(frame_declarations(), encoding="utf-8")
        (path / "test.cpp").write_text(TEST, encoding="utf-8")
        cmd = (["cl", "/nologo", "/utf-8", "/EHsc", "/O2", "/std:c++20", "/I.", "test.cpp"]
               if os.name == "nt" else
               [os.environ.get("CXX", "c++"), "-std=c++20", "-O2", "-I.", "test.cpp", "-o", "test.exe"])
        subprocess.run(cmd, cwd=path, check=True, timeout=60)
        subprocess.run([path / "test.exe"], cwd=path, check=True, timeout=10)


if __name__ == "__main__":
    test_rendergraph_replay()
