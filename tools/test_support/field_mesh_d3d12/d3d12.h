#pragma once

// Minimal command-list recording surface for the CPU contract test only.
// Never use this as a Windows SDK replacement in the engine build.
#include <cstdint>

using UINT = unsigned int;
using UINT64 = std::uint64_t;
using HRESULT = int;
#define FAILED(value) ((value) < 0)
#define IID_PPV_ARGS(ptr) 0, reinterpret_cast<void**>(ptr)

enum D3D12_COMMAND_LIST_TYPE { D3D12_COMMAND_LIST_TYPE_DIRECT, D3D12_COMMAND_LIST_TYPE_COMPUTE };
enum D3D12_DESCRIPTOR_HEAP_TYPE { D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER };
enum D3D12_DESCRIPTOR_HEAP_FLAGS { D3D12_DESCRIPTOR_HEAP_FLAG_NONE, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE };
enum D3D12_HEAP_TYPE { D3D12_HEAP_TYPE_DEFAULT, D3D12_HEAP_TYPE_UPLOAD, D3D12_HEAP_TYPE_READBACK };
enum D3D12_RESOURCE_DIMENSION { D3D12_RESOURCE_DIMENSION_BUFFER, D3D12_RESOURCE_DIMENSION_TEXTURE2D };
enum D3D12_RESOURCE_FLAGS {
    D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS = 4, D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE = 8
};
enum D3D12_RESOURCE_STATES {
    D3D12_RESOURCE_STATE_COMMON = 0, D3D12_RESOURCE_STATE_UNORDERED_ACCESS = 8,
    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE = 64, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE = 128,
    D3D12_RESOURCE_STATE_COPY_DEST = 1024, D3D12_RESOURCE_STATE_COPY_SOURCE = 2048,
    D3D12_RESOURCE_STATE_GENERIC_READ = 2755
};
enum D3D12_RESOURCE_BARRIER_TYPE { D3D12_RESOURCE_BARRIER_TYPE_TRANSITION, D3D12_RESOURCE_BARRIER_TYPE_UAV };
enum D3D12_RESOURCE_BARRIER_FLAGS { D3D12_RESOURCE_BARRIER_FLAG_NONE };
constexpr UINT D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES = 0xffffffffu;
struct D3D12_GPU_DESCRIPTOR_HANDLE { UINT64 ptr; };
struct D3D12_DESCRIPTOR_HEAP_DESC {
    D3D12_DESCRIPTOR_HEAP_TYPE Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    UINT NumDescriptors = 16;
    D3D12_DESCRIPTOR_HEAP_FLAGS Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
};
struct D3D12_RESOURCE_DESC {
    D3D12_RESOURCE_DIMENSION Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    UINT64 Width = 0;
    D3D12_RESOURCE_FLAGS Flags = D3D12_RESOURCE_FLAG_NONE;
};
struct D3D12_HEAP_PROPERTIES { D3D12_HEAP_TYPE Type = D3D12_HEAP_TYPE_DEFAULT; };
struct ID3D12Device {
    HRESULT health = 0;
    unsigned releases = 0;
    UINT increment = 32;
    HRESULT GetDeviceRemovedReason() { return health; }
    UINT GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE) { return increment; }
    unsigned long Release() { ++releases; return 1; }
};
struct ID3D12DeviceChild {
    ID3D12Device* device = nullptr;
    HRESULT GetDevice(int, void** out) {
        *out = device;
        return device ? 0 : -1;
    }
};
struct ID3D12Resource : ID3D12DeviceChild {
    D3D12_RESOURCE_DESC desc{};
    D3D12_HEAP_TYPE type = D3D12_HEAP_TYPE_DEFAULT;
    bool heapFailure = false;
    D3D12_RESOURCE_DESC GetDesc() { return desc; }
    HRESULT GetHeapProperties(D3D12_HEAP_PROPERTIES* out, void*) {
        out->Type = type;
        return heapFailure ? -1 : 0;
    }
};
struct ID3D12DescriptorHeap : ID3D12DeviceChild {
    D3D12_DESCRIPTOR_HEAP_DESC desc{};
    D3D12_GPU_DESCRIPTOR_HANDLE start{0x1000};
    D3D12_DESCRIPTOR_HEAP_DESC GetDesc() { return desc; }
    D3D12_GPU_DESCRIPTOR_HANDLE GetGPUDescriptorHandleForHeapStart() { return start; }
};
struct ID3D12RootSignature { unsigned family = 0; };
struct ID3D12PipelineState { unsigned pass = 0; };
struct D3D12_RESOURCE_TRANSITION_BARRIER {
    ID3D12Resource* pResource; UINT Subresource; D3D12_RESOURCE_STATES StateBefore, StateAfter;
};
struct D3D12_RESOURCE_UAV_BARRIER { ID3D12Resource* pResource; };
struct D3D12_RESOURCE_BARRIER {
    D3D12_RESOURCE_BARRIER_TYPE Type;
    D3D12_RESOURCE_BARRIER_FLAGS Flags;
    union { D3D12_RESOURCE_TRANSITION_BARRIER Transition; D3D12_RESOURCE_UAV_BARRIER UAV; };
};
struct ID3D12GraphicsCommandList : ID3D12DeviceChild {
    D3D12_COMMAND_LIST_TYPE type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    D3D12_COMMAND_LIST_TYPE GetType() { return type; }
    virtual void ResourceBarrier(UINT, const D3D12_RESOURCE_BARRIER*) = 0;
    virtual void CopyBufferRegion(ID3D12Resource*, UINT64, ID3D12Resource*, UINT64, UINT64) = 0;
    virtual void SetComputeRootSignature(ID3D12RootSignature*) = 0;
    virtual void SetPipelineState(ID3D12PipelineState*) = 0;
    virtual void SetComputeRoot32BitConstants(UINT, UINT, const void*, UINT) = 0;
    virtual void SetComputeRootDescriptorTable(UINT, D3D12_GPU_DESCRIPTOR_HANDLE) = 0;
    virtual void Dispatch(UINT, UINT, UINT) = 0;
};
