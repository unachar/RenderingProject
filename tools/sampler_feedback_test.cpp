// Opt-in test only. In an x64 VS developer prompt (set INC to the project's
// NuGet Microsoft.Direct3D.D3D12 ...\build\native\include directory):
// dxc -T cs_6_5 -E main -Fo feedback.cso tools/sampler_feedback_test.hlsl
// cl /std:c++20 /EHsc /I"%INC%" /I"%INC%\d3dx12" tools/sampler_feedback_test.cpp d3d12.lib dxgi.lib
// sampler_feedback_test.exe [--warp]
// CPU-only companion: tools/sampler_feedback_requests_test.cpp
// This standalone test does not enable scene streaming or measure engine FPS/VRAM.
// The live material path still requires residency-aware filtering and eviction.
//
// Real 2D reserved material, two submissions. First pass samples only pinned
// mip 2. A successful decode maps and populates three standard tiles. Only
// then can pass two sample the known-resident detailed coordinates.
#define NOMINMAX
#include <windows.h>
#include <dxgi1_6.h>
#include <d3dx12.h>
#include <wrl/client.h>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <vector>
#include "../source/assets/d3d12samplerfeedback.h"

using Microsoft::WRL::ComPtr;
using namespace SamplerFeedback;

static void CheckResult(HRESULT status, int line)
{
    if (FAILED(status))
    {
        std::fprintf(stderr, "FAIL: line %d, HRESULT 0x%08x\n", line, unsigned(status));
        std::exit(1);
    }
}
#define Check(call) CheckResult((call), __LINE__)
#define Require(test) Check((test) ? S_OK : E_FAIL)

