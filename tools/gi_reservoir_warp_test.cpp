// D3D12 software fixture for the guard slices in test_gi_reservoir_validity.py.
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <vector>
using Microsoft::WRL::ComPtr;

#define CHECK(call) do { HRESULT hr = (call); if (FAILED(hr)) { \
    std::fprintf(stderr, "line %d failed: %08x\n", __LINE__, static_cast<unsigned>(hr)); std::exit(1); \
} } while (0)

int main()
{
    ComPtr<IDXGIFactory4> factory;
    CHECK(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
    ComPtr<IDXGIAdapter> adapter;
    CHECK(factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter)));
    ComPtr<ID3D12Device> device;
    CHECK(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)));
    D3D12_ROOT_PARAMETER parameters[2]{};
    parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    parameters[1].Constants.Num32BitValues = 1;
    D3D12_ROOT_SIGNATURE_DESC rootDesc{2, parameters};
    ComPtr<ID3DBlob> signature;
    CHECK(D3D12SerializeRootSignature(&rootDesc, D3D_ROOT_SIGNATURE_VERSION_1, &signature, nullptr));
    ComPtr<ID3D12RootSignature> root;
    CHECK(device->CreateRootSignature(0, signature->GetBufferPointer(), signature->GetBufferSize(),
                                      IID_PPV_ARGS(&root)));
    std::ifstream file("probe.cso", std::ios::binary);
    const std::vector<char> bytes((std::istreambuf_iterator<char>(file)), {});
    D3D12_COMPUTE_PIPELINE_STATE_DESC pipelineDesc{};
    pipelineDesc.pRootSignature = root.Get();
    pipelineDesc.CS = {bytes.data(), bytes.size()};
    ComPtr<ID3D12PipelineState> pipeline;
    CHECK(device->CreateComputePipelineState(&pipelineDesc, IID_PPV_ARGS(&pipeline)));
    struct Case
    {
        const char* Name;
        int MWord;
        int Marker;
        unsigned Value;
    };
    constexpr Case cases[] = {
        {"visible full", -1, 17, 1}, {"inactive full", 5, 16, 0}, {"visible even parity", -1, 17, 1},
        {"odd width hole", 13, 16, 0}, {"dispatch padding", -1, -1, 0}, {"disabled reservoir", -1, 16, 0},
        {"absent reservoir size", -1, 16, 0}, {"NaN motion", -1, -1, 0}, {"infinite motion", -1, -1, 0},
        {"invalid history", -1, -1, 0}, {"odd width temporal hole", -1, -1, 0},
        {"offscreen motion", -1, -1, 0}, {"valid previous UV", -1, 18, 1},
    };
    constexpr UINT kStride = 256;
    constexpr UINT count = sizeof(cases) / sizeof(cases[0]);
    auto buffer = [&](bool read) {
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = read ? D3D12_HEAP_TYPE_READBACK : D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        desc.Width = kStride * count;
        desc.Height = desc.DepthOrArraySize = desc.MipLevels = desc.SampleDesc.Count = 1;
        desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        desc.Flags = read ? D3D12_RESOURCE_FLAG_NONE : D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        ComPtr<ID3D12Resource> out;
        CHECK(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
              read ? D3D12_RESOURCE_STATE_COPY_DEST : D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr,
              IID_PPV_ARGS(&out)));
        return out;
    };
    auto out = buffer(false), read = buffer(true);
    ComPtr<ID3D12CommandQueue> queue;
    D3D12_COMMAND_QUEUE_DESC queueDesc{};
    CHECK(device->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(&queue)));
    ComPtr<ID3D12CommandAllocator> allocator;
    CHECK(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)));
    ComPtr<ID3D12GraphicsCommandList> list;
    CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), pipeline.Get(),
                                    IID_PPV_ARGS(&list)));
    list->SetComputeRootSignature(root.Get());
    for (UINT i = 0; i < count; ++i)
    {
        list->SetComputeRootUnorderedAccessView(0, out->GetGPUVirtualAddress() + kStride * i);
        list->SetComputeRoot32BitConstant(1, i, 0);
        list->Dispatch(1, 1, 1);
    }
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Transition = {out.Get(), 0, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE};
    list->ResourceBarrier(1, &barrier);
    list->CopyResource(read.Get(), out.Get());
    CHECK(list->Close());
    ID3D12CommandList* lists[] = {list.Get()};
    queue->ExecuteCommandLists(1, lists);
    ComPtr<ID3D12Fence> fence;
    CHECK(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
    CHECK(queue->Signal(fence.Get(), 1));
    HANDLE done = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    CHECK(fence->SetEventOnCompletion(1, done));
    if (WaitForSingleObject(done, 30000) != WAIT_OBJECT_0)
        return 1;
    CloseHandle(done);
    CHECK(device->GetDeviceRemovedReason());
    unsigned* words = nullptr;
    CHECK(read->Map(0, nullptr, reinterpret_cast<void**>(&words)));
    unsigned failures = 0;
    for (UINT i = 0; i < count; ++i)
    {
        for (int j = 0; j < 20; ++j)
        {
            const auto& test = cases[i];
            unsigned expected = j == test.MWord ? 0u : j == test.Marker ? test.Value : 0x3c003c00u;
            if (test.Marker == 17 && j == 16)
                expected = 0;
            const unsigned actual = words[i * (kStride / 4) + j];
            if (actual != expected)
            {
                std::fprintf(stderr, "%s at word %d: expected %08x, actual %08x\n",
                             test.Name, j, expected, actual);
                ++failures;
            }
        }
    }
    read->Unmap(0, nullptr);
    if (failures) return 1;
    std::puts("PASS: WARP stale M, checkerboard/parity, live data, dispatch padding, finite previous UV");
}
