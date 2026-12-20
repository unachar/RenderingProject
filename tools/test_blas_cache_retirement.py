"""Compile the actual BuildScene retirement/statistics code against host-side resource doubles.

Run from the checkout: python3 tools/test_blas_cache_retirement.py [--baseline-ref 1d0c222]
The optional ref also executes the previous production code against the same fixtures.
"""
import argparse
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SOURCE = "source/rendering/raytracing.cpp"


def extract(src):
    start = src.index("    bool BuildScene(")
    # Keep the independent packed-vertex retirement loop out of this comparison.
    start = src.index("++iterator;", src.index("frame.PackedSources.begin()", start))
    start = src.index("}", src.index("}", start) + 1) + 1
    end = src.index("        g_InstanceCount =", start)
    body = src[start:end]
    assert body.count("std::erase_if(*cache,") == 1
    return body.replace("std::erase_if(*cache,", "countedErase(*cache,")


reference = """
    for (auto* c : {&frame.Geometry, &g_SharedBlas}) {
        countedErase(*c, [&](const auto& item) {
            const auto& b = item.second;
            if (b.LastSeen == g_Serial) return false;
            for (auto* p : {&b.Result,&b.Scratch,&b.Vertices,&b.Indices,&b.Clusters})
                if (*p) frame.Retired.push_back(*p);
            return true;
        });
    }
    g_BlasStats.BottomLevels = frame.Geometry.size()+g_SharedBlas.size();
    g_BlasStats.ResultBytes = 0;
    for (const auto* c : {&frame.Geometry,&g_SharedBlas}) for (const auto& [key,b] : *c) {
        if (!b.Result) continue;
        const auto width=b.Result->GetDesc().Width;
        g_BlasStats.ResultBytes+=width;
        if (b.Clusters) { ++g_BlasStats.ClusteredBottomLevels; g_BlasStats.ResultBytes+=b.Clusters->GetDesc().Width; }
        if (b.Quantized) ++g_BlasStats.Quantized;
        if (b.Compacted && b.UncompactedBytes>width) {
            ++g_BlasStats.Compacted; g_BlasStats.CompactionSavedBytes+=b.UncompactedBytes-width;
        }
    }
"""

support = r"""
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <map>
#include <memory>
#include <vector>
#include <random>
using namespace std;
using UINT = unsigned;
using UINT64 = uint64_t;
struct Stats {
    unsigned BottomLevels=0, ClusteredBottomLevels=0, Quantized=0, Compacted=0, RebuildsThisFrame=27;
    uint64_t ResultBytes=99, CompactionSavedBytes=0;
    bool operator==(const Stats&) const = default;
} g_BlasStats;
uint64_t nodes, getDescs, g_Serial=302;
struct Desc { uint64_t Width; };
struct Resource { int id; Desc GetDesc() const { ++getDescs; return {256ull*(id+1)}; } };
using Ptr=shared_ptr<Resource>;
struct BottomLevel {
    Ptr Result, Scratch, Vertices, Indices, Clusters;
    uint64_t LastSeen, UncompactedBytes;
    bool Quantized, Compacted;
};
using Tree=map<unsigned,BottomLevel>;
struct Instrumented : Tree {
    struct ReadIterator {
        Tree::const_iterator it;
        auto& operator*() const { ++nodes; return *it; }
        auto& operator++() { ++it; return *this; }
        bool operator==(const ReadIterator&) const = default;
    };
    ReadIterator begin() const { return {Tree::begin()}; }
    ReadIterator end() const { return {Tree::end()}; }
} g_SharedBlas;
template<class F> void countedErase(Instrumented& c,F fn) {
    std::erase_if(static_cast<Tree&>(c), [&](const auto& v){ ++nodes; return fn(v); });
}
struct Frame { Instrumented Geometry; vector<Ptr> Retired; };
"""

