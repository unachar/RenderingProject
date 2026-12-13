/*
From an x64 MSVC developer prompt:
cl /std:c++20 /EHsc tools\atmosphere_lut_queue_test.cpp d3d12.lib dxgi.lib
*/
#include "../source/rendering/atmospherelutqueuestate.h"
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <cstdio>
#include <cstdlib>

using Microsoft::WRL::ComPtr;

static void Check(HRESULT result)
{
    if (FAILED(result))
    {
        std::fprintf(stderr, "D3D12 WARP %08lx\n", static_cast<unsigned long>(result));
        std::exit(2);
    }
}

static void Require(bool pass)
{
    if (!pass)
    {
        std::fprintf(stderr, "Atmosphere LUT ordering assertion failed\n");
        std::exit(3);
    }
}

int main()
{
    ComPtr<IDXGIFactory4> factory;
    Check(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
    ComPtr<IDXGIAdapter> warp;
    Check(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp)));
    ComPtr<ID3D12Device> device;
    Check(D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)));

    auto queue = [&](D3D12_COMMAND_LIST_TYPE type) {
        D3D12_COMMAND_QUEUE_DESC description{};
        description.Type = type;
        ComPtr<ID3D12CommandQueue> result;
        Check(device->CreateCommandQueue(&description, IID_PPV_ARGS(&result)));
        return result;
    };
    auto graphics = queue(D3D12_COMMAND_LIST_TYPE_DIRECT);
    auto compute = queue(D3D12_COMMAND_LIST_TYPE_COMPUTE);

    auto fence = [&]() {
        ComPtr<ID3D12Fence> value;
        Check(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&value)));
        return value;
    };
    auto completed = fence(), gate = fence(), computeDone = fence();
    HANDLE wake = CreateEvent(nullptr, FALSE, FALSE, nullptr);
    Require(wake != nullptr);
    auto wait = [&](ID3D12Fence* value, UINT64 token) {
        Check(value->SetEventOnCompletion(token, wake));
        Require(WaitForSingleObject(wake, 10000) == WAIT_OBJECT_0);
    };

    auto buffer = [&](D3D12_HEAP_TYPE type, D3D12_RESOURCE_STATES state) {
        D3D12_HEAP_PROPERTIES heap{type, D3D12_CPU_PAGE_PROPERTY_UNKNOWN, D3D12_MEMORY_POOL_UNKNOWN, 1, 1};
        D3D12_RESOURCE_DESC description{};
        description.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        description.Width = 256;
        description.Height = 1;
        description.DepthOrArraySize = description.MipLevels = 1;
        description.SampleDesc.Count = 1;
        description.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        ComPtr<ID3D12Resource> output;
        Check(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &description, state, nullptr,
                                              IID_PPV_ARGS(&output)));
        return output;
    };

    struct Batch
    {
        ComPtr<ID3D12CommandAllocator> Allocator;
        ComPtr<ID3D12GraphicsCommandList> List;
    };
    auto copy = [&](ID3D12CommandQueue* target, ID3D12Resource* dst, ID3D12Resource* src) {
        Batch batch;
        const auto type = target->GetDesc().Type;
        Check(device->CreateCommandAllocator(type, IID_PPV_ARGS(&batch.Allocator)));
        Check(device->CreateCommandList(0, type, batch.Allocator.Get(), nullptr, IID_PPV_ARGS(&batch.List)));
        // Buffers promote from COMMON and decay between submissions, isolating
        // the cross-queue ordering from texture format/state details.
        batch.List->CopyBufferRegion(dst, 0, src, 0, sizeof(unsigned));
        Check(batch.List->Close());
        ID3D12CommandList* lists[]{batch.List.Get()};
        target->ExecuteCommandLists(1, lists);
        return batch;
    };
    constexpr unsigned kSkyA = 0x1122, kSkyC = 0x3344;
    auto upload = [&](unsigned value) {
        auto data = buffer(D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
        unsigned* mapped = nullptr;
        const D3D12_RANGE read{0, 0};
        Check(data->Map(0, &read, reinterpret_cast<void**>(&mapped)));
        *mapped = value;
        data->Unmap(0, nullptr);
        return data;
    };
    auto read = [&](ID3D12Resource* data) {
        unsigned* mapped = nullptr;
        const D3D12_RANGE range{0, sizeof(unsigned)};
        Check(data->Map(0, &range, reinterpret_cast<void**>(&mapped)));
        const auto value = *mapped;
        const D3D12_RANGE noWrite{0, 0};
        data->Unmap(0, &noWrite);
        return value;
    };
    auto a = upload(kSkyA), c = upload(kSkyC);

    for (bool fixed : {false, true})
    {
        const UINT64 start = fixed ? 5 : 1;
        const UINT64 release = fixed ? 2 : 1;
        auto sky = buffer(D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON);
        auto fromFrameB = buffer(D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
        auto finalValue = buffer(D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
        auto init = copy(graphics.Get(), sky.Get(), a.Get());
        Check(graphics->Signal(completed.Get(), start));
        wait(completed.Get(), start);

        AtmosphereLutQueueState<3> state;
        Require(state.CanBuildAsync(0, true, completed->GetCompletedValue()));
        state.RecordSkySample(0, start);     // Original sky produced by frame in swapchain slot 0.
        state.RecordSkySample(0, start + 1); // Another swapchain slot reuses that sky.
        Check(graphics->Wait(gate.Get(), release));
        auto sample = copy(graphics.Get(), fromFrameB.Get(), sky.Get());
        Check(graphics->Signal(completed.Get(), start + 1));

        const bool allowed = fixed ? state.CanBuildAsync(0, false, completed->GetCompletedValue())
                                   : completed->GetCompletedValue() >= start;
        Batch rebuild;
        if (allowed)
        {
            // Old decision: original frame is complete, so overwrite its slot.
            rebuild = copy(compute.Get(), sky.Get(), c.Get());
            Check(compute->Signal(computeDone.Get(), release));
            wait(computeDone.Get(), release);
        }
        Check(gate->Signal(release));
        if (!allowed)
        {
            // New decision: place behind the in-flight graphics read without CPU waiting.
            rebuild = copy(graphics.Get(), sky.Get(), c.Get());
        }
        auto final = copy(graphics.Get(), finalValue.Get(), sky.Get());
        Check(graphics->Signal(completed.Get(), start + 2));
        wait(completed.Get(), start + 2);
        Require(read(fromFrameB.Get()) == (fixed ? kSkyA : kSkyC));
        Require(read(finalValue.Get()) == kSkyC);
        Require(state.CanBuildAsync(0, false, completed->GetCompletedValue()));
    }

    AtmosphereLutQueueState<3> state;
    state.RecordGraphicsBuild(false, 10);
    Require(!state.CanBuildAsync(0, true, 9) && state.CanBuildAsync(0, false, 9));
    state.RecordGraphicsBuild(true, 11);
    Require(!state.CanBuildAsync(1, false, 10) && state.CanBuildAsync(1, true, 11));
    state.RecordSkySample(2, 12);
    Require(!state.CanBuildAsync(2, false, 11) && state.CanBuildAsync(0, false, 11));
    CloseHandle(wake);
    std::puts("PASS WARP: older frame sampled the future LUT before the fix, correct LUT after; shared table hazards checked");
}
