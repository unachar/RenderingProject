#pragma once

// Minimal shape of the Windows API for command-recording assertions on Linux.
// This is not a driver, and must never be included by the engine build.
#include <cstdint>
#include <cstddef>

using UINT = unsigned int;
using UINT64 = std::uint64_t;
using UINT16 = std::uint16_t;
using SIZE_T = std::size_t;
using LONG = long;
using HRESULT = int;
using BOOL = int;
using D3D12_GPU_VIRTUAL_ADDRESS = UINT64;
#define FALSE 0
#define FAILED(value) ((value) < 0)
#define IID_PPV_ARGS(ptr) 0, reinterpret_cast<void**>(ptr)
inline constexpr UINT D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING = 5768;
inline constexpr UINT D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT = 256;
inline constexpr UINT D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES = ~0u;
inline constexpr UINT D3D12_COLOR_WRITE_ENABLE_ALL = 15u;
inline constexpr UINT D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION = 16384u;

enum DXGI_FORMAT {DXGI_FORMAT_UNKNOWN,DXGI_FORMAT_R8G8B8A8_UNORM,DXGI_FORMAT_R16G16B16A16_FLOAT,
                  DXGI_FORMAT_R32_FLOAT,DXGI_FORMAT_R32_TYPELESS,DXGI_FORMAT_D32_FLOAT};
struct DXGI_SAMPLE_DESC {UINT Count=1,Quality=0;};
enum D3D12_RESOURCE_DIMENSION {D3D12_RESOURCE_DIMENSION_BUFFER,D3D12_RESOURCE_DIMENSION_TEXTURE2D};
enum D3D12_RESOURCE_FLAGS {D3D12_RESOURCE_FLAG_NONE=0,D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET=1,
                           D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL=2,D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE=8};
enum D3D12_RESOURCE_STATES {D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,D3D12_RESOURCE_STATE_RENDER_TARGET,
                            D3D12_RESOURCE_STATE_DEPTH_WRITE};
