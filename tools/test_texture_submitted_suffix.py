"""Compare the actual frame-submission hook with its full-scan reference.

The CPU recorder counts fence probes and checks every retained heap/upload ID and
fence, including repeated notifications, deferred submissions, and partial retirement.
"""
import os
from pathlib import Path
import shutil
import subprocess
from tempfile import TemporaryDirectory


def test_texture_submitted_suffix():
    manager = (Path(__file__).resolve().parents[1] / "source/assets/texturemanager.cpp").read_text(encoding="utf-8-sig")
    start = manager.index("void TextureManager::OnFrameSubmitted(")
    hook = manager[start:manager.index("namespace\n{", start)]
    fixture = r"""
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <random>
#include <vector>
using namespace std;
static uint64_t probes;
struct CountedFence {
    uint64_t value;
    operator uint64_t() const { ++probes; return value; }
    CountedFence& operator=(uint64_t n) { value = n; return *this; }
};
template<class FenceType>
struct Entry { uint64_t id; FenceType Fence; };
using Actual = vector<Entry<CountedFence>>;
using Ref = vector<Entry<uint64_t>>;
Actual g_StreamingUploads, g_RetiredTextureHeaps;
Ref refUploads, refHeaps;
struct TextureManager { static void OnFrameSubmitted(uint64_t); };
""" + hook + r"""
static uint64_t issued, referenceProbes;
void append(Actual& actual, Ref& ref, unsigned n) {
    while (n--) {
        ++issued;
        actual.push_back({issued, {0}});
        ref.push_back({issued, 0});
    }
}
void verify(const Actual& actual, const Ref& ref) {
    assert(actual.size() == ref.size());
    for (size_t i = 0; i < ref.size(); ++i)
        assert(actual[i].id == ref[i].id && actual[i].Fence.value == ref[i].Fence);
}
void submit(uint64_t f) {
    for (Ref* ref : {&refUploads, &refHeaps}) {
        for (auto& e : *ref) {
            ++referenceProbes;
            if (e.Fence == 0) e.Fence = f;
        }
    }
    TextureManager::OnFrameSubmitted(f);
    verify(g_StreamingUploads, refUploads);
    verify(g_RetiredTextureHeaps, refHeaps);
}
void retire(Actual& actual, Ref& ref, uint64_t completed, unsigned maxCount) {
    // A pool insertion failure can stop upload retirement before all eligible
    // entries have been examined. As with the production routine, preserve order.
    auto n = maxCount;
    erase_if(ref, [&](auto& x) {
        if (!x.Fence || x.Fence > completed || !n) return false;
        --n;
        return true;
    });
    n = maxCount;
    erase_if(actual, [&](auto& x) {
        if (!x.Fence.value || x.Fence.value > completed || !n) return false;
        --n;
        return true;
    });
    verify(actual, ref);
}
int main() {
    submit(0);
    append(g_StreamingUploads, refUploads, 512);
    append(g_RetiredTextureHeaps, refHeaps, 256);
    submit(0); // failure/no submission leaves the entire suffix pending
    submit(20);
    probes = referenceProbes = 0;
    submit(21); // older busy GPU, nothing newly recorded
    assert(probes == 2 && referenceProbes == 768);
    printf("already submitted (512 uploads, 256 heaps): %llu -> %llu fence reads\n",
           (unsigned long long)referenceProbes, (unsigned long long)probes);
    append(g_StreamingUploads, refUploads, 4);
    append(g_RetiredTextureHeaps, refHeaps, 2);
    probes = referenceProbes = 0;
    submit(22);
    assert(probes == 8 && referenceProbes == 774);
    printf("six newly recorded entries: %llu -> %llu fence reads\n",
           (unsigned long long)referenceProbes, (unsigned long long)probes);

    mt19937 rng(183803);
    uint64_t fence = 22;
    for (unsigned i = 0; i < 10000; ++i) {
        append(g_StreamingUploads, refUploads, rng() % 15);
        append(g_RetiredTextureHeaps, refHeaps, rng() % 7);
        const auto completed = fence - rng() % 10;
        retire(g_StreamingUploads, refUploads, completed, rng() % 50);
        retire(g_RetiredTextureHeaps, refHeaps, completed, rng() % 25);
        if (rng() % 2) submit(0);
        if (rng() % 3) submit(++fence);
        if (rng() % 5 == 0) submit(fence);
    }
    submit(UINT64_MAX);
    retire(g_StreamingUploads, refUploads, UINT64_MAX, UINT32_MAX);
    retire(g_RetiredTextureHeaps, refHeaps, UINT64_MAX, UINT32_MAX);
    assert(refUploads.empty() && refHeaps.empty());
    puts("10,000 randomized frame lifecycles: exact IDs, fences and survivor order");
}
"""
    compiler = os.environ.get("CXX") or ("cl" if shutil.which("cl") else "c++")
    flags = ["/nologo", "/std:c++20", "/EHsc", "/O2"] if Path(compiler).stem.lower() == "cl" else [
        "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-o", "check.exe"]
    with TemporaryDirectory() as tmp:
        work = Path(tmp)
        (work / "check.cpp").write_text(fixture, encoding="utf-8")
        subprocess.run([compiler, *flags, "check.cpp"], cwd=tmp, check=True, timeout=60)
        subprocess.run([work / "check.exe"], cwd=tmp, check=True, timeout=30)


if __name__ == "__main__":
    test_texture_submitted_suffix()
