"""Exercise the actual upload-pool methods with tracked retained-capacity reads (no D3D12 driver)."""
from pathlib import Path
import os
import shutil
import subprocess
from tempfile import TemporaryDirectory

ROOT = Path(__file__).resolve().parents[1]


def make_fixture():
    source = (ROOT / "source/assets/texturemanager.cpp").read_text(encoding="utf-8-sig")
    globals_ = source[source.index("struct UploadPoolEntry"):source.index("struct StreamingUploadEntry")]
    # Instrument reads of existing entries, not the resource description or the budget counter.
    assert globals_.count("UINT64 Size;") == 1
    globals_ = globals_.replace("UINT64 Size;", "CountedCapacity Size;")
    methods = source[source.index("ComPtr<ID3D12Resource> TextureManager::AcquireUploadBuffer("):
                     source.index("bool TextureManager::ExecuteCommandListAndSync(")]
    shutdown = source[source.index("void TextureManager::Uninit()"):source.index("bool TextureManager::CreateShaderResourceView(")]
    # Use production's clearing operation for teardown/restart tests.
    reset = shutdown[shutdown.index("    g_RetiredTextureHeaps.clear();") + len("    g_RetiredTextureHeaps.clear();"):
                     shutdown.index("    g_ReservedResourcesSupported =")]
    return r"""
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <new>
#include <random>
#include <vector>
using namespace std;
using UINT64 = uint64_t;
static size_t probes;
static bool failAlloc;
void* operator new(size_t n) {
    if (failAlloc) { failAlloc = false; throw bad_alloc(); }
    if (auto p = malloc(n ? n : 1)) return p;
    throw bad_alloc();
}
void operator delete(void* p) noexcept { free(p); }
void operator delete(void* p, size_t) noexcept { free(p); }
struct CountedCapacity {
    UINT64 n;
    CountedCapacity(UINT64 value) : n(value) {}
    operator UINT64() const noexcept { ++probes; return n; }
};
using HRESULT = int;
#define FAILED(x) ((x) < 0)
#define IID_PPV_ARGS(x) x
enum {D3D12_HEAP_TYPE_UPLOAD, D3D12_HEAP_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ};
struct CD3DX12_HEAP_PROPERTIES { int kind; };
struct CD3DX12_RESOURCE_DESC {
    UINT64 Width;
    static auto Buffer(UINT64 width) {return CD3DX12_RESOURCE_DESC{width};}
};
struct ID3D12Resource { unsigned id; UINT64 width; auto GetDesc() const {return CD3DX12_RESOURCE_DESC{width};} };
template <class T> using ComPtr = shared_ptr<T>;
struct ID3D12Device {
    unsigned lastId = 0;
    int CreateCommittedResource(void*,int,CD3DX12_RESOURCE_DESC* d,int,void*,ComPtr<ID3D12Resource>* r) {
        *r = make_shared<ID3D12Resource>(ID3D12Resource{++lastId, d->Width}); return 0;
    }
} device;
namespace Debug {void Log(const char*) {}}
mutex g_UploadMutex;
struct TextureManager {
    static ComPtr<ID3D12Resource> AcquireUploadBuffer(ID3D12Device*, UINT64);
    static void ReleaseUploadBuffer(ComPtr<ID3D12Resource>, UINT64, bool);
};
""" + globals_ + methods + "\nstatic void shutdown() {\n" + reset + r"""
}
constexpr UINT64 limit = 32ull << 20;
using Entry = pair<unsigned, UINT64>;
static vector<Entry> ready, deferred;
static UINT64 refReads;
static void verify() {
    assert(g_UploadPool.size() == ready.size() && g_DeferredUploadReturns.size() == deferred.size());
    auto check = [](auto& got, auto& expected) {
        for (size_t i = 0; i < got.size(); ++i)
            assert(got[i].Resource->id == expected[i].first && got[i].Size.n == expected[i].second);
    };
    check(g_UploadPool, ready); check(g_DeferredUploadReturns, deferred);
}
static auto resource(UINT64 width) {
    return make_shared<ID3D12Resource>(ID3D12Resource{++device.lastId, width});
}
static void give(const shared_ptr<ID3D12Resource>& r, UINT64 requested, bool later) {
    TextureManager::ReleaseUploadBuffer(r, requested, later);
    if (!r) return;
    if (later) {deferred.emplace_back(r->id,r->width); return;}
    UINT64 remaining = limit;
    if (r->width > remaining) return;
    for (auto entry : ready) {++refReads; assert(entry.second <= remaining); remaining -= entry.second;}
    if (r->width <= remaining) ready.emplace_back(r->id, r->width);
}
static void rent(UINT64 n) {
    auto it = find_if(ready.begin(), ready.end(), [&](auto x){return x.second >= n;});
    const unsigned id = it == ready.end() ? device.lastId+1 : it->first;
    const UINT64 cap = it == ready.end() ? n : it->second;
    if (it != ready.end()) ready.erase(it);
    auto out = TextureManager::AcquireUploadBuffer(&device, n);
    assert(out && out->id == id && out->width == cap);
}
static void retireBatch() {
    vector<UploadPoolEntry> completed;
    completed.swap(g_DeferredUploadReturns);
    assert(completed.size() == deferred.size());
    deferred.clear();
    for (auto& entry : completed) give(entry.Resource, entry.Size, false);
}
static void clear() {shutdown(); ready.clear(); deferred.clear();}
int main() {
    // A failed pool-vector growth must not reserve budget or discard caller ownership.
    auto exact = resource(limit);
    failAlloc = true;
    bool threw = false;
    try {TextureManager::ReleaseUploadBuffer(exact, 1, false);} catch(const bad_alloc&) {threw = true;}
    assert(threw && !failAlloc && exact.use_count()==1);
    give(exact,1,false); verify(); assert(exact.use_count()==2);
    auto rejected=resource(1);
    give(rejected,limit,false); verify(); assert(rejected.use_count()==1);
    rent(1); verify(); assert(exact.use_count()==1);
    give(resource(UINT64_MAX),1,false); verify();
    give(exact,1,true); assert(exact.use_count()==2); rent(1); verify();
    retireBatch(); verify(); assert(exact.use_count()==2);
    clear(); verify(); assert(exact.use_count()==1);

    mt19937 rng(93271);
    const UINT64 widths[] = {1, 256, 512, 65536, limit/2, limit-1, limit, limit+1, UINT64_MAX};
    for (unsigned i=0; i<12000; ++i) {
        auto width=widths[rng()%9];
        switch (rng()%12) {
        case 0: clear(); break;
        case 1: retireBatch(); break;
        case 2: give(nullptr,0,false); break;
        case 3: case 4: case 5: case 6: rent(width); break;
        case 7: case 8: give(resource(width),1,true); break;
        default: give(resource(width),1,false); break;
        }
        verify();
    }
    clear();
    refReads=probes=0;
    for(unsigned i=0;i<1024;++i) give(resource(32768),64,false);
    printf("1,024 returns, 32 MiB retained: old scanned %llu entries; new read %zu prior capacities\n",
        (unsigned long long)refReads,probes);
    fflush(stdout);
    assert(refReads == 523776 && probes == 0);
    verify();
    puts("12,000 interleaved pool operations: capacity, first fit, deferred ownership, teardown and retry matched");
}
"""


def test_upload_pool_budget():
    compiler = os.environ.get("CXX") or ("cl" if shutil.which("cl") else "c++")
    with TemporaryDirectory() as tmp:
        d = Path(tmp)
        (d / "test.cpp").write_text(make_fixture(), encoding="utf-8")
        flags = ["/nologo", "/std:c++20", "/EHsc", "/O2"] if Path(compiler).stem.lower()=="cl" else [
            "-std=c++20", "-O2", "-pthread", "-o", "test.exe"]
        subprocess.run([compiler, *flags, "test.cpp"], cwd=tmp, check=True, timeout=60)
        subprocess.run([d / "test.exe"], cwd=tmp, check=True, timeout=60)


if __name__ == "__main__":
    test_upload_pool_budget()
