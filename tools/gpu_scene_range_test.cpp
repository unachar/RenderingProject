// D3D12 WARP integration test: compile this file and gpuscenebuffer.cpp with the engine's x64 Release
// include paths, /Y- and RENDERINGPROJECT_BUILD_SHARED_PCH=0 (do not pull in ECS globals).
// Link d3d12.lib and dxgi.lib. Run the resulting executable outside the engine.
#include <windows.h>
#include <dxgi1_6.h>
#include <algorithm>
#include <numeric>
#include <stdexcept>
#include <cstdio>
#include "../source/rendering/gpuscene/gpuscenebuffer.h"

using Microsoft::WRL::ComPtr;

static void Check(bool ok, const char* message)
{
    if (!ok)
        throw std::runtime_error(message);
}

static void Verify(HRESULT hr)
{
    if (FAILED(hr))
    {
        std::fprintf(stderr, "HRESULT 0x%08X\n", static_cast<unsigned>(hr));
        throw std::runtime_error("D3D12 WARP setup or copy failed");
    }
}

int main() try
{
    GpuSceneUploadRanges changes;
    changes.Add(0, 0);
    bool overflow = false;
    try
    {
        changes.Add(UINT32_MAX, 1);
    }
    catch (const std::overflow_error&)
    {
        overflow = true;
    }
    Check(overflow && changes.View().empty(), "range overflow was not rejected");
    changes.Add(0, 1000000);
    changes.Add(1000000, 3000000);
    Check(changes.View().size() == 1 && changes.View()[0].Count == 4000000, "contiguous range not merged");
    changes.Clear();
    changes.Add(4, 2);
    changes.Add(6, 1);
    changes.Add(1, 2);
    changes.Add(2, 1);
    const auto ranges = changes.View();
    Check(ranges.size() == 3 && ranges[0].First == 4 && ranges[0].Count == 3 &&
          ranges[1].First == 1 && ranges[2].First == 2, "gap, repeat or ordering lost");

    ComPtr<IDXGIFactory4> factory;
    ComPtr<IDXGIAdapter> warp;
    ComPtr<ID3D12Device> device;
    Verify(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
    Verify(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp)));
    Verify(D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)));
    D3D12_COMMAND_QUEUE_DESC queueDesc{};
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12Fence> fence;
    Verify(device->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(&queue)));
    Verify(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
    uint64_t serial = 0;
    GpuSceneBuffer buffer;
    auto submit = [&](std::span<const uint32_t> expected) {
        ComPtr<ID3D12CommandAllocator> allocator;
        ComPtr<ID3D12GraphicsCommandList> list;
        Verify(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)));
        Verify(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&list)));
        buffer.Copy(list.Get(), 0);
        D3D12_RESOURCE_BARRIER barrier{};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition.pResource = buffer.Resource();
        barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
        barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
        list->ResourceBarrier(1, &barrier);
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = D3D12_HEAP_TYPE_READBACK;
        heap.CreationNodeMask = heap.VisibleNodeMask = 1;
        auto desc = buffer.Resource()->GetDesc();
        desc.Width = expected.size_bytes();
        ComPtr<ID3D12Resource> readback;
        Verify(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST,
                                               nullptr, IID_PPV_ARGS(&readback)));
        list->CopyBufferRegion(readback.Get(), 0, buffer.Resource(), 0, desc.Width);
        Verify(list->Close());
        ID3D12CommandList* execute[] = {list.Get()};
        queue->ExecuteCommandLists(1, execute);
        Verify(queue->Signal(fence.Get(), ++serial));
        Verify(fence->SetEventOnCompletion(serial, nullptr));
        void* mapped = nullptr;
        Verify(readback->Map(0, nullptr, &mapped));
        const bool same = std::equal(expected.begin(), expected.end(), static_cast<const uint32_t*>(mapped));
        const D3D12_RANGE noWrite{};
        readback->Unmap(0, &noWrite);
        Check(same, "copied GPU bytes differ from expected");
    };

    std::vector<uint32_t> values(12);
    std::iota(values.begin(), values.end(), 10u);
    buffer.BeginFrame(0);
    buffer.Ensure(device.Get(), 12, 4, 0, L"Range test");
    auto stage = [&] {
        return buffer.StageRanges(device.Get(), 0, values.data(), static_cast<uint32_t>(values.size()), changes.View());
    };
    Check(stage() == 48, "initial full upload missing");
    // Rebuild the graph without recording the first upload: full data is still required.
    buffer.BeginFrame(0);
    Check(stage() == 48, "abandoned full upload not retried");
    submit(values);
    buffer.BeginFrame(0);
    std::iota(values.begin(), values.end(), 100u);
    Check(stage() == 24, "partial range byte count");
    std::vector<uint32_t> expected{10, 101, 102, 13, 104, 105, 106, 17, 18, 19, 20, 21};
    submit(expected);

    buffer.BeginFrame(0);
    const uint32_t sparse[] = {11, 7, 8};
    Check(buffer.Stage(device.Get(), 0, values.data(), 12, sparse) == 12, "sparse upload byte count");
    for (uint32_t id : sparse)
        expected[id] = values[id];
    submit(expected);
    changes.Clear();
    changes.Add(11, 2);
    bool rejected = false;
    try
    {
        stage();
    }
    catch (const std::out_of_range&)
    {
        rejected = true;
    }
    Check(rejected, "out-of-bounds range accepted");

    changes.Clear();
    buffer.BeginFrame(0);
    values.resize(2 * 1024 * 1024, 37u);
    buffer.Ensure(device.Get(), static_cast<uint32_t>(values.size()), 4, 0, L"Large upload");
    Check(stage() == values.size() * 4, "growth did not trigger full upload");
    submit(values);
    buffer.BeginFrame(0);
    const uint64_t peak = buffer.MemoryBytes();
    changes.Add(0, static_cast<uint32_t>(values.size()));
    Check(stage() == values.size() * 4, "active large slot not reused");
    submit(values);
    buffer.BeginFrame(0);
    Check(buffer.MemoryBytes() == peak, "trimmed an actively used slot");
    changes.Clear();
    Check(stage() == 0, "empty queue caused a copy");
    buffer.BeginFrame(1);
    Check(buffer.MemoryBytes() == peak, "released another frame's allocation");
    buffer.BeginFrame(0);
    Check(peak - buffer.MemoryBytes() == values.size() * 4, "idle large UPLOAD was retained");
    changes.Add(0, 1);
    values[0] = 0;
    Check(stage() == 4, "small upload after trimming failed");
    submit(values);
    std::puts("PASS: range merging, WARP readback, retries, sparse updates, idle UPLOAD trim");
    return 0;
}
catch (const std::exception& e)
{
    std::fprintf(stderr, "%s\n", e.what());
    return 1;
}
