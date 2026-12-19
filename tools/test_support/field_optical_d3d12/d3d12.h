#pragma once

// Minimal SDK-shaped types for the optical upload CPU recording test only.
// This is not a native D3D12 SDK, runtime, or shared engine dependency.
#include <cstdint>

using UINT = unsigned;
using UINT16 = std::uint16_t;
using UINT64 = std::uint64_t;
using HRESULT = int;
#define FAILED(value) ((value) < 0)
#define IID_PPV_ARGS(ptr) 0, reinterpret_cast<void**>(ptr)

enum DXGI_FORMAT { DXGI_FORMAT_UNKNOWN, DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R16_FLOAT };
struct DXGI_SAMPLE_DESC { UINT Count, Quality; };
enum D3D12_COMMAND_LIST_TYPE { D3D12_COMMAND_LIST_TYPE_DIRECT, D3D12_COMMAND_LIST_TYPE_COMPUTE };
enum D3D12_HEAP_TYPE { D3D12_HEAP_TYPE_DEFAULT, D3D12_HEAP_TYPE_UPLOAD, D3D12_HEAP_TYPE_READBACK };
enum D3D12_RESOURCE_DIMENSION {
    D3D12_RESOURCE_DIMENSION_UNKNOWN, D3D12_RESOURCE_DIMENSION_BUFFER, D3D12_RESOURCE_DIMENSION_TEXTURE2D,
    D3D12_RESOURCE_DIMENSION_TEXTURE3D
};
enum D3D12_TEXTURE_LAYOUT { D3D12_TEXTURE_LAYOUT_UNKNOWN, D3D12_TEXTURE_LAYOUT_ROW_MAJOR };
enum D3D12_RESOURCE_FLAGS { D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE = 8 };
enum D3D12_RESOURCE_STATES {
    D3D12_RESOURCE_STATE_COMMON = 0, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE = 64,
    D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE = 128, D3D12_RESOURCE_STATE_COPY_DEST = 1024
};
enum D3D12_RESOURCE_BARRIER_TYPE { D3D12_RESOURCE_BARRIER_TYPE_TRANSITION };
enum D3D12_RESOURCE_BARRIER_FLAGS { D3D12_RESOURCE_BARRIER_FLAG_NONE };
enum D3D12_HEAP_FLAGS { D3D12_HEAP_FLAG_NONE };
enum D3D12_TEXTURE_COPY_TYPE { D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT };
constexpr UINT D3D12_TEXTURE_DATA_PITCH_ALIGNMENT = 256;
constexpr UINT D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT = 512;
constexpr UINT D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES = 0xffffffffu;

struct D3D12_RESOURCE_DESC {
    D3D12_RESOURCE_DIMENSION Dimension;
    UINT64 Alignment;
    UINT64 Width;
    UINT Height;
    UINT16 DepthOrArraySize, MipLevels;
    DXGI_FORMAT Format;
    DXGI_SAMPLE_DESC SampleDesc;
    D3D12_TEXTURE_LAYOUT Layout;
    D3D12_RESOURCE_FLAGS Flags;
};
struct D3D12_HEAP_PROPERTIES { D3D12_HEAP_TYPE Type; };
struct D3D12_SUBRESOURCE_FOOTPRINT { DXGI_FORMAT Format; UINT Width, Height, Depth, RowPitch; };
struct D3D12_PLACED_SUBRESOURCE_FOOTPRINT { UINT64 Offset; D3D12_SUBRESOURCE_FOOTPRINT Footprint; };

struct ID3D12Device {
    virtual HRESULT GetDeviceRemovedReason() = 0;
    virtual void GetCopyableFootprints(const D3D12_RESOURCE_DESC*, UINT, UINT, UINT64,
                                      D3D12_PLACED_SUBRESOURCE_FOOTPRINT*, UINT*, UINT64*, UINT64*) = 0;
    virtual unsigned long Release() = 0;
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
    D3D12_HEAP_TYPE heap = D3D12_HEAP_TYPE_DEFAULT;
    bool heapFailure = false;
    D3D12_RESOURCE_DESC GetDesc() { return desc; }
    HRESULT GetHeapProperties(D3D12_HEAP_PROPERTIES* out, D3D12_HEAP_FLAGS*) {
        out->Type = heap;
        return heapFailure ? -1 : 0;
    }
};
struct D3D12_RESOURCE_TRANSITION_BARRIER {
    ID3D12Resource* pResource;
    UINT Subresource;
    D3D12_RESOURCE_STATES StateBefore, StateAfter;
};
struct D3D12_RESOURCE_BARRIER {
    D3D12_RESOURCE_BARRIER_TYPE Type;
    D3D12_RESOURCE_BARRIER_FLAGS Flags;
    D3D12_RESOURCE_TRANSITION_BARRIER Transition;
};
struct D3D12_TEXTURE_COPY_LOCATION {
    ID3D12Resource* pResource;
    D3D12_TEXTURE_COPY_TYPE Type;
    union { D3D12_PLACED_SUBRESOURCE_FOOTPRINT PlacedFootprint; UINT SubresourceIndex; };
};
struct D3D12_BOX {};
struct ID3D12GraphicsCommandList : ID3D12DeviceChild {
    D3D12_COMMAND_LIST_TYPE type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    D3D12_COMMAND_LIST_TYPE GetType() { return type; }
    virtual void ResourceBarrier(UINT, const D3D12_RESOURCE_BARRIER*) = 0;
    virtual void CopyTextureRegion(const D3D12_TEXTURE_COPY_LOCATION*, UINT, UINT, UINT,
                                   const D3D12_TEXTURE_COPY_LOCATION*, const D3D12_BOX*) = 0;
};
