"""Pass culling: only passes whose results nobody can observe are removed. No D3D12 device needed.

Run: python tools/test_rendergraph_culling.py
"""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from test_rendergraph_transient_lifetimes import MOCK, SOURCE  # noqa: E402

TEST = r"""
#include "rendergraph.cpp"
#include <random>
#include <set>
#include <string>

static vector<uint32_t> observed;
static void Observe(const RenderGraph& graph, const uint32_t* counts) {
    observed.assign(counts, counts + graph.GetExecutionOrder().size() + 1);
}

int main() {
    TransientArena arena;
    ID3D12Device device;
    ID3D12Resource output{42};
    string trace;
    auto run = [&](const char* name) { return [&trace, name](auto*) { trace += name; }; };

    for (bool culling : {false, true}) {
        RenderGraph graph;
        const auto back = graph.ImportResource({"back buffer", &output, 0});
        const auto used = graph.CreateTransientResource("used", {10});
        const auto chain = graph.CreateTransientResource("dead chain", {20});
        const auto dead = graph.CreateTransientResource("dead end", {30});
        const auto kept = graph.CreateTransientResource("exported", {40});
        graph.AddPass("A", [&](auto& p) { p.Write(used, 8); }, run("A"));
        graph.AddPass("B", [&](auto& p) { p.Write(chain, 8); }, run("B"));
        graph.AddPass("C", [&](auto& p) { p.Read(chain, 64).Write(dead, 8); }, run("C")); // dead, and so is B
        graph.AddPass("D", [&](auto& p) { p.Write(kept, 8); }, run("D"));
        graph.AddPass("E", [&](auto& p) { p.Read(used, 64); }, run("E")); // no writes: a side effect
        graph.AddPass("F", [&](auto& p) { p.Read(used, 64).Write(back, 8); }, run("F"));
        graph.Export(kept);
        if (culling) graph.EnableCulling();
        trace.clear();
        ID3D12GraphicsCommandList list;
        assert(graph.Compile() && graph.AllocateTransients(&device, arena) && graph.Execute(&list));
        assert(trace == (culling ? "ADEF" : "ABCDEF"));
        assert(graph.GetCulledPassCount() == (culling ? 2 : 0));
        assert(arena.requests.size() == (culling ? 2 : 4)); // no memory for resources of culled passes
        assert(graph.GetResource(used) && graph.GetResource(kept));

        // The observer sees one barrier count per executed pass and one for the final batch.
        RenderGraph::s_Observer = Observe;
        list.recorded.clear();
        assert(graph.Execute(&list));
        RenderGraph::s_Observer = nullptr;
        size_t total = 0;
        for (uint32_t n : observed) total += n;
        assert(observed.size() == (culling ? 5 : 7) && total == list.recorded.size());
    }

    // Random graphs against an independent definition of "observable".
    mt19937 random(1);
    size_t removed = 0;
    for (int round = 0; round < 3000; ++round) {
        const UINT resources = 1 + random() % 8, passes = 1 + random() % 12;
        RenderGraph graph;
        vector<RenderGraph::ResourceHandle> handles;
        vector<bool> transient, exported;
        for (UINT r = 0; r < resources; ++r) {
            transient.push_back(random() % 4 != 0);
            handles.push_back(transient[r] ? graph.CreateTransientResource("t", {r}) : graph.CreateLogicalResource("l"));
            exported.push_back(transient[r] && random() % 6 == 0);
            if (exported[r]) graph.Export(handles[r]);
        }
        struct Use { UINT resource; int access; };
        vector<vector<Use>> declared(passes);
        for (auto& uses : declared) {
            set<UINT> seen;
            for (UINT n = random() % 4; n > 0; --n) {
                const UINT r = random() % resources;
                if (seen.insert(r).second) uses.push_back({r, int(random() % 3)});
            }
            graph.AddPass("p", [&](auto& p) {
                for (const auto& u : uses)
                    u.access == 0 ? p.Read(handles[u.resource]) : u.access == 1 ? p.Write(handles[u.resource]) : p.ReadWrite(handles[u.resource]);
            }, [](auto*) {});
        }
        graph.EnableCulling();
        assert(graph.Compile());
        // Fixed point: start from observable passes, then add every earlier writer of something they read.
        vector<bool> alive(passes);
        for (UINT i = 0; i < passes; ++i) {
            bool writes = false;
            for (const auto& u : declared[i])
                if (u.access) writes = true, alive[i] = alive[i] || !transient[u.resource] || exported[u.resource];
            if (!writes) alive[i] = true;
        }
        for (bool changed = true; changed;) {
            changed = false;
            for (UINT i = 0; i < passes; ++i)
                for (UINT j = 0; j < i; ++j)
                    if (alive[i] && !alive[j])
                        for (const auto& read : declared[i])
                            for (const auto& write : declared[j])
                                if (read.access != 1 && write.access && read.resource == write.resource)
                                    alive[j] = changed = true;
        }
        vector<uint32_t> expected;
        for (UINT i = 0; i < passes; ++i)
            if (alive[i]) expected.push_back(i);
        assert(graph.GetExecutionOrder() == expected);
        removed += passes - expected.size();
    }
    printf("3000 random graphs match the reference, %zu passes removed\n", removed);
}
"""


def test_rendergraph_culling():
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
            command = [os.environ.get("CXX", "c++"), "-std=c++20", "-O1", "-I.", "test.cpp", "-o", "test.exe"]
        subprocess.run(command, cwd=path, check=True, timeout=90)
        subprocess.run([path / "test.exe"], cwd=path, check=True, timeout=30)


if __name__ == "__main__":
    test_rendergraph_culling()
