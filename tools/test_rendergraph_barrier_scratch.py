"""Record live RenderGraph barrier batches for production opaque/HiZ setups and stress cases.

python tools/test_rendergraph_barrier_scratch.py [--baseline-ref REF]
Only D3D12 and the pass draw bodies are replaced. Allocation counts exclude the recorder.
"""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

from test_rendergraph_callback_ownership import read
from test_rendergraph_replay import MOCK


def setup(gpu, label):
    i = gpu.index('    graph.AddPass(\n        "' + label + '",')
    i = gpu.index('[=](RenderGraph::PassBuilder& builder)', i)
    return gpu[i:gpu.index('\n        },', i) + len('\n        }')]


TEST = r"""
#include <array>
#include <cstdio>
#include <random>
#include "rendergraph.cpp"

static size_t allocations;
void* operator new(size_t bytes) {
    ++allocations;
    if (auto* p = malloc(bytes ? bytes : 1)) return p;
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { free(p); }
void operator delete(void* p, size_t) noexcept { free(p); }
constexpr UINT D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE=64,
    D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER=1, D3D12_RESOURCE_STATE_INDEX_BUFFER=2,
    D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT=4;
using Barrier = D3D12_RESOURCE_BARRIER;

size_t draw(bool hiz, bool useNodes, bool specialization) {
    RenderGraph graph;
    std::array<ID3D12Resource,9> resources;
    std::array<RenderGraph::ResourceHandle,9> handles;
    UINT initial[]{64,64,64,1,2,4,4,64,64};
    for (UINT i=0;i<(useNodes?9u:7u);++i) {
        resources[i].id=i;
        handles[i]=graph.ImportResource({"input",&resources[i],initial[i],initial[i],true,true,i});
    }
    auto [instances,materials,selected,vertices,indices,arguments,count,nodeVisible,nodeGeometry]=handles;
    auto depth=selected;
    UINT commandState = (specialization || useNodes) ? 64 : 4;
    auto draw=[](ID3D12GraphicsCommandList* list){list->Mark(99);};
    if (hiz) graph.AddPass("Opaque Occluder Depth",
#include "hiz.inc"
        , draw);
    else graph.AddPass("Opaque GPU Driven",
#include "opaque.inc"
        , draw);
    ID3D12GraphicsCommandList recorder;
    recorder.trace.reserve(64);
    assert(graph.Compile());

    UINT desired[]{192,hiz?128u:192u,hiz?16u:128u,useNodes?65u:1u,useNodes?66u:2u,
                   hiz?(useNodes?64u:4u):commandState,hiz?(useNodes?64u:4u):commandState,64,64};
    const unsigned hizOrder[]{3,4,5,6,7,8,0,1,2};
    std::vector<Barrier> before,after;
    for (UINT n=0;n<9;++n) {
        auto i=hiz?hizOrder[n]:n;
        if ((i<7 || useNodes) && initial[i]!=desired[i])
            before.push_back({1,i,initial[i],desired[i],i});
        if ((n<7 || useNodes) && initial[n]!=desired[n])
            after.push_back({1,n,desired[n],initial[n],n});
    }
    std::vector<Barrier> expected{{3,static_cast<UINT>(before.size())}};
    expected.insert(expected.end(),before.begin(),before.end());
    expected.push_back({4,99});
    expected.push_back({3,static_cast<UINT>(after.size())});
    expected.insert(expected.end(),after.begin(),after.end());
    size_t scratchAllocs=0;
    for (UINT frame=0;frame<256;++frame) {
        recorder.trace.clear();
        auto start=allocations;
        assert(graph.Execute(&recorder));
        scratchAllocs+=allocations-start;
        assert(recorder.trace==expected);
    }
    return scratchAllocs;
}

// Independent oracle: registration order for final-state transitions, shuffled declaration order
// per pass, repeated UAV writes, unused final states, aliased pointers and per-subresource imports.
void stress(UINT width, unsigned seed) {
    std::mt19937 rng(seed);
    RenderGraph graph;
    std::array<ID3D12Resource,65> r{};
    std::vector<UINT> order(width), state(width,0);
    std::vector<bool> prevUav(width),prevWrite(width),automatic(width);
    ID3D12GraphicsCommandList list;
    std::vector<Barrier> expected,batch;
    auto flush=[&] {
        if (!batch.empty()) expected.push_back({3,static_cast<UINT>(batch.size())});
        expected.insert(expected.end(),batch.begin(),batch.end());batch.clear();
    };
    for(UINT i=0;i<width;++i) {
        order[i]=i; r[i/2].id=i/2;
        automatic[i]=(seed%2==0 || rng()%4!=0);
        graph.ImportResource({"r",&r[i/2],0,64,true,automatic[i],i});
    }
    for (UINT p=0;p<7;++p) {
        std::shuffle(order.begin(),order.end(),rng);
        graph.AddPass("pass",[&](auto& b) {
            for(auto i:order) {
                if(rng()%4==0) continue;
                UINT desired=(rng()%3==0)?64:8;
                bool write=(rng()%2==0);
                if(write) b.Write({i},desired); else b.Read({i},desired);
                if(!automatic[i]) continue;
                if(state[i]!=desired) batch.push_back({1,r[i/2].id,state[i],desired,i});
                else if(desired==8 && prevUav[i] && (prevWrite[i]||write))
                    batch.push_back({2,r[i/2].id,0,0,UINT_MAX});
                state[i]=desired;prevUav[i]=desired==8;prevWrite[i]=write && desired==8;
            }
        },[p](auto* l){l->Mark(p);});
        flush(); expected.push_back({4,p});
    }
    for(UINT i=0;i<width;++i) if(automatic[i] && state[i]!=64) batch.push_back({1,i/2,state[i],64,i});
    flush(); assert(graph.Compile() && graph.Execute(&list) && list.trace==expected);
}

int main(int argc, char**) {
    size_t allocations=0; unsigned configs=0;
    for(bool hiz:{false,true}) for(bool nodes:{false,true}) for(bool spec:{false,true}) {
        if (hiz && spec) continue;
        allocations+=draw(hiz,nodes,spec);++configs;
    }
    for(auto width:{0u,1u,9u,15u,16u,17u,31u,64u,129u}) for(unsigned seed=0;seed<64;++seed)
        stress(width,seed);
    printf("%u opaque/HiZ executions: %zu scratch allocations. "
           "576 randomized graph traces matched the independent barrier+callback oracle.\n",configs*256,allocations);
    fflush(stdout);
#if !defined(_ITERATOR_DEBUG_LEVEL) || _ITERATOR_DEBUG_LEVEL == 0
    if(argc==1) assert(allocations==0);
#endif
}
"""


