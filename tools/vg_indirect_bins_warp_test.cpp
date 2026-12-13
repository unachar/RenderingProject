// Standalone D3D12 WARP fixture. Run via test_vg_indirect_bins.py.
#define NOMINMAX
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <vector>
using Microsoft::WRL::ComPtr;

#define CHECK(call) do { const HRESULT status = (call); if (FAILED(status)) { \
    std::fprintf(stderr, "line %d failed: %08x\n", __LINE__, static_cast<unsigned>(status)); std::exit(1); \
} } while (0)
#define REQUIRE(value) do { if (!(value)) { \
    std::fprintf(stderr, "line %d: %s\n", __LINE__, #value); std::exit(2); \
} } while (0)

struct Record
{
    UINT Instance, Cluster, Material, Flags;
    auto operator<=>(const Record&) const = default;
};
static_assert(sizeof(Record) == 16);

int main()
{
    ComPtr<IDXGIFactory4> factory;
    CHECK(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
    ComPtr<IDXGIAdapter> adapter;
    CHECK(factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter)));
    ComPtr<ID3D12Device> device;
    CHECK(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)));
    D3D12_ROOT_PARAMETER params[8]{};
    for (UINT i = 0; i < 2; ++i) {
        params[i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
        params[i].Descriptor.ShaderRegister = i;
    }
    for (UINT i = 0; i < 4; ++i) {
        params[i + 2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
        params[i + 2].Descriptor.ShaderRegister = i;
    }
    params[6].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[6].Constants.Num32BitValues = 4;
    params[7].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
    params[7].Descriptor.ShaderRegister = 2;
    D3D12_ROOT_SIGNATURE_DESC rootDesc{8, params};
    ComPtr<ID3DBlob> serialized;
    CHECK(D3D12SerializeRootSignature(&rootDesc, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, nullptr));
    ComPtr<ID3D12RootSignature> root;
    CHECK(device->CreateRootSignature(0, serialized->GetBufferPointer(), serialized->GetBufferSize(),
                                      IID_PPV_ARGS(&root)));
    auto pso = [&](const char* file) {
        std::ifstream stream(file, std::ios::binary);
        const std::vector<char> bytes((std::istreambuf_iterator<char>(stream)), {});
        D3D12_COMPUTE_PIPELINE_STATE_DESC desc{};
        desc.pRootSignature = root.Get();
        desc.CS = {bytes.data(), bytes.size()};
        ComPtr<ID3D12PipelineState> pipeline;
        CHECK(device->CreateComputePipelineState(&desc, IID_PPV_ARGS(&pipeline)));
        return pipeline;
    };
    auto reset = pso("Reset.cso"), resetIndirect = pso("ResetIndirect.cso"), count = pso("Count.cso"),
         prefix = pso("Prefix.cso"), scatter = pso("Scatter.cso");
    D3D12_INDIRECT_ARGUMENT_DESC arg{D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH};
    D3D12_COMMAND_SIGNATURE_DESC signatureDesc{sizeof(D3D12_DISPATCH_ARGUMENTS), 1, &arg};
    ComPtr<ID3D12CommandSignature> signature;
    CHECK(device->CreateCommandSignature(&signatureDesc, nullptr, IID_PPV_ARGS(&signature)));

    constexpr UINT capacity = 256, exactBins = 4, materials = 6, binCount = exactBins + 1;
    constexpr std::array<UINT, 9> events{0, 1, 63, 64, 65, 231, capacity, capacity + 13, UINT_MAX};
    auto buffer = [&](UINT64 size, D3D12_HEAP_TYPE heapType) {
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = heapType;
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        desc.Width = size;
        desc.Height = desc.DepthOrArraySize = desc.MipLevels = desc.SampleDesc.Count = 1;
        desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        const bool uav = heapType == D3D12_HEAP_TYPE_DEFAULT;
        desc.Flags = uav ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_NONE;
        auto starting = uav ? D3D12_RESOURCE_STATE_UNORDERED_ACCESS : heapType == D3D12_HEAP_TYPE_UPLOAD
                                                                               ? D3D12_RESOURCE_STATE_GENERIC_READ
                                                                               : D3D12_RESOURCE_STATE_COPY_DEST;
        ComPtr<ID3D12Resource> result;
        CHECK(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, starting, nullptr,
                                              IID_PPV_ARGS(&result)));
        return result;
    };
    constexpr auto def = D3D12_HEAP_TYPE_DEFAULT, upload = D3D12_HEAP_TYPE_UPLOAD;
    std::vector<Record> records;
    for (UINT i = 0; i < capacity; ++i)
        records.push_back({i / 5, i, i % 31 < 17 ? 2u : i % 8u, i * 7u});
    auto input = buffer(records.size() * sizeof(Record), upload);
    void* mapped = nullptr;
    CHECK(input->Map(0, nullptr, &mapped));
    std::memcpy(mapped, records.data(), records.size() * sizeof(Record));
    input->Unmap(0, nullptr);
    constexpr UINT counterStride = 256, phaseBytes = counterStride * events.size();
    auto inputCounters = buffer(phaseBytes, upload);
    CHECK(inputCounters->Map(0, nullptr, &mapped));
    for (UINT i = 0; i < events.size(); ++i) {
        auto ptr = static_cast<UINT*>(mapped) + i * (counterStride / 4);
        ptr[0] = 0xbad00u; // Distinct from the live count at byte 4.
        ptr[1] = events[i];
    }
    inputCounters->Unmap(0, nullptr);

    constexpr UINT binsBytes = binCount * 16, statsBytes = 8 * 4, commandsBytes = binCount * 20;
    constexpr UINT recordBytes = capacity * sizeof(Record), dispatchBytes = sizeof(D3D12_DISPATCH_ARGUMENTS);
    constexpr UINT readStride = binsBytes + statsBytes + commandsBytes + recordBytes + dispatchBytes;
    auto bins = buffer(binsBytes, def), stats = buffer(statsBytes, def), commands = buffer(commandsBytes, def),
         sorted = buffer(recordBytes, def), args = buffer(dispatchBytes, def),
         out = buffer((2 * events.size() + 1) * readStride, D3D12_HEAP_TYPE_READBACK);

    D3D12_COMMAND_QUEUE_DESC queueDesc{};
    ComPtr<ID3D12CommandQueue> queue;
    CHECK(device->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(&queue)));
    ComPtr<ID3D12CommandAllocator> allocator;
    CHECK(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)));
    ComPtr<ID3D12GraphicsCommandList> list;
    CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&list)));
    list->SetComputeRootSignature(root.Get());
    list->SetComputeRootShaderResourceView(0, input->GetGPUVirtualAddress());
    list->SetComputeRootShaderResourceView(7, inputCounters->GetGPUVirtualAddress());
    list->SetComputeRootUnorderedAccessView(2, bins->GetGPUVirtualAddress());
    list->SetComputeRootUnorderedAccessView(3, sorted->GetGPUVirtualAddress());
    list->SetComputeRootUnorderedAccessView(5, stats->GetGPUVirtualAddress());
    constexpr auto ua = D3D12_RESOURCE_STATE_UNORDERED_ACCESS, ia = D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT,
                   cs = D3D12_RESOURCE_STATE_COPY_SOURCE;
    auto transition = [&](ID3D12Resource* resource, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to) {
        D3D12_RESOURCE_BARRIER bar{};
        bar.Transition = {resource, 0, from, to};
        list->ResourceBarrier(1, &bar);
    };
    auto uav = [&]() {
        D3D12_RESOURCE_BARRIER bar{};
        bar.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
        list->ResourceBarrier(1, &bar);
    };
    auto copy = [&](ID3D12Resource* from, UINT offset, UINT bytes, D3D12_RESOURCE_STATES state) {
        transition(from, state, cs);
        list->CopyBufferRegion(out.Get(), offset, from, 0, bytes);
        transition(from, cs, state);
    };
    bool argsInitialized = false;
    for (UINT i = 0; i < events.size(); ++i)
    {
        list->SetComputeRootShaderResourceView(1, inputCounters->GetGPUVirtualAddress() + i * counterStride);
        const UINT constants[]{capacity, exactBins, materials, 0};
        list->SetComputeRoot32BitConstants(6, 4, constants, 0);
        for (UINT mode = 0; mode < 2; ++mode)
        {
            if (mode && argsInitialized) transition(args.Get(), ia, ua);
            list->SetComputeRootUnorderedAccessView(4, (mode ? args : commands)->GetGPUVirtualAddress());
            list->SetPipelineState((mode ? resetIndirect : reset).Get());
            list->Dispatch(1, 1, 1);
            if (mode) {
                transition(args.Get(), ua, ia);
                argsInitialized = true;
            }
            uav();
            list->SetComputeRootUnorderedAccessView(4, commands->GetGPUVirtualAddress());
            auto dispatch = [&](ID3D12PipelineState* pipeline) {
                list->SetPipelineState(pipeline);
                if (mode) list->ExecuteIndirect(signature.Get(), 1, args.Get(), 0, nullptr, 0);
                else list->Dispatch((capacity + 63) / 64, 1, 1);
                uav();
            };
            dispatch(count.Get());
            list->SetPipelineState(prefix.Get());
            list->Dispatch(1, 1, 1);
            uav();
            dispatch(scatter.Get());
            UINT offset = (2*i + mode) * readStride;
            copy(bins.Get(), offset, binsBytes, ua);
            copy(stats.Get(), offset += binsBytes, statsBytes, ua);
            copy(commands.Get(), offset += statsBytes, commandsBytes, ua);
            copy(sorted.Get(), offset += commandsBytes, recordBytes, ua);
            if (mode) copy(args.Get(), offset + recordBytes, dispatchBytes, ia);
        }
    }
    // Maximum shader dispatch geometry only; no need to allocate 4M input records.
    const UINT limit[]{4000000, exactBins, materials, 0};
    list->SetComputeRoot32BitConstants(6, 4, limit, 0);
    transition(args.Get(), ia, ua);
    list->SetComputeRootUnorderedAccessView(4, args->GetGPUVirtualAddress());
    list->SetPipelineState(resetIndirect.Get());
    list->Dispatch(1, 1, 1);
    copy(args.Get(), 2 * events.size() * readStride, dispatchBytes, ua);
    CHECK(list->Close());
    ID3D12CommandList* lists[]{list.Get()};
    queue->ExecuteCommandLists(1, lists);
    ComPtr<ID3D12Fence> fence;
    CHECK(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
    CHECK(queue->Signal(fence.Get(), 1));
    HANDLE done = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    CHECK(fence->SetEventOnCompletion(1, done));
    REQUIRE(WaitForSingleObject(done, 30000) == WAIT_OBJECT_0);
    CloseHandle(done);
    CHECK(device->GetDeviceRemovedReason());

    CHECK(out->Map(0, nullptr, &mapped));
    const auto* data = static_cast<char*>(mapped);
    for (UINT i = 0; i < events.size(); ++i)
    {
        auto* legacy = data + (2*i) * readStride;
        auto* current = legacy + readStride;
        const UINT n = std::min(events[i], capacity);
        const auto* s = reinterpret_cast<const UINT*>(current + binsBytes);
        REQUIRE(s[1] == n && s[4] == events[i] - n && s[6] == 0);
        REQUIRE(!std::memcmp(legacy, current, binsBytes + statsBytes));
        REQUIRE(!std::memcmp(legacy + binsBytes + statsBytes, current + binsBytes + statsBytes, s[0] * 20));
        auto active = [&](const char* ptr) {
            const auto* currentRecords = reinterpret_cast<const Record*>(ptr + binsBytes + statsBytes + commandsBytes);
            std::vector<Record> copyOfOutput(currentRecords, currentRecords + n);
            std::sort(copyOfOutput.begin(), copyOfOutput.end());
            return copyOfOutput;
        };
        auto expected = std::vector<Record>(records.begin(), records.begin() + n);
        std::sort(expected.begin(), expected.end());
        REQUIRE(active(legacy) == expected && active(current) == expected);
        const auto* a = reinterpret_cast<const UINT*>(current + readStride - dispatchBytes);
        REQUIRE(a[0] == (n + 63) / 64 && a[1] == 1 && a[2] == 1);
    }
    const auto* limitResult = reinterpret_cast<const UINT*>(data + 2 * events.size() * readStride);
    REQUIRE(limitResult[0] == 62500 && limitResult[1] == 1 && limitResult[2] == 1);
    out->Unmap(0, nullptr);
    std::puts("PASS: WARP real VG Reset/Count/Prefix/Scatter, direct vs ExecuteIndirect, zero/overflow and re-use");
}
