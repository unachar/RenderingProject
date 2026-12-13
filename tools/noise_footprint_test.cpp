// Standalone D3D12 WARP test; no game, external assets or GPU required.
// From a VS x64 developer prompt in the repository root, with project DXC on PATH:
//   dxc -T cs_6_0 -E main -O3 -Fo probe.cso tools/noise_footprint_test.hlsl
//   dxc -T cs_6_0 -E main -O3 -Fo cache.cso shader/hlsl/NoiseCacheCS.hlsl
//   cl /std:c++20 /EHsc /MT tools/noise_footprint_test.cpp d3d12.lib dxgi.lib
//   noise_footprint_test.exe
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <fstream>
#include <cstdio>
#include <vector>
#include <cstdlib>
#include <string>
#include <iterator>
#include "../source/procedural/proceduralnoisecache.h"
using Microsoft::WRL::ComPtr;
#define Check(hr)                                                                                                      \
    do                                                                                                                 \
    {                                                                                                                  \
        HRESULT status = (hr);                                                                                         \
        if (FAILED(status))                                                                                            \
        {                                                                                                              \
            printf("Line %d failed 0x%08x\n", __LINE__, (unsigned)status);                                             \
            exit(5);                                                                                                   \
        }                                                                                                              \
    } while (0)

int main()
{
    ComPtr<IDXGIFactory4> factory;
    Check(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
    ComPtr<IDXGIAdapter> adapter;
    Check(factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter)));
    ComPtr<ID3D12Device> device;
    Check(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)));
    ComPtr<ID3D12CommandQueue> queue;
    D3D12_COMMAND_QUEUE_DESC queueDesc{};
    Check(device->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(&queue)));
    ComPtr<ID3D12CommandAllocator> allocator;
    Check(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)));
    ComPtr<ID3D12GraphicsCommandList> list;
    Check(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&list)));
    // Match both the production tile generator and the test material.
    D3D12_ROOT_PARAMETER params[6]{};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
    params[0].Descriptor = {0, 15}; // Sample pages
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    params[1].Descriptor = {0, 15}; // Tile requests
    params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    params[2].Descriptor = {1, 15}; // Tile writes during clear / merge
    params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    params[3].Descriptor = {0, 0}; // Test results
    params[4].ParameterType = params[5].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[4].Constants = {0, 0, 1};
    params[5].Constants = {0, 15, 2};
    D3D12_ROOT_SIGNATURE_DESC rootDesc{6, params, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE};
    ComPtr<ID3DBlob> blob;
    Check(D3D12SerializeRootSignature(&rootDesc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, nullptr));
    ComPtr<ID3D12RootSignature> root;
    Check(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root)));
    auto pipeline = [&](const char* name) {
        std::ifstream input(name, std::ios::binary);
        if (!input)
        {
            std::fprintf(stderr, "Missing %s. Compile the two shaders before running the test.\n", name);
            std::exit(3);
        }
        std::vector<char> bytes((std::istreambuf_iterator<char>(input)), {});
        D3D12_COMPUTE_PIPELINE_STATE_DESC desc{};
        desc.pRootSignature = root.Get();
        desc.CS = {bytes.data(), bytes.size()};
        ComPtr<ID3D12PipelineState> state;
        Check(device->CreateComputePipelineState(&desc, IID_PPV_ARGS(&state)));
        return state;
    };
    auto probe = pipeline("probe.cso"), cache = pipeline("cache.cso");
    auto buffer = [&](UINT64 byteSize, bool read = false) {
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = read ? D3D12_HEAP_TYPE_READBACK : D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC resource{};
        resource.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        resource.Width = byteSize;
        resource.Height = resource.DepthOrArraySize = resource.MipLevels = 1;
        resource.SampleDesc.Count = 1;
        resource.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        resource.Flags = read ? D3D12_RESOURCE_FLAG_NONE : D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        ComPtr<ID3D12Resource> outputBuffer;
        Check(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &resource,
                                              read ? D3D12_RESOURCE_STATE_COPY_DEST
                                                   : D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                              nullptr, IID_PPV_ARGS(&outputBuffer)));
        return outputBuffer;
    };
    auto samples = buffer(ProcStudio::NoiseSampleCache::CacheBytes);
    auto requests = buffer(ProcStudio::NoiseSampleCache::RequestBytes);
    auto result = buffer(256), read = buffer(256, true);
    auto barrier = [&](ID3D12Resource* resource, D3D12_RESOURCE_STATES src, D3D12_RESOURCE_STATES dst) {
        D3D12_RESOURCE_BARRIER transitionBarrier{};
        transitionBarrier.Transition = {resource, 0, src, dst};
        list->ResourceBarrier(1, &transitionBarrier);
    };
    auto uav = [&]() {
        D3D12_RESOURCE_BARRIER transitionBarrier{};
        transitionBarrier.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
        list->ResourceBarrier(1, &transitionBarrier);
    };
    list->SetComputeRootSignature(root.Get());
    const auto uavState = D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
               srvState = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    // Pass 0 clears the cache, samples misses and records requests.
    // Pass 1 runs the real tile fill, then reads the resulting page.
    for (UINT pass = 0; pass < 2; pass++)
    {
        list->SetPipelineState(cache.Get());
        list->SetComputeRootUnorderedAccessView(1, requests->GetGPUVirtualAddress());
        list->SetComputeRootUnorderedAccessView(2, samples->GetGPUVirtualAddress());
        UINT args[2] = {1 - pass, pass};
        list->SetComputeRoot32BitConstants(5, 2, args, 0);
        list->Dispatch(ProcStudio::NoiseSampleCache::BucketCount, 1, 1);
        uav();
        barrier(samples.Get(), uavState, srvState);
        list->SetPipelineState(probe.Get());
        list->SetComputeRootShaderResourceView(0, samples->GetGPUVirtualAddress());
        list->SetComputeRootUnorderedAccessView(3, result->GetGPUVirtualAddress());
        list->SetComputeRoot32BitConstant(4, pass, 0);
        list->Dispatch(1, 1, 1);
        uav();
        barrier(samples.Get(), srvState, uavState);
    }
    barrier(result.Get(), uavState, D3D12_RESOURCE_STATE_COPY_SOURCE);
    list->CopyResource(read.Get(), result.Get());
    Check(list->Close());
    ID3D12CommandList* cmd[] = {list.Get()};
    queue->ExecuteCommandLists(1, cmd);
    ComPtr<ID3D12Fence> fence;
    Check(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
    Check(queue->Signal(fence.Get(), 1));
    HANDLE done = CreateEvent(nullptr, FALSE, FALSE, nullptr);
    Check(fence->SetEventOnCompletion(1, done));
    if (WaitForSingleObject(done, 30000) != WAIT_OBJECT_0)
    {
        return 6;
    }
    CloseHandle(done);
    Check(device->GetDeviceRemovedReason());

    struct Row
    {
        float base, visible, secondary;
        unsigned code;
    };

    Row* rows = nullptr;
    Check(read->Map(0, nullptr, (void**)&rows));
    unsigned failures = 0;
    for (unsigned i = 0; i < 16; i++)
    {
        const auto& row = rows[i];
        printf("pass %u lane %u base %.6f visible %.6f secondary %.6f flag %u\n", i / 8, i % 8, row.base, row.visible,
               row.secondary, row.code);
        if (!(row.code & 1))
        {
            ++failures;
        }
    }
    read->Unmap(0, nullptr);
    printf("%u failures\n", failures);
    return failures != 0;
}
