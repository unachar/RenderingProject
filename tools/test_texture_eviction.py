"""Run the production eviction pass with a recording queue and an independent LRU oracle."""
import os
from pathlib import Path
import shutil
import subprocess
from tempfile import TemporaryDirectory


source = (Path(__file__).resolve().parents[1] / "source/assets/texturemanager.cpp").read_text(encoding="utf-8-sig")
update = source[source.index("void TextureManager::UpdateStreaming("):]


def section(start, end):
    first = update.index(start)
    return update[first:update.index(end, first)]


idle = section("    bool idle = false;", "\n    };") + "\n    };\n"
enabled = section("    const auto streamingEnabled =", "\n    };") + "\n    };\n"
eviction = section("    if (!streamingEnabled())", "    if (options.Enabled && (stats.TextureBytes >=")

fixture = r"""
#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <numeric>
#include <random>
#include <utility>
#include <vector>
using namespace std;
using UINT = unsigned;
constexpr uint64_t tile = 65536;
struct D3D12_TILED_RESOURCE_COORDINATE { UINT Subresource; };
struct D3D12_TILE_REGION_SIZE { UINT NumTiles; };
enum D3D12_TILE_RANGE_FLAGS { D3D12_TILE_RANGE_FLAG_NULL };
constexpr int D3D12_TILE_MAPPING_FLAG_NONE = 0;
struct FakeResource {
    UINT id;
    FakeResource* Get() { return this; }
    FakeResource* operator->() { return this; }
    int GetDesc() const { return 0; }
};
struct Heap {
    UINT id, mip;
    uint64_t SizeInBytes;
    Heap GetDesc() const { return *this; }
};
struct Mip { UINT TileCount; };
struct TextureStreamingState {
    UINT MostDetailedResidentMip, TailFirstMip;
    uint64_t LastTouchedFrame, LastChangedFrame = 7, ResidentBytes = tile;
    vector<Mip> Mips;
    vector<unique_ptr<Heap>> TileHeaps;
};
struct TextureData { FakeResource Resource; int SrvIndex; shared_ptr<TextureStreamingState> Streaming; };
struct Retired { unique_ptr<Heap> heap; uint64_t fence; };
struct Action { UINT id, mip, tiles; bool operator==(const Action&) const = default; };
vector<Retired> g_RetiredTextureHeaps;
vector<pair<int, TextureData>> m_Textures; // Fix the input traversal order, not descriptor order.
vector<Action> unmapped, descriptors;
uint64_t g_StreamingFrame;
bool g_ReservedResourcesSupported, g_ReservedResourceStreamingSafe, reserved, streaming, canWait, alreadyIdle;
struct { bool Enabled; UINT IdleTextureFrames = 300; } options;
struct { uint64_t TextureBytes, TextureBudget, EvictedBytes; } stats;
unsigned waits;
size_t sorted, excess, totalActions, cases;
namespace RendererSettings {
    bool GetReservedResourcesEnabled() { return reserved; }
    bool GetTextureStreamingEnabled() { return streaming; }
}
namespace GraphicsDevice {
    bool WaitForGpuIdle() { ++waits; return canWait; }
    struct Queue {
        void UpdateTileMappings(FakeResource* r, UINT, D3D12_TILED_RESOURCE_COORDINATE* at,
                                D3D12_TILE_REGION_SIZE* region, nullptr_t, UINT,
                                D3D12_TILE_RANGE_FLAGS* flag, UINT* offset, UINT* count, int) {
            assert(*flag == D3D12_TILE_RANGE_FLAG_NULL && !*offset && region->NumTiles == *count);
            unmapped.push_back({r->id, at->Subresource, *count});
        }
    } queue;
    Queue* GetCommandQueue() { return &queue; }
}
void CreateShaderResourceView(FakeResource* r, int, int srv, UINT mip) {
    assert(srv == 10000 - int(r->id));
    descriptors.push_back({r->id, mip, 0});
}
void run() {
    auto stable_sort = [](auto begin, auto end, auto less) {
        sorted += size_t(end - begin);
        std::stable_sort(begin, end, less);
    };
""" + idle + r"""
    if (alreadyIdle) {
        // A BC-cache publication earlier in UpdateStreaming already drained the queue.
        const bool ready = ensureIdle();
        assert(ready);
        waits = 0;
    }
    auto firstPromotion = m_Textures.end();
""" + enabled + eviction + r"""
    if (!unmapped.empty()) assert(firstPromotion == m_Textures.begin());
}
struct Input { UINT first, tail, age; bool streamed = true; };
UINT tiles(UINT i, UINT mip) { return 1 + (i + 3 * mip) % 5; }
uint64_t bytes(UINT i, const Input& in) {
    uint64_t sum = tile; // One permanent tail tile (or one non-streaming texture).
    if (in.streamed)
        for (UINT mip = in.first; mip < in.tail; ++mip) sum += tiles(i, mip) * tile;
    return sum;
}
void check(vector<Input> input, int64_t headroom, unsigned skip = 0, bool waitOK = true, bool drained = false) {
    m_Textures.clear();
    g_RetiredTextureHeaps.clear();
    g_RetiredTextureHeaps.push_back({make_unique<Heap>(Heap{0,0,tile}), 99});
    const auto* priorHeap = g_RetiredTextureHeaps.front().heap.get();
    unmapped.clear();
    descriptors.clear();
    sorted = waits = 0;
    canWait = waitOK;
    alreadyIdle = drained;
    g_StreamingFrame = (1ull << 32) + 1024 + (skip == 1);
    options.Enabled = skip != 2;
    g_ReservedResourcesSupported = skip != 3;
    g_ReservedResourceStreamingSafe = skip != 4;
    reserved = skip != 5;
    streaming = skip != 6;
    uint64_t initial = 0;
    size_t streamed = 0, eligible = 0;
    for (UINT i = 0; i < input.size(); ++i) {
        const auto& item = input[i];
        initial += bytes(i, item);
        auto& texture = m_Textures.emplace_back(i, TextureData{{i}, 10000 - int(i), {}}).second;
        if (!item.streamed) continue;
        ++streamed;
        if (!skip && item.first < item.tail && (headroom < 0 || item.age > options.IdleTextureFrames)) ++eligible;
        texture.Streaming = make_shared<TextureStreamingState>();
        auto& state = *texture.Streaming;
        state.MostDetailedResidentMip = item.first;
        state.TailFirstMip = item.tail;
        state.LastTouchedFrame = g_StreamingFrame - item.age;
        state.ResidentBytes = bytes(i, item);
        state.Mips.resize(item.tail);
        state.TileHeaps.resize(item.tail);
        for (UINT mip = item.first; mip < item.tail; ++mip) {
            state.Mips[mip].TileCount = tiles(i, mip);
            state.TileHeaps[mip] = make_unique<Heap>(Heap{i, mip, tiles(i, mip) * tile});
        }
    }
    const auto budget = uint64_t(max<int64_t>(0, int64_t(initial) + headroom));
    stats = {initial, budget, 123};
    run();

    // Sort the entire input by age and original ordinal. Never prefilter this oracle.
    vector<UINT> order(input.size());
    iota(order.begin(), order.end(), 0u);
    sort(order.begin(), order.end(), [&](UINT a, UINT b) {
        return input[a].age == input[b].age ? a < b : input[a].age > input[b].age;
    });
    vector<Action> expected;
    uint64_t remaining = initial;
    for (UINT i : order) {
        auto& item = input[i];
        if (!item.streamed) continue;
        const auto first = item.first;
        while (!skip && waitOK && item.first < item.tail && (item.age > options.IdleTextureFrames || remaining > budget)) {
            expected.push_back({i, item.first, tiles(i, item.first)});
            remaining -= tiles(i, item.first++) * tile;
        }
        const auto& state = *m_Textures[i].second.Streaming;
        assert(state.MostDetailedResidentMip == item.first && state.ResidentBytes == bytes(i, item));
        assert(state.LastChangedFrame == (first == item.first ? 7 : g_StreamingFrame));
        assert(state.LastTouchedFrame == g_StreamingFrame - item.age);
        for (UINT mip = 0; mip < item.tail; ++mip) assert(bool(state.TileHeaps[mip]) == (mip >= item.first));
    }
    assert(waits == (!drained && eligible != 0) && stats.TextureBytes == remaining && stats.TextureBudget == budget);
    assert(stats.EvictedBytes == 123 + initial - remaining && unmapped == expected);
    assert(descriptors.size() == expected.size() && g_RetiredTextureHeaps.size() == expected.size() + 1);
    assert(g_RetiredTextureHeaps.front().heap.get() == priorHeap && g_RetiredTextureHeaps.front().fence == 99);
    for (size_t i = 0; i < expected.size(); ++i) {
        const auto [id, mip, count] = expected[i];
        const auto& retired = g_RetiredTextureHeaps[i + 1];
        assert(retired.fence == 0 && retired.heap->id == id && retired.heap->mip == mip);
        assert(retired.heap->SizeInBytes == count * tile);
        assert((descriptors[i] == Action{id, mip + 1, 0}));
    }
    ++cases;
    totalActions += expected.size();
    if (eligible > 1) assert(sorted > 0); // Ensure the sort probe actually observed production work.
    if (sorted > eligible) excess += sorted - eligible;
    if (input.size() >= 3000)
        printf("%zu streamed, %zu eligible, %zu sorted, %zu unmapped\n", streamed, eligible, sorted, expected.size());
}
int main() {
    vector<Input> mixed{{0,3,300}, {1,3,300}, {0,3,299}, {2,2,500}, {0,3,999,false}, {0,1,301}};
    for (int headroom : {-10000000, -400000, -1, 0, 1}) {
        for (unsigned skip = 0; skip <= 6; ++skip) {
            check(mixed, headroom, skip);
            check(mixed, headroom, skip, false);
            check(mixed, headroom, skip, true, true);
        }
    }
    options.IdleTextureFrames = 0;
    check({{0,2,0}, {0,2,1}}, 0);
    options.IdleTextureFrames = UINT32_MAX;
    check({{0,2,UINT32_MAX}, {0,3,100}}, 0);
    options.IdleTextureFrames = 300;
    mt19937 rng(7331);
    for (unsigned n = 0; n < 2000; ++n) {
        vector<Input> items(rng() % 33);
        for (auto& item : items) {
            item.tail = rng() % 6;
            item.first = rng() % (item.tail + 1);
            item.age = 295 + rng() % 11;
            item.streamed = rng() % 5 != 0;
        }
        check(items, int(rng() % 5000001) - 4000000);
    }
    vector<Input> hot(3000, {0,3,300});
    check(hot, 0);
    for (UINT i = 0; i < hot.size(); i += 100) ++hot[i].age;
    check(hot, 1);
    check(vector<Input>(3000, {3,3,500}), -1);
    printf("%zu cases, %zu evictions matched; %zu ineligible sort inputs\n", cases, totalActions, excess);
    return excess != 0;
}
"""


def test_texture_eviction():
    compiler = os.environ.get("CXX") or ("cl" if shutil.which("cl") else "c++")
    msvc = Path(compiler).stem.lower() == "cl"
    flags = ["/nologo", "/std:c++20", "/EHsc", "/utf-8", "/O2"] if msvc else ["-std=c++20", "-O2", "-o", "test.exe"]
    with TemporaryDirectory() as tmp:
        path = Path(tmp)
        (path / "test.cpp").write_text(fixture, encoding="utf-8")
        subprocess.run([compiler, *flags, "test.cpp"], cwd=path, check=True, timeout=60)
        subprocess.run([path / "test.exe"], cwd=path, check=True, timeout=10)


if __name__ == "__main__":
    test_texture_eviction()
