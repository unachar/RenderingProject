"""Exercise the production texture batch drain with counted CPU pixels and mock uploads."""
import os
from pathlib import Path
import shutil
import subprocess
from tempfile import TemporaryDirectory


source = (Path(__file__).resolve().parents[1] / "source/assets/texturemanager.cpp").read_text(encoding="utf-8-sig")


def section(start, end):
    first = source.index(start)
    return source[first:source.index(end, first)]


fixture = r"""
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <future>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <vector>
using namespace std;

bool countWaitAllocations, readyFailures;
size_t waitAllocations, waitBytes;
void* operator new(size_t n) {
    if (countWaitAllocations) {
        ++waitAllocations;
        waitBytes += n;
    }
    if (void* p = malloc(n ? n : 1)) return p;
    throw bad_alloc();
}
void operator delete(void* p) noexcept { free(p); }
void operator delete(void* p, size_t) noexcept { free(p); }

constexpr size_t side = 512;
constexpr size_t bytes = (4 * side * side - 1) / 3 * 4; // RGBA8, full mip chain
size_t decoded, staged, peak, atSubmit, returned;
int requests, finished, published;
bool mixed, submitted, retained;
struct ScratchImage {
    vector<uint8_t> pixels;
    ScratchImage(int id) : pixels(bytes, uint8_t(id)) { decoded += pixels.size(); }
    ~ScratchImage() { decoded -= pixels.size(); }
};
enum class TextureUsage { Color };
struct TexMetadata { int format; };
""" + section("struct DecodedEntry", "string PathToUtf8(") + r"""
struct ID3D12Device {};
namespace GraphicsDevice { ID3D12Device* GetDevice() { return nullptr; } }
namespace TextureCompression { int FileCacheKey(const auto&, TextureUsage) { return 42; } }
namespace Debug { void Log(const char*, ...) {} }
bool IsCompressed(int) { return false; }
void EnsureMipChain(TexMetadata&, ScratchImage&) { assert(finished == requests); }
struct ID3D12Resource { int GetDesc() const { return 0; } } reserved, committed, error;
template<class T> struct ComPtr {
    T* value = nullptr;
    T* Get() const { return value; }
    T* operator->() const { return value; }
    explicit operator bool() const { return value; }
};
struct TextureStreamingState {
    int MostDetailedResidentMip = 1;
    vector<uint8_t> pixels;
};
struct TextureData {
    ComPtr<ID3D12Resource> Resource;
    shared_ptr<TextureStreamingState> Streaming;
    int SrvIndex, CompressionCacheKey = 0;
    int64_t SourceTime = 0;
};
struct UploadPoolEntry { vector<uint8_t> Resource; size_t Size; };
vector<UploadPoolEntry> g_DeferredUploadReturns;
mutex g_TextureMutex, g_UploadMutex;
bool g_IsBatchLoading, g_BatchSubmissionFailed;
ComPtr<ID3D12Resource> m_ErrorTexture{&error}, g_BatchCmdList;
shared_ptr<TextureStreamingState> stream;

ComPtr<ID3D12Resource> LoadReservedTextureToDevice(ID3D12Device*, const TexMetadata&,
                                                   const ScratchImage& image, auto& state) {
    if (!mixed || image.pixels.front() != 1) return {};
    state = make_shared<TextureStreamingState>();
    state->pixels = image.pixels;
    return {&reserved};
}
ComPtr<ID3D12Resource> LoadTextureToDevice(ID3D12Device*, const TexMetadata&, const ScratchImage& image) {
    if (mixed && image.pixels.front() == 3) return {};
    g_DeferredUploadReturns.push_back({image.pixels, bytes});
    staged += bytes;
    peak = max(peak, decoded + staged);
    return {&committed};
}
struct TextureManager {
    static void CreateShaderResourceView(ID3D12Resource* p, int, int index, int mip = 0) {
        countWaitAllocations = false; // Stop before the first publication.
        assert(index == published + 1 && mip == int(p == &reserved));
    }
    static void StoreTexture(const string& key, TextureData data) {
        int id = ++published;
        assert(key == to_string(id) && data.SrvIndex == id);
        if (readyFailures) {
            assert(data.Resource.Get() == &error);
            return;
        }
        if (mixed && id == 1) {
            assert(data.Resource.Get() == &reserved && data.Streaming);
            stream = data.Streaming;
        } else if (mixed && id >= 3) {
            assert(data.Resource.Get() == &error);
        } else {
            assert(data.Resource.Get() == &committed && data.CompressionCacheKey == 42);
        }
        int imagesLeft = max(0, (mixed ? 3 : requests) - id);
        retained |= decoded != bytes * imagesLeft;
    }
    static bool ExecuteCommandListAndSync(ID3D12Resource*) {
        assert(published == requests && returned == 0);
        atSubmit = decoded;
        submitted = true;
        int id = mixed ? 2 : 1;
        for (const auto& entry : g_DeferredUploadReturns) {
            const auto& pixels = entry.Resource;
            assert(pixels.size() == bytes && all_of(pixels.begin(), pixels.end(), [id](auto p) { return p == id; }));
            ++id;
        }
        return !mixed; // A failed submit must keep the staging allocations alive.
    }
    static void ReleaseUploadBuffer(vector<uint8_t> pixels, size_t size, bool defer) {
        assert(submitted && !defer && size == pixels.size());
        returned += size;
    }
    static void EndTextureLoading();
};
""" + section("void TextureManager::EndTextureLoading()", "ComPtr<ID3D12Resource> TextureManager::CreateSolidColorTexture(") + r"""
int main(int argc, char** argv) {
    readyFailures = argc > 1 && string(argv[1]) == "ready";
    mixed = argc > 1 && !readyFailures;
    if (readyFailures) {
        // Ready worker promises isolate the cost of the all-decodes barrier from image work.
        requests = 1024;
        for (int id = 1; id <= requests; ++id) {
            auto entry = make_shared<DecodedEntry>();
            entry->Key = to_string(id);
            entry->SrvIndex = id;
            if (id % 11) { // Some entries have no future.
                entry->Future = entry->Promise.get_future();
                if (id % 17) entry->Promise.set_value(false);
                else entry->Promise.set_exception(make_exception_ptr(1));
            }
            g_PendingTextures.push_back(entry);
        }
        g_IsBatchLoading = countWaitAllocations = true;
        TextureManager::EndTextureLoading();
        assert(!g_IsBatchLoading && submitted && !g_BatchSubmissionFailed && g_PendingTextures.empty());
        printf("Ready batch wait: %zu allocations, %zu bytes\n", waitAllocations, waitBytes);
        fflush(stdout);
        assert(!countWaitAllocations && !waitAllocations);
        return 0;
    }
    requests = mixed ? 5 : 8;
    g_IsBatchLoading = true;
    for (int id = 1; id <= requests; ++id) {
        auto entry = make_shared<DecodedEntry>();
        entry->Key = to_string(id);
        entry->SrvIndex = id;
        // Deferred workers make the wait order and all-decodes barrier observable.
        entry->Future = async(launch::deferred, [id, p = entry.get()] {
            ++finished;
            assert(finished == id);
            if (mixed && id == 4) return false;
            if (mixed && id == 5) throw 1; // wait(), not get(): keep the error texture.
            p->Image = make_unique<ScratchImage>(id);
            return true;
        });
        g_PendingTextures.push_back(entry);
    }
    TextureManager::EndTextureLoading();
    assert(!g_IsBatchLoading && submitted && g_PendingTextures.empty());
    assert(g_BatchSubmissionFailed == mixed);
    if (mixed) {
        assert(stream && stream->pixels.size() == bytes);
        assert(all_of(stream->pixels.begin(), stream->pixels.end(), [](auto p) { return p == 1; }));
        assert(!returned && g_DeferredUploadReturns.size() == 1);
    } else {
        assert(g_DeferredUploadReturns.empty() && returned == requests * bytes);
        printf("Decoded bytes at submit: %zu, peak decoded + mock staging: %zu\n", atSubmit, peak);
        fflush(stdout);
        assert(peak == (requests + 1) * bytes);
    }
    assert(!retained && atSubmit == 0 && decoded == 0);
}
"""


def test_texture_batch_decode():
    compiler = os.environ.get("CXX") or ("cl" if shutil.which("cl") else "c++")
    with TemporaryDirectory() as tmp:
        work = Path(tmp)
        (work / "test.cpp").write_text(fixture, encoding="utf-8")
        if Path(compiler).stem.lower() == "cl":
            flags = ["/nologo", "/std:c++20", "/EHsc", "/utf-8", "/O2"]
        else:
            flags = ["-std=c++20", "-O2", "-pthread", "-o", "test.exe"]
        subprocess.run([compiler, *flags, "test.cpp"], cwd=work, check=True, timeout=60)
        for args in ([], ["mixed"], ["ready"]):
            subprocess.run([str(work / "test.exe"), *args], cwd=work, check=True, timeout=10)


if __name__ == "__main__":
    test_texture_batch_decode()
