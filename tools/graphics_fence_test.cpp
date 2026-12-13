// cl /std:c++20 /EHsc tools\graphics_fence_test.cpp d3d12.lib dxgi.lib
#include "../source/rendering/graphicsqueuetimeline.h"
#include <dxgi1_6.h>
#include <cstdio>
#include <thread>

using Microsoft::WRL::ComPtr;

#define CHECK(expr) do { if (!(expr)) { printf("FAIL line %d: %s\n", __LINE__, #expr); return 1; } } while (false)

int main()
{
    ComPtr<IDXGIFactory4> factory;
    ComPtr<IDXGIAdapter1> warp;
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> graphics;
    ComPtr<ID3D12CommandQueue> compute;
    D3D12_COMMAND_QUEUE_DESC desc{};
    CHECK(SUCCEEDED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory))));
    CHECK(SUCCEEDED(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp))));
    CHECK(SUCCEEDED(D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device))));
    CHECK(SUCCEEDED(device->CreateCommandQueue(&desc, IID_PPV_ARGS(&graphics))));
    desc.Type = D3D12_COMMAND_LIST_TYPE_COMPUTE;
    CHECK(SUCCEEDED(device->CreateCommandQueue(&desc, IID_PPV_ARGS(&compute))));

    GraphicsQueueTimeline timeline;
    CHECK(SUCCEEDED(timeline.Initialize(device.Get())));
    UINT64 slots[3]{};
    for (int frame = 0; frame < 64; ++frame)
    {
        // An editor scene switch and a render-target change while recording
        // must not make an unsubmitted readback eligible for Map or recycling.
        const auto reserved = timeline.PendingSubmission();
        CHECK(SUCCEEDED(timeline.Drain(device.Get(), graphics.Get())));
        CHECK(SUCCEEDED(timeline.Drain(device.Get(), graphics.Get())));
        CHECK(timeline.CompletedSubmission() < reserved);
        CHECK(timeline.PendingSubmission() == reserved);
        CHECK(FAILED(timeline.WaitForFrame(device.Get(), reserved)));

        auto& slot = slots[frame % 3];
        const UINT64 previous = slot;
        CHECK(FAILED(timeline.SignalFrame(nullptr, slot)));
        CHECK(slot == previous && timeline.PendingSubmission() == reserved);
        CHECK(SUCCEEDED(timeline.SignalFrame(graphics.Get(), slot)));
        CHECK(slot == reserved);
        CHECK(SUCCEEDED(timeline.Drain(device.Get(), graphics.Get())));
        CHECK(timeline.CompletedSubmission() == reserved);
        CHECK(SUCCEEDED(timeline.WaitForFrame(device.Get(), slots[(frame + 1) % 3])));
    }
    CHECK(timeline.DrainCount() == 192);

    // Cross-queue dependency: even a wait longer than one health check must not
    // complete the pending frame until the compute queue opens the gate.
    ComPtr<ID3D12Fence> gate;
    CHECK(SUCCEEDED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&gate))));
    CHECK(SUCCEEDED(graphics->Wait(gate.Get(), 1)));
    CHECK(SUCCEEDED(timeline.SignalFrame(graphics.Get(), slots[0])));
    std::jthread release([&] {
        Sleep(650);
        if (FAILED(compute->Signal(gate.Get(), 1)))
        {
            gate->Signal(2);
        }
    });
    CHECK(SUCCEEDED(timeline.WaitForFrame(device.Get(), slots[0])));
    CHECK(gate->GetCompletedValue() == 1);
    CHECK(timeline.CompletedSubmission() == slots[0]);
    release.join();

    timeline.Reset();
    CHECK(timeline.CompletedSubmission() == 0 && timeline.DrainCount() == 0);
    CHECK(FAILED(timeline.Drain(device.Get(), graphics.Get())));
    CHECK(SUCCEEDED(timeline.Initialize(device.Get())));
    CHECK(timeline.PendingSubmission() == 1);
    printf("PASS WARP: 64 frames, 192 independent drains, failed signals, cross-queue wait, reset\n");
    return 0;
}
