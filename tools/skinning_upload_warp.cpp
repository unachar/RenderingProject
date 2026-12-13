// Standalone D3D12 WARP parity for the production skinning_cs kernel. Run via test_skinning_upload.py.
#define NOMINMAX
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include "skinning_upload_policy.inl"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>
#include <vector>
using Microsoft::WRL::ComPtr;

#define CHECK(call) do { const HRESULT hr = (call); if (FAILED(hr)) { \
    std::fprintf(stderr, "line %d: HRESULT %08x\n", __LINE__, static_cast<unsigned>(hr)); std::exit(1); } } while(0)
#define REQUIRE(value) do { if (!(value)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #value); std::exit(2); } } while(0)

struct Matrix { float Data[16]; };
struct InputVertex
{
    float Position[3], Normal[3], UV[2], Color[4];
    int Indices[4];
    float Weights[4];
    int DeformType, Padding[3];
    float Sdef[12];
};
struct OutputVertex { float Position[3], Normal[3], UV[2], Color[4]; };
static_assert(sizeof(InputVertex) == 144 && sizeof(OutputVertex) == 48 && sizeof(Matrix) == 64);

constexpr UINT kFrames = 3;
constexpr UINT kLimit = 2096;

static D3D12_RESOURCE_DESC Desc(UINT64 bytes, D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_NONE)
{
    return {D3D12_RESOURCE_DIMENSION_BUFFER, 0, bytes, 1, 1, 1, DXGI_FORMAT_UNKNOWN, {1, 0},
            D3D12_TEXTURE_LAYOUT_ROW_MAJOR, flags};
}

struct Fixture
{
    ComPtr<ID3D12Device> Device;
    ComPtr<ID3D12RootSignature> Root;
    ComPtr<ID3D12PipelineState> PSO;
    ComPtr<ID3D12CommandQueue> Queue;
    ComPtr<ID3D12Fence> Fence;
    UINT64 Serial = 0;