def run(ref=None, baseline=False):
    with tempfile.TemporaryDirectory() as tmp:
        d = Path(tmp)
        for name in ("rendergraph.h", "rendergraph.cpp"):
            (d/name).write_text(read(name, ref), encoding="utf-8")
        (d/"pch.h").write_text(MOCK, encoding="utf-8")
        for name in ("transientarena.h", "d3d12.h"):
            (d/name).write_text('#include "pch.h"\n', encoding="utf-8")
        gpu = read("gpudriven/gpudrivenrenderer.cpp", ref)
        for file,label in (("opaque","Opaque GPU Driven"),("hiz","Opaque Occluder Depth")):
            (d/(file+".inc")).write_text(setup(gpu,label),encoding="utf-8")
        (d/"test.cpp").write_text(TEST,encoding="utf-8")
        cmd = (["cl","/nologo","/std:c++20","/EHsc","/O2","/utf-8","/I.","test.cpp"] if os.name=="nt"
               else [os.getenv("CXX","c++"),"-std=c++20","-O2","-I.","test.cpp","-o","test.exe"])
        subprocess.run(cmd,cwd=d,check=True)
        subprocess.run([d/"test.exe",*(["baseline"] if baseline else [])],cwd=d,check=True)


if __name__=="__main__":
    parser=argparse.ArgumentParser()
    parser.add_argument("--baseline-ref")
    args=parser.parse_args()
    if args.baseline_ref:
        run(args.baseline_ref,True)
    run()
