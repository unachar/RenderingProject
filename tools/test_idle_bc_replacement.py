"""Exercise residency accounting, late BC publication and the production promotion scan together."""
import os
from pathlib import Path
import shutil
import subprocess
from tempfile import TemporaryDirectory


source = (Path(__file__).resolve().parents[1] / "source/assets/texturemanager.cpp").read_text(encoding="utf-8-sig")


def section(start, end, after=""):
    first = source.index(start, source.index(after))
    return source[first:source.index(end, first)]


# Run accounting, BC publication and candidate selection, without reload,
# dynamic uploads or eviction. Stop before recording GPU copies.
account = section("    const auto allocationBytes =", "    bool idle = false;",
                  after="void TextureManager::UpdateStreaming(")
publish = section("    // Publish completed BC caches", "    if (options.Enabled && g_StreamingFrame % 16")
promote = section("    if (options.Enabled && (stats.TextureBytes >=",
                  "        const UINT mip = state->MostDetailedResidentMip - 1;")
fixture = r"""
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>
using namespace std;
using UINT = unsigned;
struct Desc { UINT Width = 2048, Height = 2048; };
struct MockResource {
    MockResource* alias = nullptr;
    MockResource* Get() { return alias ? alias : this; }
    MockResource* operator->() { return this; }
    explicit operator bool() const { return true; }
    Desc GetDesc() const { return {}; }
};
struct TextureStreamingState {
    UINT MostDetailedResidentMip, TailFirstMip;
    uint64_t LastTouchedFrame, LastChangedFrame = 0;
    uint64_t ResidentBytes = 3;
};
struct TextureData {
    bool AllowComputeRead = false;
    MockResource Resource;
    shared_ptr<TextureStreamingState> Streaming;
    int SrvIndex = 7;
    optional<uint64_t> CommittedBytes;
    uint64_t CompressionCacheKey = 42;
};
unordered_map<int, TextureData> m_Textures;
mutex g_TextureMutex;
uint64_t g_StreamingFrame;
auto* FindTextureBySrv(int i) { return &*m_Textures.find(i); }
struct TextureManager { static void TouchTexture(int); };
""" + section("void TextureManager::TouchTexture(", "void TextureManager::OnFrameSubmitted(") + r"""
UINT cachedWidth = 2048;
struct TexMetadata { UINT width = cachedWidth, height = 2048; };
struct ScratchImage {};
struct Settings { bool Enabled = true; UINT IdleTextureFrames = 300, UploadMiBPerFrame = 8; } options;
struct Statistics { uint64_t TextureBytes = 1, CompressedReplacements = 0, TextureBudget = 1 << 20; } stats;
struct Upload { uint64_t Size; };
vector<Upload> g_StreamingUploads;
bool g_ReservedResourcesSupported = true, g_ReservedResourceStreamingSafe = true;
namespace RendererSettings {
    bool GetReservedResourcesEnabled() { return true; }
    bool GetTextureStreamingEnabled() { return true; }
}
namespace GpuMemoryBudget {
    bool pressure = false;
    bool UnderPressure() { return pressure; }
    void UpdateTextureBudget() {}
}
MockResource m_ErrorTexture;
struct Device {
    struct Info { uint64_t SizeInBytes; };
    Info GetResourceAllocationInfo(int, int, const Desc*) { return {1}; }
} mockDevice;
namespace TextureCompression {
    Settings GetSettings() { return options; }
    bool TryLoadCached(uint64_t key, TexMetadata&, ScratchImage&) { return key == 42; }
}
bool canWait;
bool ensureIdle() { return canWait; }
Device* device = &mockDevice;
int clampMip;
void ReleaseReplacedStreamingPixels(const auto&) {}
void CreateShaderResourceView(MockResource*, Desc, int srv, UINT level) {
    assert(canWait && srv == 7);
    clampMip = int(level);
}
MockResource LoadTextureToDevice(auto...) { return {}; }
MockResource LoadReservedTextureToDevice(Device*, TexMetadata&, ScratchImage&, shared_ptr<TextureStreamingState>& state) {
    state = make_shared<TextureStreamingState>(2u, 2u, g_StreamingFrame);
    return {};
}
int selected, reject = -1;
size_t skipped;
void publish() {
    selected = -1;
    skipped = 0;
""" + account + publish + r"""
    skipped = size_t(distance(m_Textures.begin(), firstPromotion));
""" + promote + r"""
        // Simulate an empty mip or a failed upload. Later candidates must still run.
        if (texture.SrvIndex == reject) continue;
        selected = texture.SrvIndex;
        break;
    }
}
bool hasRequest() { return selected >= 0; }

void checkScan() {
    m_Textures.clear();
    for (int i = 0; i < 512; ++i) {
        auto& t = m_Textures[i];
        t.SrvIndex = 100 + i;
        t.CompressionCacheKey = 0;
    }
    vector<TextureData*> order;
    for (auto& pair : m_Textures) order.push_back(&pair.second);
    // Count the shared error resource only once even across the skipped boundary.
    order[0]->Resource.alias = order[511]->Resource.alias = &m_ErrorTexture;
    g_StreamingFrame = 4294967639ull; // Just before a BC publication tick.
    publish();
    assert(!hasRequest() && skipped == 512 && stats.TextureBytes == 511);
    for (int i = 1; i < 511; ++i) {
        order[i]->Streaming = make_shared<TextureStreamingState>(1u, 2u, g_StreamingFrame - 31);
    }
    publish();
    assert(!hasRequest() && skipped == 512 && stats.TextureBytes == 1531);
    auto& late = *order[510]->Streaming;
    late.LastTouchedFrame = g_StreamingFrame - 30;
    late.LastChangedFrame = g_StreamingFrame - 119;
    publish();
    assert(!hasRequest() && skipped == 512);
    --late.LastChangedFrame;
    publish();
    assert(selected == order[510]->SrvIndex && skipped == 510 && stats.TextureBytes == 1531);
    order[3]->Streaming->LastTouchedFrame = g_StreamingFrame;
    publish();
    assert(selected == order[3]->SrvIndex && skipped == 3);
    reject = selected;
    publish();
    assert(selected == order[510]->SrvIndex && skipped == 3);
    reject = -1;
    g_StreamingUploads.push_back({8ull << 20});
    publish();
    assert(!hasRequest());
    g_StreamingUploads.clear();
    stats.TextureBudget = stats.TextureBytes;
    publish();
    assert(!hasRequest());
    ++stats.TextureBudget;
    GpuMemoryBudget::pressure = true;
    publish();
    assert(!hasRequest());
    GpuMemoryBudget::pressure = false;
    g_ReservedResourcesSupported = false;
    publish();
    assert(!hasRequest());
    g_ReservedResourcesSupported = true;
    // A new BC resource before the saved candidate takes priority in this same pass.
    ++g_StreamingFrame;
    order[3]->Streaming->LastTouchedFrame = g_StreamingFrame;
    order[1]->Streaming.reset();
    order[1]->CompressionCacheKey = 42;
    order[1]->SrvIndex = 7;
    publish();
    assert(selected == 7 && skipped == 0 && stats.TextureBytes == 1531);
}
int main() {
    auto& texture = m_Textures[7];
    auto old = make_shared<TextureStreamingState>(3u, 3u, 1u, 304u); // Evicted to tail at frame 304.
    texture.Streaming = old;
    g_StreamingFrame = 360;
    canWait = false;
    publish();
    assert(texture.Streaming == old && texture.CompressionCacheKey == 42 && !stats.CompressedReplacements);
    canWait = true;
    g_StreamingFrame = 419;
    publish();
    assert(texture.Streaming == old);
    ++g_StreamingFrame;
    publish();
    assert(clampMip == 2 && texture.Streaming != old && !texture.CompressionCacheKey && stats.CompressedReplacements == 1);
    assert(!hasRequest() && texture.Streaming->LastTouchedFrame == 1);
    ++g_StreamingFrame;
    publish();
    assert(!hasRequest());
    TextureManager::TouchTexture(7);
    publish();
    assert(hasRequest());
    // With different dimensions a lower mip number need not mean finer detail.
    cachedWidth = 1024;
    texture.Streaming = old;
    texture.CompressionCacheKey = 42;
    g_StreamingFrame = 480;
    publish();
    assert(hasRequest());
    cachedWidth = 2048;
    for (UINT age : {1u, 30u, 300u, 301u, 360u}) {
        for (UINT tail : {1u, 2u, 3u}) {
            for (UINT level = 0; level <= tail; ++level) {
                g_StreamingFrame = 4294967640ull; // Publication tick beyond UINT32_MAX.
                texture.Streaming = make_shared<TextureStreamingState>(level, tail, g_StreamingFrame - age);
                texture.CompressionCacheKey = 42;
                publish();
                const bool stayIdle = level == tail && tail >= 2 && age > options.IdleTextureFrames;
                assert(hasRequest() != stayIdle);
                assert(texture.Streaming->LastTouchedFrame == (stayIdle ? g_StreamingFrame - age : g_StreamingFrame));
            }
        }
    }
    checkScan();
}
"""


def test_idle_bc_replacement():
    compiler = os.environ.get("CXX") or ("cl" if shutil.which("cl") else "c++")
    with TemporaryDirectory() as tmp:
        work = Path(tmp)
        (work / "test.cpp").write_text(fixture, encoding="utf-8")
        if Path(compiler).stem.lower() == "cl":
            flags = ["/nologo", "/std:c++20", "/EHsc", "/utf-8", "/O2"]
        else:
            flags = ["-std=c++20", "-O2", "-o", "test.exe"]
        subprocess.run([compiler, *flags, "test.cpp"], cwd=work, check=True, timeout=60)
        subprocess.run([str(work / "test.exe")], cwd=work, check=True, timeout=10)


if __name__ == "__main__":
    test_idle_bc_replacement()
