"""MSVC x64 + WARP: verify the production live material texture queue and its idle cost.

Only the dynamic-pixel section of UpdateStreaming runs. SRV publication is recorded
instead of writing into the engine heap. Uploads and texture readback use D3D12.
"""
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory


root = Path(__file__).resolve().parents[1] / "source"
cpp = (root / "assets/texturemanager.cpp").read_text(encoding="utf-8-sig")
header = (root / "assets/texturemanager.h").read_text(encoding="utf-8-sig")
compression = (root / "assets/texturecompression.inl").read_text(encoding="utf-8-sig")
update = cpp[cpp.index("void TextureManager::UpdateStreaming("):]


def cut(text, start, end):
    first = text.index(start)
    return text[first:text.index(end, first)]


# Start directly after the preceding data texture pass, without editing the queue handoff.
dynamic = update[update.index("\n    }", update.index("texture.Ready = true;")) + 6:
                 update.index("    // Publish completed BC caches")]
fixture = r"""
#define NOMINMAX
#include "graphicsqueuetimeline.h"
#include "d3dx12.h"
#include "d3d12bufferstate.h"
#include "texturecompression.h"
#include <dxgi1_6.h>
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <optional>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>
using namespace std;
using Microsoft::WRL::ComPtr;
namespace Debug { void Log(const char*, ...) { abort(); } }

thread_local size_t allocations, requested, reject;
void* operator new(size_t bytes) {
    if (reject && !--reject) throw bad_alloc();
    ++allocations;
    requested += bytes;
    if (void* p = malloc(bytes ? bytes : 1)) return p;
    throw bad_alloc();
}
void operator delete(void* p) noexcept { free(p); }
void operator delete(void* p, size_t) noexcept { free(p); }

void check(HRESULT hr) { if (FAILED(hr)) { fprintf(stderr, "%08x\n", unsigned(hr)); exit(2); } }
struct TextureStreamingState;
void ReleaseReplacedStreamingPixels(const shared_ptr<TextureStreamingState>& state) { assert(!state); }
void WriteGraphicsLog(const char*, ...) { abort(); }
vector<int> views;
struct TextureManager {
""" + cut(header, "    struct TextureData", "    static vector<TextureMap") + r"""
    static void UpdateDynamicPixels(const filesystem::path&, int, int, int, bool, vector<uint8_t>);
    static void UpdateStreaming(ID3D12GraphicsCommandList*);
    static ComPtr<ID3D12Resource> AcquireUploadBuffer(ID3D12Device*, UINT64);
    static void ReleaseUploadBuffer(ComPtr<ID3D12Resource>, UINT64, bool);
    static void CreateShaderResourceView(ID3D12Resource*, const D3D12_RESOURCE_DESC&, int slot, UINT) {
        views.push_back(slot);
    }
};
TextureManager::TextureMap TextureManager::m_Textures;
namespace TextureCompression {
""" + cut(compression, "    std::string KeySuffix(", "    std::string StripKeySuffix(") + r"""
}
namespace GraphicsDevice {
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> queue;
    GraphicsQueueTimeline timeline;
    auto GetDevice() { return device.Get(); }
    bool available = true;
    int waits = 0;
    void (*producer)() = nullptr;
    bool WaitForGpuIdle() {
        ++waits;
        if (producer) thread(exchange(producer, nullptr)).join(); // The queue lock must already be released.
        return available && SUCCEEDED(timeline.Drain(device.Get(), queue.Get()));
    }
}
""" + cut(cpp, "static mutex g_TextureMutex;", "struct RetiredTextureHeap") + \
    cut(cpp, "string PathToUtf8(", "HRESULT LoadImageFromFile(") + \
    cut(cpp, "ComPtr<ID3D12Resource> TextureManager::AcquireUploadBuffer(", "bool TextureManager::ExecuteCommandListAndSync(") + \
    cut(cpp, "namespace\n{\n    struct PendingDynamicPixels", "int TextureManager::CreateDataTexture(") + \
    cut(cpp, "void TextureManager::UpdateDynamicPixels(", "void TextureManager::UpdateStreaming(") + r"""
void TextureManager::UpdateStreaming(ID3D12GraphicsCommandList* commandList) {
""" + cut(update, "    if (!commandList)", "    auto& stats") + \
    cut(update, "    bool idle = false;", "\n    };") + "\n    };\n" + dynamic + r"""
}
using namespace GraphicsDevice;
ComPtr<ID3D12CommandAllocator> allocatorForTest;
ComPtr<ID3D12GraphicsCommandList> listForTest;
void verifyPixels(ID3D12Resource* texture, uint8_t value, UINT bytesPerChannel) {
    const auto desc = texture->GetDesc();
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
    UINT rows;
    UINT64 pitch, size;
    device->GetCopyableFootprints(&desc, 0, 1, 0, &footprint, &rows, &pitch, &size);
    assert(rows == 2 && pitch == 3 * 4 * bytesPerChannel);
    const auto heap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_READBACK);
    const auto buffer = CD3DX12_RESOURCE_DESC::Buffer(size);
    ComPtr<ID3D12Resource> readback;
    check(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer, D3D12_RESOURCE_STATE_COPY_DEST,
                                          nullptr, IID_PPV_ARGS(&readback)));
    D3D12_RESOURCE_BARRIER barrier = CD3DX12_RESOURCE_BARRIER::Transition(texture,
        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
        D3D12_RESOURCE_STATE_COPY_SOURCE);
    listForTest->ResourceBarrier(1, &barrier);
    CD3DX12_TEXTURE_COPY_LOCATION dest(readback.Get(), footprint), src(texture, 0);
    listForTest->CopyTextureRegion(&dest, 0, 0, 0, &src, nullptr);
    swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
    listForTest->ResourceBarrier(1, &barrier);
    check(listForTest->Close());
    ID3D12CommandList* lists[] = {listForTest.Get()};
    queue->ExecuteCommandLists(1, lists);
    check(timeline.Drain(device.Get(), queue.Get()));
    uint8_t* pixels = nullptr;
    check(readback->Map(0, nullptr, reinterpret_cast<void**>(&pixels)));
    for (UINT row = 0; row < rows; ++row)
        for (UINT64 x = 0; x < pitch; ++x)
            assert(pixels[row * footprint.Footprint.RowPitch + x] == value);
    readback->Unmap(0, nullptr);
    g_StreamingUploads.clear();
    check(allocatorForTest->Reset());
    check(listForTest->Reset(allocatorForTest.Get(), nullptr));
}
void publish(const char* path, uint8_t value, int bytes = 1) {
    TextureManager::UpdateDynamicPixels(path, 3, 2, bytes, true, vector<uint8_t>(24 * bytes, value));
}
int main() {
    ComPtr<IDXGIFactory4> factory;
    ComPtr<IDXGIAdapter1> warp;
    check(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)));
    check(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp)));
    check(D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)));
    D3D12_COMMAND_QUEUE_DESC desc{};
    check(device->CreateCommandQueue(&desc, IID_PPV_ARGS(&queue)));
    check(timeline.Initialize(device.Get()));
    check(device->CreateCommandAllocator(desc.Type, IID_PPV_ARGS(&allocatorForTest)));
    check(device->CreateCommandList(0, desc.Type, allocatorForTest.Get(), nullptr, IID_PPV_ARGS(&listForTest)));
    auto run = [] { TextureManager::UpdateStreaming(listForTest.Get()); };
    const auto key = MakeTextureCacheKey("live.png");
    auto& textures = TextureManager::m_Textures;
    auto& color = textures[key];
    color.SrvIndex = 7;
    color.GeneratedSrgb = true;
    const auto heap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_DEFAULT);
    const auto initial = CD3DX12_RESOURCE_DESC::Tex2D(DXGI_FORMAT_R8G8B8A8_UNORM, 1, 1, 1, 1);
    check(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &initial,
                                         D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&color.Resource)));
    auto& normal = textures[key + "#tc:normal"];
    normal.Resource = color.Resource;
    normal.SrvIndex = 9;
    textures[key + "#tc:r"].SrvIndex = 10; // No resource.
    textures[key + "#tc:rg"].Resource = color.Resource; // Invalid SRV.
    publish("hidden.png", 1);
    publish("LIVE.png", 2);
    publish("live.png", 3);
    TextureManager::UpdateStreaming(nullptr);
    assert(g_PendingDynamic.size() == 2 && g_PendingDynamic.at(key).Pixels[0] == 3 && !waits);

    // A failing MSVC map constructor must not consume the queue or leave the producer lock held.
    reject = 1;
    try { run(); abort(); } catch (const bad_alloc&) {}
    assert(g_PendingDynamic.size() == 2 && !waits && views.empty());
    available = false;
    run();
    assert(g_PendingDynamic.size() == 1 && g_PendingDynamic.at(key).Pixels[0] == 3 && waits == 1);
    producer = [] { publish("live.png", 4); };
    run();
    assert(g_PendingDynamic.at(key).Pixels[0] == 4 && waits == 2); // Retry must not overwrite the newer edit.
    available = true;
    producer = [] { publish("live.png", 5); };
    run();
    assert(g_PendingDynamic.at(key).Pixels[0] == 5 && waits == 3 && (views == vector<int>{7,9}));
    assert(color.Resource->GetDesc().Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB);
    assert(normal.Resource->GetDesc().Format == DXGI_FORMAT_R8G8B8A8_UNORM);
    verifyPixels(color.Resource.Get(), 4, 1);
    run();
    assert(g_PendingDynamic.empty() && waits == 3 && views.size() == 2);
    verifyPixels(normal.Resource.Get(), 5, 1);
    publish("hidden.png", 6);
    publish("live.png", 7, 2);
    run();
    assert(waits == 4 && (views == vector<int>{7,9,7,9}));
    verifyPixels(color.Resource.Get(), 7, 2);

    // Multiple loaded paths retain the swapped map's order and share one idle wait.
    const auto otherKey = MakeTextureCacheKey("other.png");
    auto& other = textures[otherKey];
    other.Resource = color.Resource;
    other.SrvIndex = 11;
    publish("live.png", 8);
    publish("other.png", 9);
    publish("hidden.png", 10);
    auto expected = views;
    for (const auto& entry : g_PendingDynamic) {
        if (entry.first == key) expected.insert(expected.end(), {7,9});
        if (entry.first == otherKey) expected.push_back(11);
    }
    run();
    assert(views == expected && waits == 5);
    verifyPixels(other.Resource.Get(), 9, 1);
    verifyPixels(normal.Resource.Get(), 8, 1);

    allocations = requested = 0;
    for (int i = 0; i < 10000; ++i) run();
    const auto idleAllocations = allocations;
    printf("WARP dynamic pixels OK; 10000 idle passes: %zu allocations, %zu bytes\n", idleAllocations, requested);
    assert(waits == 5 && views == expected && g_PendingDynamic.empty() && g_StreamingUploads.empty());
    assert(color.ContentRevision == 4 && normal.ContentRevision == 4 && other.ContentRevision == 1 && textures.size() == 5);
    check(listForTest->Close());
    return idleAllocations != 0;
}
"""


def test_texture_dynamic_queue():
    with TemporaryDirectory() as tmp:
        path = Path(tmp)
        (path / "dynamic.cpp").write_text(fixture, encoding="utf-8")
        subprocess.run(["cl", "/nologo", "/std:c++20", "/utf-8", "/EHsc", "/O2", "/MT", "/UNDEBUG",
                        f"/I{root}", f"/I{root / 'rendering'}", f"/I{root / 'assets'}",
                        "dynamic.cpp", "/link", "d3d12.lib", "dxgi.lib"], cwd=tmp, check=True, timeout=90)
        subprocess.run([path / "dynamic.exe"], cwd=tmp, check=True, timeout=20)


if __name__ == "__main__":
    test_texture_dynamic_queue()
