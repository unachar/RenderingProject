"""Run the real thumbnail BeginFrame and CPU cache, with deterministic GPU/fence and disk stand-ins."""
import os
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory

root = Path(__file__).resolve().parents[1] / "source"
manager = (root / "editor/assetthumbnailmanager.cpp").read_text(encoding="utf-8-sig")
header = (root / "editor/assetthumbnailmanager.h").read_text(encoding="utf-8-sig")


def part(start, end, text=manager):
    first = text.index(start)
    return text[first:text.index(end, first)]


source = r'''
#include "thumbnailcache.h"
#include <algorithm>
#include <cassert>
#include <future>
#include <stdexcept>
#include <unordered_set>
#include <vector>
using namespace std;
using UINT = unsigned;
constexpr uint64_t page = 65536;
struct Buffer {
    uint64_t SizeInBytes = 0;
    explicit operator bool() const { return SizeInBytes != 0; }
    Buffer* operator->() { return this; }
    Buffer GetDesc() const { return *this; }
    void Reset() { SizeInBytes = 0; }
    Buffer GetResourceAllocationInfo(int, int, const Buffer* b) { return *b; }
} device;
struct ThumbnailGpuImage {
    uint64_t Id, Bytes = page, SubmissionFence = 0;
    UINT Width = 128, Height = 128;
    Buffer Upload, Readback;
    vector<shared_ptr<ThumbnailGpuImage>> Dependencies;
};
struct ThumbnailPrepared {
    AssetHandle Handle;
    uint64_t Key, BaseKey;
    AssetType Type;
    vector<pair<filesystem::path, uint64_t>> SourceDependencies;
    filesystem::path SourcePath;
};
namespace EditorDescriptors { void Collect() {} }
namespace Debug { int errors; void Log(const char*, const char*) { ++errors; } }
namespace GraphicsDevice {
    uint64_t completed;
    auto GetDevice() { return &device; }
    auto GetCompletedFence() { return completed; }
    uint64_t GetPendingSubmissionFence() { return 10; }
}
namespace MaterialManager {
    struct FakeRegistry {
        AssetType TypeOf(AssetHandle) const { return AssetType::Texture; }
    } registry;
    auto& Registry() { return registry; }
}
namespace ThumbnailRenderer {
    int scans;
    vector<AssetHandle> attempts;
    AssetHandle fail, diskFailure;
    shared_ptr<ThumbnailGpuImage> inFlight;
    void Collect() { if (GraphicsDevice::completed >= 10) inFlight.reset(); }
    uint64_t InFlightBytes() { ++scans; return inFlight ? inFlight->Bytes : 0; }
    bool BeginReadback(const shared_ptr<ThumbnailGpuImage>& image) {
        attempts.push_back(image->Id);
        if (fail == image->Id) return false;
        image->Readback.SizeInBytes = page;
        image->Bytes += page;
        image->SubmissionFence = GraphicsDevice::GetPendingSubmissionFence();
        return true;
    }
    future<void> SaveCache(const ThumbnailPrepared& metadata, const shared_ptr<ThumbnailGpuImage>& image) {
        assert(metadata.Handle == image->Id && metadata.Key == image->Id + 100);
        promise<void> saved;
        if (metadata.Handle == diskFailure) saved.set_exception(make_exception_ptr(runtime_error("disk full")));
        else saved.set_value();
        return saved.get_future();
    }
}
''' + part("struct ThumbnailSettings", "class AssetThumbnailManager", header) + r'''
struct AssetThumbnailManager {
    static void MarkDirty(AssetHandle);
    static void Remove(AssetHandle);
    static uint64_t MemoryBytes();
    static void BeginFrame(uint64_t);
    static void Refresh();
};
''' + part("    struct Entry", "    uint64_t SourceVersion") + \
    part("    void Retire(", "    UINT RequiredDescriptors") + \
    part("    uint64_t ReleaseUploads(", "    uint64_t RequiredMemory") + \
    part("    void ApplyDirty(", "\n}") + \
    part("void AssetThumbnailManager::MarkDirty(", "void AssetThumbnailManager::ProcessGenerationBudget(") + \
    part("void AssetThumbnailManager::Refresh()", "void AssetThumbnailManager::Shutdown()") + r'''
using namespace ThumbnailRenderer;
using Manager = AssetThumbnailManager;
void fill(UINT count) {
    entries.clear(); writes.clear(); retired.clear(); cache = {}; pendingDirty.clear(); dependents.clear();
    inFlight.reset(); settings = {}; previousSize = 128; fail = diskFailure = GraphicsDevice::completed = 0;
    Debug::errors = 0;
    frame = 1;
    cache.BeginFrame(frame);
    for (UINT i = 1; i <= count; ++i) {
        auto& entry = entries[i];
        entry.CacheNeeded = true;
        entry.Image = make_shared<ThumbnailGpuImage>();
        entry.Image->Id = i;
        entry.LastUsedFrame = 1;
        entry.CacheKey = i + 100;
        cache.Request(i);
        auto ticket = cache.TakeNext();
        assert(ticket && ticket->Handle == i);
        const bool ready = cache.Complete(*ticket, true);
        assert(ready);
    }
}
void step(uint64_t index, int maxScans) {
    scans = 0;
    attempts.clear();
    Manager::BeginFrame(index);
    assert(scans <= maxScans);
}
int main() {
    fill(0);
    step(1, 1);
    // 63.5 MiB resident, 64 MiB cap. All pending 256px transfers are too large.
    fill(254);
    settings.MemoryBudget = 1024 * page;
    for (auto& [id, e] : entries) {
        e.Image->Width = e.Image->Height = 256;
        e.Image->Bytes = 4 * page;
        e.CacheNeeded = id <= 32;
    }
    step(2, 1);
    assert(attempts.empty() && writes.empty() && Manager::MemoryBytes() == 1016 * page);
    for (auto& [id, e] : entries) assert(e.CacheNeeded == (id <= 32));
    // A failed allocation, then two successful transfers in the existing traversal order.
    fill(3);
    vector<AssetHandle> order;
    for (const auto& [id, e] : entries) order.push_back(id);
    fail = order.front();
    diskFailure = order.back();
    step(2, 3);
    assert(attempts == order && writes.size() == 2 && entries.at(fail).CacheNeeded);
    assert(writes[0].Metadata.Handle == order[1] && writes[1].Metadata.Handle == order[2]);
    step(3, 1);
    assert(attempts.empty() && Manager::MemoryBytes() == 5 * page);
    // A removed asset can still be held by a write and a retirement fence.
    Manager::Remove(order[1]);
    assert(retired.size() == 1 && !cache.Find(order[1]) && Manager::MemoryBytes() == 5 * page);
    GraphicsDevice::completed = 10;
    step(4, 1);
    assert(retired.empty() && writes.size() == 2);
    step(5, 1);
    assert(attempts == vector{fail} && writes.empty() && Manager::MemoryBytes() == 2 * page);
    assert(Debug::errors == 1);
    // A readback adds one page here, counted again if the image is also in flight.
    // The second estimate (5 pages) must pass exactly at the budget, not one byte below.
    for (int shortBy = 0; shortBy <= 1; ++shortBy) {
        fill(2);
        inFlight = entries.begin()->second.Image;
        settings.MemoryBudget = 10 * page - shortBy;
        step(2, 3 - shortBy);
        assert(writes.size() == size_t(2 - shortBy) && writes.front().Image == inFlight);
        assert(Manager::MemoryBytes() == 6 * page - shortBy * page);
    }
    // Release uploads before budgeting. Skip a large candidate but still fit the small one.
    fill(2);
    auto first = entries.begin()->second.Image;
    first->Width = first->Height = 256;
    first->Upload = {page};
    first->Bytes += page;
    settings.MemoryBudget = 7 * page;
    step(2, 2);
    assert(!first->Upload && writes.size() == 1 && writes.front().Image != first);
    // Over budget: retire every eligible image in LRU order, retain last frame's
    // requests and preserve selection priority through a resize and source change.
    fill(6);
    for (auto& [id, e] : entries) e.LastUsedFrame = id <= 4 ? id : 29;
    Manager::MarkDirty(5);
    settings.MemoryBudget = 2 * page;
    settings.Size = 300;
    step(30, 1);
    assert(settings.Size == 256 && entries.size() == 2 && retired.size() == 4);
    for (size_t i = 0; i < 4; ++i) assert(retired[i].Image->Id == i + 1 && !cache.Find(i + 1));
    assert(entries.at(5).ChangedSource && Manager::MemoryBytes() == 6 * page);
    cache.Request(5);
    cache.Request(6, ThumbnailPriority::Selected);
    cache.Request(6);
    const auto selected = cache.TakeNext(), visible = cache.TakeNext();
    assert(selected && selected->Handle == 6 && visible && visible->Handle == 5);
    GraphicsDevice::completed = 10;
    step(31, 1);
    assert(retired.empty() && Manager::MemoryBytes() == 2 * page);
}
'''


def test_thumbnail_frame_budget():
    with TemporaryDirectory() as temp:
        work = Path(temp)
        (work / "test.cpp").write_text(source, encoding="utf-8")
        assets = root / "assets"
        if os.name == "nt":
            cmd = ["cl", "/nologo", "/std:c++20", "/utf-8", "/EHsc", "/O2", f"/I{assets}", "/Fetest.exe"]
        else:
            cmd = [os.getenv("CXX", "c++"), "-std=c++20", "-O2", "-pthread", f"-I{assets}", "-o", "test.exe"]
        subprocess.run([*cmd, "test.cpp", str(assets / "thumbnailcache.cpp")], cwd=work, check=True)
        subprocess.run([work / "test.exe"], cwd=work, check=True, timeout=20)


if __name__ == "__main__":
    test_thumbnail_frame_budget()