    Fixture()
    {
        ComPtr<IDXGIFactory4> factory;
        CHECK(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
        ComPtr<IDXGIAdapter> adapter;
        CHECK(factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter)));
        CHECK(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&Device)));
        const D3D12_COMMAND_QUEUE_DESC queue{};
        CHECK(Device->CreateCommandQueue(&queue, IID_PPV_ARGS(&Queue)));
        CHECK(Device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&Fence)));
        D3D12_DESCRIPTOR_RANGE ranges[] = {{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0},
                                         {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 1},
                                         {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0}};
        D3D12_ROOT_PARAMETER params[3]{};
        for (UINT i = 0; i < 3; ++i)
        {
            params[i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            params[i].DescriptorTable = {1, ranges + i};
        }
        const D3D12_ROOT_SIGNATURE_DESC signature{3, params};
        ComPtr<ID3DBlob> encoded;
        CHECK(D3D12SerializeRootSignature(&signature, D3D_ROOT_SIGNATURE_VERSION_1, &encoded, nullptr));
        CHECK(Device->CreateRootSignature(0, encoded->GetBufferPointer(), encoded->GetBufferSize(), IID_PPV_ARGS(&Root)));
        std::ifstream file("skinning.cso", std::ios::binary);
        const std::vector<char> bytecode((std::istreambuf_iterator<char>(file)), {});
        D3D12_COMPUTE_PIPELINE_STATE_DESC pso{Root.Get(), {bytecode.data(), bytecode.size()}};
        CHECK(Device->CreateComputePipelineState(&pso, IID_PPV_ARGS(&PSO)));
    }

    ComPtr<ID3D12Resource> Buffer(UINT64 bytes, D3D12_HEAP_TYPE heap, D3D12_RESOURCE_STATES state,
                                  D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_NONE)
    {
        const D3D12_HEAP_PROPERTIES props{heap, D3D12_CPU_PAGE_PROPERTY_UNKNOWN, D3D12_MEMORY_POOL_UNKNOWN, 1, 1};
        const auto desc = Desc(bytes, flags);
        ComPtr<ID3D12Resource> resource;
        CHECK(Device->CreateCommittedResource(&props, D3D12_HEAP_FLAG_NONE, &desc, state, nullptr,
                                               IID_PPV_ARGS(&resource)));
        return resource;
    }

    ComPtr<ID3D12Resource> Upload(const void* bytes, size_t size)
    {
        auto resource = Buffer(size, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
        void* map;
        const D3D12_RANGE none{0, 0};
        CHECK(resource->Map(0, &none, &map));
        std::memcpy(map, bytes, size);
        resource->Unmap(0, nullptr);
        return resource;
    }

    std::vector<OutputVertex> Run(ID3D12Resource* input, UINT vertices,
                                  const std::array<ComPtr<ID3D12Resource>, kFrames>& bones, UINT count, UINT frame)
    {
        REQUIRE(bones[frame]->GetDesc().Width == count * sizeof(Matrix));
        auto output = Buffer(vertices * sizeof(OutputVertex), D3D12_HEAP_TYPE_DEFAULT,
                             D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        auto read = Buffer(vertices * sizeof(OutputVertex), D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
        const D3D12_DESCRIPTOR_HEAP_DESC desc{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, kFrames + 2,
                                              D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
        ComPtr<ID3D12DescriptorHeap> heap;
        CHECK(Device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&heap)));
        const UINT step = Device->GetDescriptorHandleIncrementSize(desc.Type);
        const auto cpu = [&](UINT offset) {
            return D3D12_CPU_DESCRIPTOR_HANDLE{heap->GetCPUDescriptorHandleForHeapStart().ptr + step * offset};
        };
        const auto gpu = [&](UINT offset) {
            return D3D12_GPU_DESCRIPTOR_HANDLE{heap->GetGPUDescriptorHandleForHeapStart().ptr + step * offset};
        };
        const auto srv = [&](ID3D12Resource* resource, UINT elements, UINT stride, UINT offset) {
            D3D12_SHADER_RESOURCE_VIEW_DESC view{};
            view.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
            view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            view.Buffer.NumElements = elements;
            view.Buffer.StructureByteStride = stride;
            Device->CreateShaderResourceView(resource, &view, cpu(offset));
        };
        srv(input, vertices, sizeof(InputVertex), 0);
        for (UINT i = 0; i < kFrames; ++i)
            srv(bones[i].Get(), count, sizeof(Matrix), 1 + i);
        D3D12_UNORDERED_ACCESS_VIEW_DESC uav{};
        uav.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
        uav.Buffer.NumElements = vertices;
        uav.Buffer.StructureByteStride = sizeof(OutputVertex);
        Device->CreateUnorderedAccessView(output.Get(), nullptr, &uav, cpu(1 + kFrames));
        ComPtr<ID3D12CommandAllocator> allocator;
        CHECK(Device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)));
        ComPtr<ID3D12GraphicsCommandList> commands;
        CHECK(Device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), PSO.Get(),
                                        IID_PPV_ARGS(&commands)));
        commands->SetComputeRootSignature(Root.Get());
        ID3D12DescriptorHeap* heaps[] = {heap.Get()};
        commands->SetDescriptorHeaps(1, heaps);
        commands->SetComputeRootDescriptorTable(0, gpu(0));
        commands->SetComputeRootDescriptorTable(1, gpu(1 + frame));
        commands->SetComputeRootDescriptorTable(2, gpu(1 + kFrames));
        commands->Dispatch(1, 1, 1);
        D3D12_RESOURCE_BARRIER transition{};
        transition.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        transition.Transition = {output.Get(), 0, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                 D3D12_RESOURCE_STATE_COPY_SOURCE};
        commands->ResourceBarrier(1, &transition);
        commands->CopyResource(read.Get(), output.Get());
        CHECK(commands->Close());
        ID3D12CommandList* lists[] = {commands.Get()};
        Queue->ExecuteCommandLists(1, lists);
        CHECK(Queue->Signal(Fence.Get(), ++Serial));
        HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        REQUIRE(event);
        CHECK(Fence->SetEventOnCompletion(Serial, event));
        REQUIRE(WaitForSingleObject(event, 10000) == WAIT_OBJECT_0);
        CloseHandle(event);

        std::vector<OutputVertex> result(vertices);
        const D3D12_RANGE range{0, result.size() * sizeof(OutputVertex)}, none{0, 0};
        void* map;
        CHECK(read->Map(0, &range, &map));
        std::memcpy(result.data(), map, range.End);
        read->Unmap(0, &none);
        return result;
    }

    void Compare(UINT skeleton, bool extra, UINT expected)
    {
        const UINT count = AnimationSkinning::UploadMatrixCount(skeleton, extra, kLimit);
        REQUIRE(count == expected);
        const UINT last = extra ? kLimit - 1 : skeleton > 0 ? (std::min)(skeleton, kLimit) - 1 : 0;
        const InputVertex unit{{1, 2, 3}, {0, 1, 0}, {.125f, .25f}, {0, 1, 2, 3},
                               {0, static_cast<int>(last), -1, 4096}, {.25f, .75f, 1, 1}, 0};
        std::array vertices{unit, unit, unit, unit};
        vertices[1].DeformType = 3; // SDEF path.
        vertices[2].Weights[0] = std::numeric_limits<float>::quiet_NaN();
        vertices[2].Weights[1] = 0; // Leaves only out-of-range weights.
        vertices[3].Indices[0] = static_cast<int>((std::min)(skeleton, kLimit) - 2);
        if (skeleton < 2) vertices[3].Indices[0] = -1;

        auto input = Upload(vertices.data(), sizeof(vertices));
        std::array<ComPtr<ID3D12Resource>, kFrames> legacy, compact;
        const Matrix identity{{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}};
        for (UINT frame = 0; frame < kFrames; ++frame)
        {
            std::vector<Matrix> pose(kLimit, identity);
            pose[0].Data[3] = static_cast<float>(frame + 2);
            pose[last].Data[7] = static_cast<float>(frame + 3);
            if (skeleton >= 2)
                pose[(std::min)(skeleton, kLimit) - 2].Data[0] = 1.5f; // LBS fallback.
            legacy[frame] = Upload(pose.data(), kLimit * sizeof(Matrix));
            compact[frame] = Upload(pose.data(), count * sizeof(Matrix));
            REQUIRE(legacy[frame]->GetGPUVirtualAddress() != compact[frame]->GetGPUVirtualAddress());
        }
        for (UINT frame = 0; frame < kFrames; ++frame)
        {
            const auto a = Run(input.Get(), static_cast<UINT>(vertices.size()), legacy, kLimit, frame);
            const auto b = Run(input.Get(), static_cast<UINT>(vertices.size()), compact, count, frame);
            REQUIRE(std::memcmp(a.data(), b.data(), a.size() * sizeof(OutputVertex)) == 0);
            REQUIRE(b[0].Position[0] != 0 && b[0].Position[1] > 2 && b[2].Position[1] == 2);
        }
    }
};

int main()
{
    Fixture t;
    t.Compare(84, false, 84);
    t.Compare(1, false, 1);
    t.Compare(0, false, kLimit);
    t.Compare(kLimit, false, kLimit);
    t.Compare(4096, false, kLimit);
    t.Compare(95, true, kLimit);
    const auto before = Desc(kLimit * sizeof(Matrix)), after = Desc(84 * sizeof(Matrix));
    const auto a = t.Device->GetResourceAllocationInfo(0, 1, &before);
    const auto b = t.Device->GetResourceAllocationInfo(0, 1, &after);
    REQUIRE(a.SizeInBytes > b.SizeInBytes);
    std::printf("PASS: 6 palettes x 3 frame slots, actual Skinning CS bit exact; allocation info %llu -> %llu bytes/slot\n",
                static_cast<unsigned long long>(a.SizeInBytes), static_cast<unsigned long long>(b.SizeInBytes));
}