enum D3D12_RESOURCE_BARRIER_TYPE {D3D12_RESOURCE_BARRIER_TYPE_TRANSITION};
enum D3D12_RESOURCE_BARRIER_FLAGS {D3D12_RESOURCE_BARRIER_FLAG_NONE};
enum D3D12_HEAP_TYPE {D3D12_HEAP_TYPE_DEFAULT,D3D12_HEAP_TYPE_UPLOAD};
enum D3D12_DESCRIPTOR_HEAP_TYPE {D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER};
enum D3D12_DESCRIPTOR_HEAP_FLAGS {D3D12_DESCRIPTOR_HEAP_FLAG_NONE,D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
enum D3D12_SRV_DIMENSION {D3D12_SRV_DIMENSION_BUFFER,D3D12_SRV_DIMENSION_TEXTURE2D};
enum D3D12_BUFFER_SRV_FLAGS {D3D12_BUFFER_SRV_FLAG_NONE,D3D12_BUFFER_SRV_FLAG_RAW};
enum D3D12_RTV_DIMENSION {D3D12_RTV_DIMENSION_TEXTURE2D,D3D12_RTV_DIMENSION_TEXTURE2DARRAY};
enum D3D12_DSV_DIMENSION {D3D12_DSV_DIMENSION_TEXTURE2D,D3D12_DSV_DIMENSION_TEXTURE2DARRAY};
enum D3D12_DSV_FLAGS {D3D12_DSV_FLAG_NONE,D3D12_DSV_FLAG_READ_ONLY_DEPTH};
enum D3D12_FILL_MODE {D3D12_FILL_MODE_SOLID,D3D12_FILL_MODE_WIREFRAME};
enum D3D12_CULL_MODE {D3D12_CULL_MODE_NONE,D3D12_CULL_MODE_BACK};
enum D3D12_DEPTH_WRITE_MASK {D3D12_DEPTH_WRITE_MASK_ZERO,D3D12_DEPTH_WRITE_MASK_ALL};
enum D3D12_COMPARISON_FUNC {D3D12_COMPARISON_FUNC_GREATER,D3D12_COMPARISON_FUNC_GREATER_EQUAL};
enum D3D12_PRIMITIVE_TOPOLOGY_TYPE {D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE,D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE};
enum D3D_PRIMITIVE_TOPOLOGY {D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST};
enum D3D12_COMMAND_LIST_TYPE {D3D12_COMMAND_LIST_TYPE_DIRECT,D3D12_COMMAND_LIST_TYPE_COMPUTE};
struct D3D12_VIEWPORT {float TopLeftX,TopLeftY,Width,Height,MinDepth,MaxDepth;};
struct D3D12_RECT {LONG left,top,right,bottom;};
struct D3D12_CPU_DESCRIPTOR_HANDLE {SIZE_T ptr;};
struct D3D12_GPU_DESCRIPTOR_HANDLE {UINT64 ptr;};
struct D3D12_DESCRIPTOR_HEAP_DESC {D3D12_DESCRIPTOR_HEAP_TYPE Type;UINT NumDescriptors;D3D12_DESCRIPTOR_HEAP_FLAGS Flags;};
struct D3D12_RESOURCE_DESC {
    D3D12_RESOURCE_DIMENSION Dimension; UINT64 Width; UINT Height; UINT16 DepthOrArraySize,MipLevels;
    DXGI_FORMAT Format; DXGI_SAMPLE_DESC SampleDesc; D3D12_RESOURCE_FLAGS Flags;
};
struct D3D12_SHADER_RESOURCE_VIEW_DESC {
    DXGI_FORMAT Format; D3D12_SRV_DIMENSION ViewDimension; UINT Shader4ComponentMapping;
    struct {UINT64 FirstElement; UINT NumElements,StructureByteStride; D3D12_BUFFER_SRV_FLAGS Flags;} Buffer;
};
struct D3D12_RENDER_TARGET_VIEW_DESC { DXGI_FORMAT Format; D3D12_RTV_DIMENSION ViewDimension;
                                       struct {UINT MipSlice,PlaneSlice;} Texture2D; };
struct D3D12_DEPTH_STENCIL_VIEW_DESC { DXGI_FORMAT Format; D3D12_DSV_DIMENSION ViewDimension; D3D12_DSV_FLAGS Flags;
                                       struct {UINT MipSlice;} Texture2D; };
struct D3D12_HEAP_PROPERTIES { D3D12_HEAP_TYPE Type; };
struct ID3D12Device {
    UINT increment=32;
    HRESULT health=0;
    HRESULT GetDeviceRemovedReason() {return health;}
    UINT GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE) {return increment;}
    unsigned long Release() {return 1;}
};
struct ID3D12DeviceChild {
    ID3D12Device* device=nullptr;
    HRESULT GetDevice(int,void** out) {*out=device; return device?0:-1;}
};
struct ID3D12Resource:ID3D12DeviceChild {
    D3D12_RESOURCE_DESC desc{};
    D3D12_HEAP_TYPE type=D3D12_HEAP_TYPE_DEFAULT;
    D3D12_GPU_VIRTUAL_ADDRESS base=0;
    D3D12_RESOURCE_DESC GetDesc() {return desc;}
    HRESULT GetHeapProperties(D3D12_HEAP_PROPERTIES* p,void*) {p->Type=type; return 0;}
    D3D12_GPU_VIRTUAL_ADDRESS GetGPUVirtualAddress() {return base;}
};
struct ID3D12DescriptorHeap:ID3D12DeviceChild {
    D3D12_DESCRIPTOR_HEAP_DESC desc{};
    D3D12_GPU_DESCRIPTOR_HANDLE start{0x1000};
    D3D12_DESCRIPTOR_HEAP_DESC GetDesc() {return desc;}
    D3D12_GPU_DESCRIPTOR_HANDLE GetGPUDescriptorHandleForHeapStart() {return start;}
};
struct ID3D12PipelineState:ID3D12DeviceChild {};
struct ID3D12RootSignature:ID3D12DeviceChild {};
struct D3D12_GRAPHICS_PIPELINE_STATE_DESC {
    ID3D12RootSignature* pRootSignature=nullptr;
    struct {UINT NumElements=0;} InputLayout;
    struct {UINT NumEntries=0,NumStrides=0;} StreamOutput;
    struct {D3D12_FILL_MODE FillMode;D3D12_CULL_MODE CullMode;BOOL DepthClipEnable;} RasterizerState;
    struct {BOOL DepthEnable; D3D12_DEPTH_WRITE_MASK DepthWriteMask;D3D12_COMPARISON_FUNC DepthFunc;BOOL StencilEnable;}
        DepthStencilState;
    struct {
        BOOL AlphaToCoverageEnable,IndependentBlendEnable;
        struct {BOOL BlendEnable,LogicOpEnable;UINT RenderTargetWriteMask;} RenderTarget[8];
    } BlendState;
    UINT SampleMask;
    D3D12_PRIMITIVE_TOPOLOGY_TYPE PrimitiveTopologyType;
    UINT NumRenderTargets;
    DXGI_FORMAT RTVFormats[8],DSVFormat;
    DXGI_SAMPLE_DESC SampleDesc;
};
struct D3D12_RESOURCE_BARRIER {
    D3D12_RESOURCE_BARRIER_TYPE Type;
    D3D12_RESOURCE_BARRIER_FLAGS Flags;
    struct {ID3D12Resource* pResource; UINT Subresource; D3D12_RESOURCE_STATES StateBefore,StateAfter;} Transition;
};
struct ID3D12GraphicsCommandList:ID3D12DeviceChild {
    D3D12_COMMAND_LIST_TYPE type=D3D12_COMMAND_LIST_TYPE_DIRECT;
    D3D12_COMMAND_LIST_TYPE GetType() {return type;}
    virtual void ResourceBarrier(UINT,const D3D12_RESOURCE_BARRIER*)=0;
    virtual void SetPipelineState(ID3D12PipelineState*)=0;
    virtual void SetGraphicsRootSignature(ID3D12RootSignature*)=0;
    virtual void SetDescriptorHeaps(UINT,ID3D12DescriptorHeap* const*)=0;
    virtual void SetGraphicsRootConstantBufferView(UINT,D3D12_GPU_VIRTUAL_ADDRESS)=0;
    virtual void SetGraphicsRootDescriptorTable(UINT,D3D12_GPU_DESCRIPTOR_HANDLE)=0;
    virtual void RSSetViewports(UINT,const D3D12_VIEWPORT*)=0;
    virtual void RSSetScissorRects(UINT,const D3D12_RECT*)=0;
    virtual void OMSetRenderTargets(UINT,const D3D12_CPU_DESCRIPTOR_HANDLE*,BOOL,const D3D12_CPU_DESCRIPTOR_HANDLE*)=0;
    virtual void IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY)=0;
    virtual void DrawInstanced(UINT,UINT,UINT,UINT)=0;
};
