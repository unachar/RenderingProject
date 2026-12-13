"""Run in a VS x64 developer prompt: python tools/texture_batch_sync_test.py.

Use the production batch and upload synchronization functions on D3D12 WARP.
The decode loop is omitted: a cache hit has no pending image. The barrier case
models a DirectStorage upload with GPU transitions but no staging allocation.
"""
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory

root = Path(__file__).resolve().parents[1]
texture = (root / "source/assets/texturemanager.cpp").read_text(encoding="utf-8-sig")


def function(signature):
    start = texture.index(signature)
    return texture[start:texture.index("\n}", start) + 2] + "\n"


source = r"""
#define NOMINMAX
#include "graphicsqueuetimeline.h"
#include <dxgi1_6.h>
#include <chrono>
#include <thread>
#include <cstdio>
#include <vector>
using namespace std;
using Microsoft::WRL::ComPtr;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d\n", #c, __LINE__); ++failures; } } while (0)
int failures = 0;
namespace Debug { void Log(const char*, ...) {} }
namespace GraphicsDevice {
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> queue;
    GraphicsQueueTimeline timeline;
    bool failDrain = false;
    auto GetDevice() { return device.Get(); }
    auto GetCommandQueue() { return queue.Get(); }
    bool WaitForGpuIdle() {
        return !failDrain && SUCCEEDED(timeline.Drain(device.Get(), queue.Get()));
    }
    bool IsDeviceRemoved() { return false; }
}
struct TextureManager {
    static ID3D12GraphicsCommandList* GetBatchCommandList();
    static void ReleaseUploadBuffer(ComPtr<ID3D12Resource>, UINT64, bool = false);
    static bool ExecuteCommandListAndSync(ID3D12GraphicsCommandList*, bool = true);
    static void BeginTextureLoading();
    static void EndTextureLoading();
};
""" + texture[texture.index("static ComPtr<ID3D12CommandAllocator> g_BatchCmdAlloc;"):
               texture.index("struct StreamingUploadEntry")] + "".join(function(fn) for fn in (
    "ID3D12GraphicsCommandList* TextureManager::GetBatchCommandList(",
    "void TextureManager::ReleaseUploadBuffer(",
    "bool TextureManager::ExecuteCommandListAndSync(",
    "void TextureManager::BeginTextureLoading(")) + """
void TextureManager::EndTextureLoading() {
    if (!g_IsBatchLoading) return;
""" + texture[texture.index("    if (!TextureManager::ExecuteCommandListAndSync(g_BatchCmdList.Get()))"):
              texture.index("ComPtr<ID3D12Resource> TextureManager::CreateSolidColorTexture(")] + r"""
int main() {
    using namespace GraphicsDevice;
    ComPtr<IDXGIFactory4> factory;
    ComPtr<IDXGIAdapter1> warp;
    D3D12_COMMAND_QUEUE_DESC desc{};
    if (FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory))) ||
        FAILED(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp))) ||
        FAILED(D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device))) ||
        FAILED(device->CreateCommandQueue(&desc, IID_PPV_ARGS(&queue))) ||
        FAILED(timeline.Initialize(device.Get()))) return 2;

    ComPtr<ID3D12Fence> gate;
    if (FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&gate))) ||
        FAILED(queue->Wait(gate.Get(), 1))) return 2;
    thread release([&] { this_thread::sleep_for(chrono::milliseconds(250)); gate->Signal(1); });
    const auto started = chrono::steady_clock::now();
    for (int i = 0; i < 64; ++i) {
        TextureManager::BeginTextureLoading();
        TextureManager::EndTextureLoading();
    }
    const auto elapsed = chrono::duration<double, milli>(chrono::steady_clock::now() - started).count();
    printf("64 cache-only batches: %.3f ms, gate=%llu, drains=%llu\n", elapsed,
           gate->GetCompletedValue(), timeline.DrainCount());
    CHECK(gate->GetCompletedValue() == 0);
    CHECK(timeline.DrainCount() == 0);
    release.join();

    TextureManager::BeginTextureLoading();
    auto* list = TextureManager::GetBatchCommandList();
    if (!list) return 2;
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    list->ResourceBarrier(1, &barrier);
    TextureManager::EndTextureLoading();
    CHECK(timeline.DrainCount() == 1);
    CHECK(timeline.PendingSubmission() == 1);

    ComPtr<ID3D12Resource> upload;
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC resource{};
    resource.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    resource.Width = 512;
    resource.Height = resource.DepthOrArraySize = resource.MipLevels = resource.SampleDesc.Count = 1;
    resource.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &resource,
        D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&upload)))) return 2;
    ComPtr<ID3D12Resource> readback;
    heap.Type = D3D12_HEAP_TYPE_READBACK;
    if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &resource,
        D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback)))) return 2;
    for (int i = 0; i < 2; ++i) {
        TextureManager::BeginTextureLoading();
        auto* commands = TextureManager::GetBatchCommandList();
        if (!commands) return 2;
        void* data = nullptr;
        if (FAILED(upload->Map(0, nullptr, &data))) return 2;
        *static_cast<int*>(data) = 123 + i;
        upload->Unmap(0, nullptr);
        commands->CopyBufferRegion(readback.Get(), 0, upload.Get(), 0, sizeof(int));
        TextureManager::ReleaseUploadBuffer(upload, 512, true);
        failDrain = i == 1;
        TextureManager::EndTextureLoading();
        if (!failDrain) {
            if (FAILED(readback->Map(0, nullptr, &data))) return 2;
            CHECK(*static_cast<int*>(data) == 123);
            readback->Unmap(0, nullptr);
        }
        CHECK(g_DeferredUploadReturns.size() == i);
        CHECK(g_UploadPool.size() == (i == 0 ? 1 : 0));
        g_UploadPool.clear();
    }
    failDrain = false;
    TextureManager::BeginTextureLoading();
    CHECK(!g_IsBatchLoading);
    CHECK(timeline.DrainCount() == 2);
    CHECK(WaitForGpuIdle());
    printf("WARP texture batch sync: %d failures\n", failures);
    return failures ? 1 : 0;
}
"""

if __name__ == "__main__":
    with TemporaryDirectory() as tmp:
        folder = Path(tmp)
        (folder / "batch.cpp").write_text(source, encoding="utf-8")
        subprocess.run(["cl", "/nologo", "/std:c++20", "/utf-8", "/EHsc", "/O2",
                        f"/I{root / 'source/rendering'}", "batch.cpp", "/link", "d3d12.lib", "dxgi.lib"],
                       cwd=tmp, check=True)
        subprocess.run([str(folder / "batch.exe")], cwd=tmp, check=True, timeout=15)
