"""CPU regression for late BC publication and the production streaming promotion predicate."""
import os
from pathlib import Path
import shutil
import subprocess
from tempfile import TemporaryDirectory


source = (Path(__file__).resolve().parents[1] / "source/assets/texturemanager.cpp").read_text(encoding="utf-8-sig")


def section(start, end, after=""):
    first = source.index(start, source.index(after))
    return source[first:source.index(end, first)]


fixture = r"""
#include <cassert>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <utility>
using namespace std;
using UINT = unsigned;
struct Desc { UINT Width = 2048, Height = 2048; };
struct MockResource {
    MockResource* Get() { return this; }
    MockResource* operator->() { return this; }
    explicit operator bool() const { return true; }
    Desc GetDesc() const { return {}; }
};
struct TextureStreamingState {
    UINT MostDetailedResidentMip, TailFirstMip;
    uint64_t LastTouchedFrame, LastChangedFrame = 0;
};
struct TextureData {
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
struct Settings { bool Enabled = true; UINT IdleTextureFrames = 300; } options;
struct Statistics { uint64_t TextureBytes = 1, CompressedReplacements = 0; } stats;
namespace TextureCompression {
    Settings GetSettings() { return options; }
    bool TryLoadCached(uint64_t key, TexMetadata&, ScratchImage&) { return key == 42; }
}
bool canWait;
bool ensureIdle() { return canWait; }
int device;
int clampMip;
uint64_t allocationBytes(const TextureData&) { return 1; }
void ReleaseReplacedStreamingPixels(const auto&) {}
void CreateShaderResourceView(MockResource*, Desc, int srv, UINT level) {
    assert(canWait && srv == 7);
    clampMip = int(level);
}
MockResource LoadTextureToDevice(auto...) { return {}; }
MockResource LoadReservedTextureToDevice(int, TexMetadata&, ScratchImage&, shared_ptr<TextureStreamingState>& state) {
    state = make_shared<TextureStreamingState>(2u, 2u, g_StreamingFrame);
    return {};
}
void publish() {
""" + section("    // Publish completed BC caches", "    if (!g_ReservedResourcesSupported") + r"""
}
bool wantsDetail() {
""" + section("    for (auto& pair : m_Textures)", "        const UINT mip = state->MostDetailedResidentMip - 1;",
              after="    const uint64_t uploadLimit =") + r"""
        return true;
    }
    return false;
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
    assert(!wantsDetail() && texture.Streaming->LastTouchedFrame == 1);
    ++g_StreamingFrame;
    assert(!wantsDetail());
    TextureManager::TouchTexture(7);
    assert(wantsDetail());
    // With different dimensions a lower mip number need not mean finer detail.
    cachedWidth = 1024;
    texture.Streaming = old;
    texture.CompressionCacheKey = 42;
    g_StreamingFrame = 480;
    publish();
    assert(wantsDetail());
    cachedWidth = 2048;
    for (UINT age : {1u, 30u, 300u, 301u, 360u}) {
        for (UINT tail : {1u, 2u, 3u}) {
            for (UINT level = 0; level <= tail; ++level) {
                g_StreamingFrame = 4294967640ull; // Publication tick beyond UINT32_MAX.
                texture.Streaming = make_shared<TextureStreamingState>(level, tail, g_StreamingFrame - age);
                texture.CompressionCacheKey = 42;
                publish();
                const bool stayIdle = level == tail && tail >= 2 && age > options.IdleTextureFrames;
                assert(wantsDetail() != stayIdle);
                assert(texture.Streaming->LastTouchedFrame == (stayIdle ? g_StreamingFrame - age : g_StreamingFrame));
            }
        }
    }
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
