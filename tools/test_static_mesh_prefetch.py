"""Run the static bake prefetch and load paths with a fault-injecting reader (C++20)."""
import os
from pathlib import Path
import shutil
import subprocess
from tempfile import TemporaryDirectory


models = Path(__file__).resolve().parents[1] / "source/models"
bake = (models / "staticmeshbake.cpp").read_text(encoding="utf-8-sig")
header = (models / "staticmeshbake.h").read_text(encoding="utf-8-sig")


def section(source, start, end):
    first = source.index(start)
    return source[first:source.index(end, first)]


test = r"""
#include <algorithm>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <future>
#include <latch>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>
using namespace std;
namespace DirectStorageLoader {
    const auto caller = this_thread::get_id();
    atomic<int> failures{4};
    struct ReadGate {
        char first;
        atomic<int> reads{0};
        latch blocked{4}, resume{1}; // hold all four workers after reading a selected range
    };
    ReadGate* gate = nullptr; // installed before launch, removed after joining all workers
    bool ReadWholeFile(const filesystem::path& path, vector<uint8_t>& bytes, uint64_t) {
        if (this_thread::get_id() != caller && failures.fetch_sub(1) > 0) {
            bytes = {255}; // partial bytes must never be published
            throw bad_alloc();
        }
        char c;
        if (!ifstream(path).get(c)) return false;
        bytes = {static_cast<uint8_t>(c)};
        if (gate) {
            ++gate->reads;
            if (c >= gate->first && c < gate->first + 4) {
                gate->blocked.count_down();
                gate->resume.wait();
            }
        }
        return true;
    }
}
namespace StaticMeshBake {
    using CpuImporter = int;
    using Model = uint8_t;
    auto BakePath(const filesystem::path& source, bool) { return source; }
    auto ModelPathFromUtf8(const char* p) { return filesystem::path(p); }
    auto ModelPathToUtf8(const filesystem::path& p) { return p.string(); }
    bool Deserialize(const vector<uint8_t>& bytes, const filesystem::path&, bool, Model& m) {
        m = bytes.at(0);
        return true;
    }
""" + section(header, "    struct Statistics", "    Statistics GetStatistics();") + \
    section(bake, "        constexpr uint64_t kMaxFileBytes", "        constexpr uint64_t kStreamAlignment") + \
    section(bake, "        struct PrefetchEntry", "        bool WriteBakeFile(") + \
    section(bake, "    bool Load(const char*", "    void StoreAsync(") + \
    section(bake, "    void Prefetch(const std::vector", "    void SetCpuImporter(") + \
    section(bake, "    void Shutdown()", "} // namespace StaticMeshBake") + r"""
}
using namespace StaticMeshBake;
void CheckOwnership(const vector<pair<string, bool>>& files) {
    using namespace DirectStorageLoader;
    // A-H have been read, I-L are still in flight. Loading A-H must release their bytes.
    ReadGate tail{'I'};
    gate = &tail;
    Prefetch(files);
    tail.blocked.wait();
    int retained = 0;
    Model model{};
    for (int i = 0; i < 8; ++i) {
        const auto& name = files[i].first;
        weak_ptr<vector<uint8_t>> bytes = Data().Prefetched.at(name)->Future.get();
        assert(!bytes.expired() && Load(name.c_str(), true, model) && model == 'A' + i);
        retained += !bytes.expired();
    }
    tail.resume.count_down();
    for (auto& worker : Data().PrefetchWorkers) worker.wait();
    weak_ptr<vector<uint8_t>> unused = Data().Prefetched.at(files.back().first)->Future.get();
    assert(!unused.expired());
    DropPrefetched();
    const bool released = unused.expired(); // no need to prune the completed worker futures first

    // A-D have started. G is still queued but already claimed by Load. Abandon the
    // rest and request A again in a new batch, with different bytes at the same path.
    ReadGate head{'A'};
    gate = &head;
    const auto hits = Data().Stats.PrefetchHits;
    Prefetch(files);
    head.blocked.wait();
    const auto& claimed = files[6].first;
    auto pending = async(launch::async, [&] {
        Model m{};
        return Load(claimed.c_str(), true, m) && m == 'G';
    });
    for (;;) {
        {
            lock_guard lock(Data().Mutex);
            if (!Data().Prefetched.contains(claimed)) break;
        }
        this_thread::yield();
    }
    DropPrefetched();
    ofstream(files.front().first).put('X');
    Prefetch({files.front()});
    head.resume.count_down();
    assert(pending.get());
    for (auto& worker : Data().PrefetchWorkers) worker.wait();
    gate = nullptr;
    assert(Load(files.front().first.c_str(), true, model) && model == 'X');
    assert(Data().Prefetched.empty() && Data().Stats.PrefetchHits == hits + 2);
    printf("Retained completed buffers: %d/8; reads across switch: %d (4 started, 1 claimed, 1 new)\n",
           retained, head.reads.load());
    fflush(stdout);
    assert(retained == 0 && released && head.reads == 6);
}
int main() {
    vector<pair<string, bool>> files;
    for (int i = 0; i < 12; ++i) {
        auto name = to_string(i) + ".smbake";
        ofstream(name).put(char('A' + i));
        files.emplace_back(name, true);
    }
    Prefetch(files); // The first four reads fail; all later jobs still need a worker.
    for (auto& worker : Data().PrefetchWorkers) worker.wait();
    assert(Data().Prefetched.size() == files.size());
    for (const auto& [key, entry] : Data().Prefetched)
        assert(entry->Future.wait_for(chrono::seconds(0)) == future_status::ready);
    Model model{};
    for (int i = 0; i < 12; ++i) {
        assert(Load(files[i].first.c_str(), true, model));
        assert(model == 'A' + i);
    }
    assert(Data().Stats.PrefetchHits == 8 && Data().Stats.Hits == 12 && Data().Prefetched.empty());

    const auto first = files.front().first;
    ofstream(first).put('X');
    Prefetch({files.front()});
    assert(Load(first.c_str(), true, model) && model == 'X' && Data().Stats.PrefetchHits == 9);
    Data().Cancel = true;
    Prefetch({files.front()});
    assert(Load(first.c_str(), true, model) && model == 'X' && Data().Stats.PrefetchHits == 9);
    Data().Cancel = false;
    ofstream(first, ios::trunc).close();
    Prefetch({files.front()});
    assert(!Load(first.c_str(), true, model) && Data().Stats.Misses == 1);
    ofstream(first).put('A');
    CheckOwnership(files);
    Prefetch(files);
    Shutdown();
    assert(Data().Prefetched.empty() && Data().PrefetchWorkers.empty());
}
"""


if __name__ == "__main__":
    compiler = os.environ.get("CXX") or ("cl" if shutil.which("cl") else "c++")
    with TemporaryDirectory() as tmp:
        work = Path(tmp)
        (work / "test.cpp").write_text(test, encoding="utf-8")
        if Path(compiler).stem.lower() == "cl":
            flags = ["/nologo", "/std:c++20", "/EHsc", "/utf-8", "/O2"]
        else:
            flags = ["-std=c++20", "-O2", "-pthread", "-o", "test.exe"]
        subprocess.run([compiler, *flags, "test.cpp"], cwd=work, check=True)
        subprocess.run([str(work / "test.exe")], cwd=work, check=True, timeout=10)
        print("Static mesh prefetch: worker exceptions, retry, cancel, miss and shutdown passed.")
