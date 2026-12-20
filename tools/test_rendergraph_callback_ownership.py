"""Run the opaque GPU-driven pass declarations with the real RenderGraph and DrawPlan.
Only its D3D12 draw body is replaced by a recorder. Optional: --baseline-ref <prior-git-ref>.
"""
import argparse
import os
import subprocess
import tempfile
from pathlib import Path

from test_rendergraph_replay import MOCK, SOURCE

ROOT = SOURCE.parents[1]


def read(name, ref):
    path = SOURCE / name
    if ref:
        return subprocess.check_output(["git", "show", f"{ref}:{path.relative_to(ROOT).as_posix()}"],
                                       cwd=ROOT).decode("utf-8-sig")
    return path.read_text(encoding="utf-8-sig")


def fixture(path, ref):
    for name in ("rendergraph.cpp", "rendergraph.h"):
        (path / name).write_text(read(name, ref), encoding="utf-8")
    (path / "pch.h").write_text(MOCK, encoding="utf-8")
    for name in ("d3d12.h", "transientarena.h"):
        (path / name).write_text('#include "pch.h"\n', encoding="utf-8")
    material = read("materialgraphshader.h", ref)
    i = material.index("    struct DrawPlan\n")
    plan = material[i:material.index("\n    };", i) + 7]
    # Use std::allocator underneath; tag only allocations by the real plan's PSO vector.
    field = "std::vector<ID3D12PipelineState*> Passes"
    assert plan.count(field) == 1
    (path / "plan.inc").write_text(plan.replace(field,
        "std::vector<ID3D12PipelineState*, PsoAllocator<ID3D12PipelineState*>> Passes"), encoding="utf-8")
    gpu = read("gpudriven/gpudrivenrenderer.cpp", ref)
    i = gpu.index('    graph.AddPass(\n        "Opaque GPU Driven",')
    j = gpu.index('](ID3D12GraphicsCommandList* list) {', i) + len('](ID3D12GraphicsCommandList* list) {')
    # Preserve everything between optional node imports and AddPass, including the saved resource state.
    pre = gpu.rindex("\n    }\n", gpu.index("RenderGraph::ResourceHandle nodeVisible, nodeGeometry;"), i) + 7
    decl = gpu[pre:j]
    assert decl.count("graph.AddPass") == 1
    (path / "opaque.inc").write_text(decl + """
            checkPlan(plan, useNodes, opaqueVariant); list->Mark(plan.Segments());
        }, 9);
""", encoding="utf-8")
    (path / "test.cpp").write_text(TEST, encoding="utf-8")