int main(int argc, char** argv)
{
    const bool warp = argc == 2 && std::strcmp(argv[1], "--warp") == 0;
    ComPtr<IDXGIFactory6> factory;
    Check(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
    ComPtr<IDXGIAdapter1> adapter;
    if (warp)
        Check(factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter)));
    else
        Check(factory->EnumAdapterByGpuPreference(0, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter)));
    DXGI_ADAPTER_DESC1 info{};
    Check(adapter->GetDesc1(&info));
    ComPtr<ID3D12Device8> device;
    if (FAILED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device))) ||
        !FeedbackMap::Supported(device.Get()))
    {
        std::printf("SKIP: %ls lacks SM 6.5 / tiled resources tier 2 / sampler feedback\n", info.Description);
        return 77;
    }

    ComPtr<ID3D12CommandQueue> queue;
    D3D12_COMMAND_QUEUE_DESC queueDesc{};
    Check(device->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(&queue)));
    ComPtr<ID3D12CommandAllocator> allocator;
    Check(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)));
    ComPtr<ID3D12GraphicsCommandList1> list;
    Check(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&list)));
    ComPtr<ID3D12Fence> fence;
    Check(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
    auto submit = [&](UINT64 serial) {
        Check(list->Close());
        ID3D12CommandList* work[] = {list.Get()};
        queue->ExecuteCommandLists(1, work);
        Check(queue->Signal(fence.Get(), serial));
        HANDLE event = CreateEvent(nullptr, FALSE, FALSE, nullptr);
        Require(event != nullptr);
        Check(fence->SetEventOnCompletion(serial, event));
        const DWORD result = WaitForSingleObject(event, 10000);
        CloseHandle(event);
        Require(result == WAIT_OBJECT_0);
        Check(device->GetDeviceRemovedReason());
    };

    constexpr UINT firstPinned = 2;
    auto desc = CD3DX12_RESOURCE_DESC::Tex2D(DXGI_FORMAT_R8G8B8A8_UNORM, 1024, 1024, 1, 11, 1, 0,
                                            D3D12_RESOURCE_FLAG_NONE, D3D12_TEXTURE_LAYOUT_64KB_UNDEFINED_SWIZZLE);
    ComPtr<ID3D12Resource> material;
    Check(device->CreateReservedResource(&desc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&material)));
    UINT total = 0, levels = 11;
    D3D12_PACKED_MIP_INFO packed{};
    D3D12_TILE_SHAPE shape{};
    D3D12_SUBRESOURCE_TILING tilings[11]{};
    device->GetResourceTiling(material.Get(), &total, &packed, &shape, &levels, 0, tilings);
    Require(packed.NumStandardMips > firstPinned && levels > firstPinned);
    Require(shape.WidthInTexels == 128 && shape.HeightInTexels == 128);
    auto allocatePages = [&](UINT count) {
        CD3DX12_HEAP_DESC heap(UINT64(count) * D3D12_TILED_RESOURCE_TILE_SIZE_IN_BYTES, D3D12_HEAP_TYPE_DEFAULT,
                               0, D3D12_HEAP_FLAG_ALLOW_ONLY_NON_RT_DS_TEXTURES);
        ComPtr<ID3D12Heap> memory;
        Check(device->CreateHeap(&heap, IID_PPV_ARGS(&memory)));
        return memory;
    };
    const UINT tailPages = total - tilings[firstPinned].StartTileIndexInOverallResource;
    auto pinned = allocatePages(tailPages);
    D3D12_TILED_RESOURCE_COORDINATE tailStart{0, 0, 0, firstPinned};
    D3D12_TILE_REGION_SIZE tailSize{tailPages};
    queue->UpdateTileMappings(material.Get(), 1, &tailStart, &tailSize, pinned.Get(), 1, nullptr, nullptr, &tailPages,
                              D3D12_TILE_MAPPING_FLAG_NONE);

    const auto heapType = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    const UINT stride = device->GetDescriptorHandleIncrementSize(heapType);
    auto descriptors = [&](UINT count, D3D12_DESCRIPTOR_HEAP_FLAGS flags) {
        D3D12_DESCRIPTOR_HEAP_DESC layout{heapType, count, flags};
        ComPtr<ID3D12DescriptorHeap> heap;
        Check(device->CreateDescriptorHeap(&layout, IID_PPV_ARGS(&heap)));
        return heap;
    };
    auto cpu = descriptors(1, D3D12_DESCRIPTOR_HEAP_FLAG_NONE);
    auto gpu = descriptors(2, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE);
    auto cpuUav = cpu->GetCPUDescriptorHandleForHeapStart();
    auto table = gpu->GetGPUDescriptorHandleForHeapStart();
    CD3DX12_GPU_DESCRIPTOR_HANDLE gpuUav(table, 1, stride);
    FeedbackMap feedback;
    Check(feedback.Initialize(device.Get(), material.Get(), firstPinned, cpuUav));
    auto srv = gpu->GetCPUDescriptorHandleForHeapStart();
    device->CreateShaderResourceView(material.Get(), nullptr, srv);
    device->CopyDescriptorsSimple(1, CD3DX12_CPU_DESCRIPTOR_HANDLE(srv, 1, stride), cpuUav, heapType);

    CD3DX12_DESCRIPTOR_RANGE ranges[2];
    ranges[0].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0);
    ranges[1].Init(D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0);
    CD3DX12_ROOT_PARAMETER params[3];
    params[0].InitAsDescriptorTable(2, ranges);
    params[1].InitAsUnorderedAccessView(1);
    params[2].InitAsConstants(1, 0);
    constexpr auto clamp = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    CD3DX12_STATIC_SAMPLER_DESC sampler(0, D3D12_FILTER_MIN_MAG_MIP_POINT, clamp, clamp, clamp);
    CD3DX12_ROOT_SIGNATURE_DESC rootDesc(3, params, 1, &sampler);
    ComPtr<ID3DBlob> blob;
    Check(D3D12SerializeRootSignature(&rootDesc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, nullptr));
    ComPtr<ID3D12RootSignature> root;
    Check(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root)));
    std::ifstream file("feedback.cso", std::ios::binary);
    std::vector<char> bytes((std::istreambuf_iterator<char>(file)), {});
    Require(!bytes.empty());
    D3D12_COMPUTE_PIPELINE_STATE_DESC cs{};
    cs.pRootSignature = root.Get();
    cs.CS = {bytes.data(), bytes.size()};
    ComPtr<ID3D12PipelineState> pipeline;
    Check(device->CreateComputePipelineState(&cs, IID_PPV_ARGS(&pipeline)));

    auto buffer = [&](UINT size, D3D12_HEAP_TYPE type, D3D12_RESOURCE_STATES state) {
        auto flags = type == D3D12_HEAP_TYPE_DEFAULT ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_NONE;
        CD3DX12_HEAP_PROPERTIES properties(type);
        auto bufferDesc = CD3DX12_RESOURCE_DESC::Buffer(size, flags);
        ComPtr<ID3D12Resource> resource;
        Check(device->CreateCommittedResource(&properties, D3D12_HEAP_FLAG_NONE, &bufferDesc, state, nullptr,
                                              IID_PPV_ARGS(&resource)));
        return resource;
    };
    constexpr UINT sampleBytes = 3 * sizeof(UINT);
    auto samples = buffer(sampleBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON);
    auto readback = buffer(sampleBytes, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
    auto upload = buffer(256 * 256 * 4, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
    auto fill = [&](UINT width, uint8_t value) {
        void* data = nullptr;
        D3D12_RANGE empty{};
        Check(upload->Map(0, &empty, &data));
        std::memset(data, value, width * width * 4);
        upload->Unmap(0, nullptr);
    };
    auto copy = [&](Tile tile, UINT size) {
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout{0, {desc.Format, size, size, 1, size * 4}};
        CD3DX12_TEXTURE_COPY_LOCATION source(upload.Get(), layout), dest(material.Get(), tile.mip);
        list->CopyTextureRegion(&dest, tile.x * size, tile.y * size, 0, &source, nullptr);
    };
    auto transition = [&](ID3D12Resource* resource, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
        auto barrier = CD3DX12_RESOURCE_BARRIER::Transition(resource, before, after);
        list->ResourceBarrier(1, &barrier);
    };
    auto run = [&](UINT pass, std::array<UINT, 3> expected) {
        transition(samples.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        transition(material.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        ID3D12DescriptorHeap* heaps[] = {gpu.Get()};
        list->SetDescriptorHeaps(1, heaps);
        list->SetPipelineState(pipeline.Get());
        list->SetComputeRootSignature(root.Get());
        list->SetComputeRootDescriptorTable(0, table);
        list->SetComputeRootUnorderedAccessView(1, samples->GetGPUVirtualAddress());
        list->SetComputeRoot32BitConstant(2, pass, 0);
        feedback.Clear(list.Get(), gpuUav, cpuUav);
        list->Dispatch(1, 1, 1);
        feedback.Decode(list.Get());
        transition(samples.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
        list->CopyBufferRegion(readback.Get(), 0, samples.Get(), 0, sampleBytes);
        transition(material.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
        submit(pass + 1);
        void* data = nullptr;
        Check(readback->Map(0, nullptr, &data));
        Require(std::memcmp(data, expected.data(), sampleBytes) == 0);
        D3D12_RANGE empty{};
        readback->Unmap(0, &empty);
    };

    fill(256, 32);
    copy({firstPinned, 0, 0}, 256);
    run(0, {32, 32, 32});
    std::array<Tile, 4> requested{};
    size_t count = 0;
    Require(feedback.Collect(fence.Get(), 2, requested, count) == E_PENDING);
    Check(feedback.Collect(fence.Get(), 1, requested, count));
    Require(count == 3);
    Require((requested[0] == Tile{1, 0, 1} && requested[1] == Tile{1, 3, 3} && requested[2] == Tile{0, 1, 2}));

    Check(allocator->Reset());
    Check(list->Reset(allocator.Get(), nullptr));
    fill(128, 192);
    auto pages = allocatePages(UINT(count));
    const UINT one = 1;
    for (UINT i = 0; i < count; ++i)
    {
        const auto tile = requested[i];
        D3D12_TILED_RESOURCE_COORDINATE address{tile.x, tile.y, 0, tile.mip};
        D3D12_TILE_REGION_SIZE region{one};
        queue->UpdateTileMappings(material.Get(), 1, &address, &region, pages.Get(), 1, nullptr, &i, &one,
                                  D3D12_TILE_MAPPING_FLAG_NONE);
        copy(tile, 128);
    }
    run(1, {192, 192, 32});
    auto resident = [&](Tile t) { return t == requested[0] || t == requested[1] || t == requested[2]; };
    std::array<Tile, 4> next{};
    Check(feedback.Collect(fence.Get(), 2, next, count, resident));
    Require(count == 0);
    std::printf("PASS: %ls, %u pinned + 3 requested tiles; sample bytes 32/32/32 -> 192/192/32\n",
                info.Description, tailPages);
}