exercise = r"""
struct Output {
    Stats stats; vector<unsigned> keys; vector<int> retired;
    vector<long> beforeFence, afterFence; uint64_t reads=0;
    bool operator==(const Output&) const = default;
};
struct Sample { Output out; uint64_t visits; };
Sample run(unsigned size, unsigned livePercent, unsigned seed, void(*pass)(Frame&)) {
    mt19937 rng(seed);
    Frame f;
    g_SharedBlas.clear(); g_BlasStats={}; nodes=0; getDescs=0;
    vector<Ptr> owner;
    vector<weak_ptr<Resource>> observer;
    for(int i=0;i<149;++i) {
        owner.push_back(make_shared<Resource>(Resource{i})); observer.push_back(owner.back());
    }
    auto resource=[&]() -> Ptr { return rng()%3 ? owner[rng()%owner.size()] : Ptr{}; };
    for(unsigned i=0;i<size;++i) {
        auto& b=(i%3 ? f.Geometry : g_SharedBlas)[i];
        b.Result=resource(); b.Scratch=resource(); b.Vertices=resource(); b.Indices=resource(); b.Clusters=resource();
        b.LastSeen=rng()%100<livePercent ? g_Serial : g_Serial-1;
        b.UncompactedBytes=256u*(rng()%255);
        b.Quantized=rng()%2; b.Compacted=rng()%2;
    }
    f.Retired.push_back(owner[0]); // earlier work on this frame slot
    owner.clear();
    pass(f);
    Output o; o.stats=g_BlasStats; o.reads=getDescs;
    for(auto* c : {&f.Geometry,&g_SharedBlas}) {
        for(const auto& [key,_] : static_cast<const Tree&>(*c)) o.keys.push_back(key);
        o.keys.push_back(UINT32_MAX);
    }
    for(auto& p:f.Retired) o.retired.push_back(p->id);
    for(auto& p:observer) o.beforeFence.push_back(p.use_count());
    f.Retired.clear(); // simulate completion of the frame fence
    for(auto& p:observer) o.afterFence.push_back(p.use_count());
    return {std::move(o), nodes};
}
int main() {
    unsigned cases=0; uint64_t oldTotal=0, newTotal=0;
    for(auto size:{0u,1u,37u,899u,16384u}) for(auto live:{0u,37u,100u}) for(unsigned seed=0;seed<7;seed++) {
        auto old=run(size,live,seed,baseline);
        auto now=run(size,live,seed,current);
        assert(old.out==now.out);
        assert(old.visits==size+now.out.stats.BottomLevels && now.visits==size);
        oldTotal+=old.visits; newTotal+=now.visits; ++cases;
    }
    printf("%u cases: node visits %llu -> %llu; 16,384 live BLAS: 32768 -> 16384; "
           "stats, descriptor reads, retirement order, refs before/after fence identical\n",
           cases,(unsigned long long)oldTotal,(unsigned long long)newTotal);
}
"""


def run(ref=None):
    src = (ROOT / SOURCE).read_text(encoding="utf-8-sig")
    helper = src[src.index("    void AccumulateBlasStorageStats("):src.index("    bool BuildScene(")]
    baseline = (extract(subprocess.check_output(["git", "show", f"{ref}:{SOURCE}"], cwd=ROOT).decode())
                if ref else reference)
    unit = (support + helper + "\nvoid current(Frame& frame){\n" + extract(src) +
            "}\nvoid baseline(Frame& frame){\n" + baseline + "}\n" + exercise)
    with tempfile.TemporaryDirectory() as tmp:
        p = Path(tmp)
        (p / "probe.cpp").write_text(unit, encoding="utf-8")
        subprocess.run([*shlex.split(os.environ.get("CXX", "c++")), "-std=c++20", "-O2",
                        str(p / "probe.cpp"), "-o", str(p / "probe")], check=True)
        subprocess.run([str(p / "probe")], check=True)


def test_blas_cache_retirement():
    run()


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--baseline-ref")
    run(parser.parse_args().baseline_ref)