TEST = r"""
#include <array>
#include <cstdio>
#include "rendergraph.cpp"
using D3D12_GPU_VIRTUAL_ADDRESS = uint64_t;
struct ID3D12PipelineState { unsigned id; };
constexpr unsigned D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE=64,
    D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER=1,D3D12_RESOURCE_STATE_INDEX_BUFFER=2,
    D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT=4;
static bool countAllocations = false;
static size_t planAllocs = 0, allocs = 0, allocBytes = 0;
template <typename T> struct PsoAllocator : std::allocator<T> {
    using value_type=T;
    PsoAllocator()=default;
    template<typename U> PsoAllocator(const PsoAllocator<U>&) {}
    template<typename U> struct rebind { using other=PsoAllocator<U>; };
    T* allocate(size_t count) {
        if(countAllocations) ++planAllocs;
        return std::allocator<T>::allocate(count);
    }
};
#include "plan.inc"
void* operator new(size_t bytes) {
    if (countAllocations) {
        ++allocs; allocBytes+=bytes;
    }
    if (void* p=malloc(bytes?bytes:1)) return p;
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { free(p); }
void operator delete(void* p,size_t) noexcept { free(p); }

static std::array<ID3D12PipelineState,64> psos{};
static bool expectedNodes;
static unsigned expectedWidth, calls;
static void checkPlan(const DrawPlan& plan, bool nodes, unsigned variant) {
    assert(nodes == expectedNodes && variant == (nodes?7u:3u));
    assert(plan.Active() == (expectedWidth!=0));
    assert(plan.Passes.size() == expectedWidth && plan.TableSize==128);
    for (unsigned i=0;i<expectedWidth;++i) assert(plan.Passes[i] == &psos[i]);
    ++calls;
}

static void build(RenderGraph& graph, bool useNodes, unsigned width) {
    static std::array<ID3D12Resource,9> r;
    std::array<RenderGraph::ResourceHandle,9> h;
    for (unsigned i=0;i<9;++i) {
        r[i].id=i;
        h[i]=graph.ImportResource({"input",&r[i],0,0,true});
    }
    auto [instances,materials,selected,vertices,indices,arguments,count,nodeVisible,nodeGeometry]=h;
    DrawPlan plan; plan.Table=12345; plan.TableSize=128; plan.Generic=&psos[63];
    for (unsigned i=0;i<width;++i) plan.Passes.push_back(&psos[i]);
    const unsigned opaqueVariant=useNodes?7u:3u;
    countAllocations=true;
#include "opaque.inc"
    countAllocations=false;
}

int main(int argc,char**) {
    const bool baseline=argc>1;
    RenderGraph graph;
    ID3D12GraphicsCommandList recorder;
    unsigned frames=0; size_t activeAllocs=0, activeBytes=0, copies=0;
    for (unsigned i=0;i<300;++i) {
        expectedNodes=i%3==0;expectedWidth=i%3==2?63:0;
        planAllocs=allocs=allocBytes=0;
        graph.Reset(); build(graph,expectedNodes,expectedWidth);
        if(expectedWidth) {
            activeAllocs+=allocs; activeBytes+=allocBytes; copies+=planAllocs;
        }
        assert(graph.Compile());
        for(int k=0;k<2;++k) {
            recorder.trace.clear(); assert(graph.Execute(&recorder));
            const unsigned n=expectedNodes?9:7;
            std::vector<D3D12_RESOURCE_BARRIER> expected;
            static constexpr unsigned ids[]={0,1,2,3,4,5,6,7,8};
            unsigned state[]={192,192,128,expectedNodes?65u:1u,expectedNodes?66u:2u,
                expectedNodes||expectedWidth?64u:4u,expectedNodes||expectedWidth?64u:4u,64,64};
            expected.push_back({3,n});
            for(unsigned j=0;j<n;++j) expected.push_back({1,ids[j],0,state[j],UINT_MAX});
            expected.push_back({4,expectedWidth+1});
            expected.push_back({3,n});
            for(unsigned j=0;j<n;++j) expected.push_back({1,ids[j],state[j],0,UINT_MAX});
            assert(recorder.trace==expected);
        }
        ++frames;
    }
    assert(calls==frames*2);
    // Named std::function arguments still copy and survive destruction/reuse of the supplied function.
    graph.Reset();
    unsigned seen=0;
    RenderGraph::ExecuteCallback callback=[&,state=1u](auto*) mutable { seen=state++; };
    graph.AddPass("owned",nullptr,callback);
    callback(nullptr); assert(seen==1);
    callback={};
    assert(graph.Compile() && graph.Execute(nullptr) && seen==1 && graph.Execute(nullptr) && seen==2);

    printf("300 registrations (100 with 63 PSOs), %u opaque executions: active path %zu allocations, "
           "%zu requested bytes, %zu PSO-array allocations during AddPass.\n",calls,activeAllocs,activeBytes,copies);
    fflush(stdout);
    if (!baseline) assert(copies==0);
}
"""


def run(ref=None, baseline=False):
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp)
        fixture(path, ref)
        command = (["cl", "/nologo", "/EHsc", "/std:c++20", "/utf-8", "/O2", "/I.", "test.cpp"]
                   if os.name == "nt" else [os.getenv("CXX","c++"),"-std=c++20","-O2","test.cpp","-I.","-o","test.exe"])
        subprocess.run(command, cwd=path, check=True)
        subprocess.run([path/"test.exe", *(["baseline"] if baseline else [])], cwd=path, check=True)


if __name__ == "__main__":
    p=argparse.ArgumentParser(); p.add_argument("--baseline-ref"); args=p.parse_args()
    if args.baseline_ref:
        run(args.baseline_ref, True)
    run()
