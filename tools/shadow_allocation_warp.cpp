// Fault injection around the production shadow allocation/light selection; real WARP descriptors.
#define NOMINMAX
#include <windows.h>
#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <dxgi1_4.h>
#include <d3dx12.h>
#include <wrl/client.h>
#include <DirectXMath.h>
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <optional>
#include <type_traits>
#include <vector>
#include "d3d12bufferstate.h"

using namespace DirectX;
using Microsoft::WRL::ComPtr;
using std::max;
using std::min;
using std::move;
using std::pair;
using std::vector;

void Check(HRESULT hr)
{
    if (FAILED(hr))
    {
        printf("Unexpected WARP HRESULT: 0x%08x\n", unsigned(hr));
        exit(2);
    }
}

enum class Failure
{
    None,
    DepthAllocation,
    DescriptorHeap,
    ConstantBuffer
};

struct TestDevice
{
    ComPtr<ID3D12Device> device;
    Failure fault = Failure::None;
    UINT depthAttempts = 0;

    HRESULT CreateCommittedResource(const D3D12_HEAP_PROPERTIES* props, D3D12_HEAP_FLAGS flags,
                                    const D3D12_RESOURCE_DESC* desc, D3D12_RESOURCE_STATES state,
                                    const D3D12_CLEAR_VALUE* clear, REFIID id, void** output)
    {
        const bool texture = desc->Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        depthAttempts += texture ? 1u : 0u;
        if ((texture && fault == Failure::DepthAllocation) || (!texture && fault == Failure::ConstantBuffer))
        {
            return E_OUTOFMEMORY;
        }
        return device->CreateCommittedResource(props, flags, desc, state, clear, id, output);
    }

    HRESULT CreateDescriptorHeap(const D3D12_DESCRIPTOR_HEAP_DESC* desc, REFIID id, void** output)
    {
        return fault == Failure::DescriptorHeap && desc->Type == D3D12_DESCRIPTOR_HEAP_TYPE_DSV
                   ? E_OUTOFMEMORY
                   : device->CreateDescriptorHeap(desc, id, output);
    }

    UINT GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE type)
    {
        return device->GetDescriptorHandleIncrementSize(type);
    }

    void CreateDepthStencilView(ID3D12Resource* resource, const D3D12_DEPTH_STENCIL_VIEW_DESC* desc,
                                D3D12_CPU_DESCRIPTOR_HANDLE target)
    {
        device->CreateDepthStencilView(resource, desc, target);
    }

    void CreateShaderResourceView(ID3D12Resource* resource, const D3D12_SHADER_RESOURCE_VIEW_DESC* desc,
                                  D3D12_CPU_DESCRIPTOR_HANDLE target)
    {
        device->CreateShaderResourceView(resource, desc, target);
    }
} fakeDevice;

auto* m_Device = &fakeDevice;
ComPtr<ID3D12DescriptorHeap> m_DsvHeap, m_CbvHeap;
ComPtr<ID3D12Resource> m_ShadowDepthBuffer, m_ShadowConstantBuffer;
void* m_pShadowCbvDataBegin = nullptr;
D3D12_VIEWPORT m_ShadowViewport{};
D3D12_RECT m_ShadowScissorRect{};
UINT m_CbvIncrementSize;
UINT m_TransientCbSlot;

struct RendererState
{
    static constexpr UINT g_kMAX_SHADOW_LIGHTS = 8;
    static constexpr UINT g_kMAX_VIRTUAL_SHADOW_LEVELS = 4;
    static constexpr UINT g_kVIRTUAL_SHADOW_PAGE_SIZE = 128;
    static constexpr UINT g_kVIRTUAL_SHADOW_PAGES_PER_DIMENSION = 16;
    static constexpr UINT g_kSHADOW_MAP_SIZE = 2048;
    static constexpr UINT g_kSHADOW_CB_ALIGNED_SIZE = 256;
    static constexpr UINT g_kSHADOW_CB_SLOT_COUNT = 2;
    static constexpr UINT g_kSHADOW_SRV_INDEX = 0;
    static constexpr UINT g_kLOW_DEPTH_READ_DSV_INDEX = 11;
    static inline UINT m_ShadowMapSize = 2048;

    static UINT GetShadowMapSize()
    {
        return m_ShadowMapSize;
    }
};

using RenderConstants = RendererState;

class RenderTargets : public RendererState
{
  public:
    static bool CreateShadowDepthBuffer(UINT layers, UINT resolution);
    static bool ConfigureShadowDepthBuffer(UINT layers, UINT resolution);

    static ID3D12Resource* GetShadowDepthResource()
    {
        return m_ShadowDepthBuffer.Get();
    }
};

namespace GraphicsDevice
{
    bool canIdle = true;
    UINT waitCalls = 0;

    bool WaitForGpuIdle()
    {
        ++waitCalls;
        return canIdle;
    }
}

namespace Debug
{
    void Log(const char*) {}
}

void WriteGraphicsLog(const char*, ...) {}

using EntityID = unsigned;
constexpr EntityID g_kINVALID_ENTITY = 0;
enum class LightType
{
    Directional,
    Point,
    Spot,
    Capsule
};
enum class LightRenderMode
{
    Physical
};
enum class ShadowMapMethod
{
    ShadowMap,
    VirtualShadowMap
};

struct LightComponent
{
    LightType Type = LightType::Point;
    LightRenderMode RenderMode = LightRenderMode::Physical;
    bool CastShadow = true;
    float Range = 100;

    bool IsActiveForCamera(EntityID) const
    {
        return true;
    }
};

struct TransformComponent
{
    XMFLOAT3 Position = {};
};

struct RuntimeLightState
{
    LightComponent Component{};
    XMFLOAT3 Position{};
    bool HasLight = false;
};

std::array<LightComponent, 9> lights{};
std::array<TransformComponent, 9> transforms{};
std::vector<EntityID> activeLights;
RuntimeLightState g_CachedDirectionalLight, g_CachedAnyLight, g_CachedShadowLight;
XMMATRIX g_ShadowLightViewProjections[8], g_VirtualShadowViewProjections[4];
XMFLOAT4 g_ShadowMapParams[8], g_VirtualShadowParams[4], g_VirtualShadowPageOrigins[4];
EntityID g_ShadowLightEntities[8], g_VirtualShadowLightEntity;
UINT g_ShadowLightCount, g_ShadowRenderPassCount, g_VirtualShadowLevelCount, g_CurrentShadowPassIndex;
uint32_t g_VirtualShadowResidencyRows[4][16];
float g_DirectionalShadowMode = 0;
uint64_t g_FrameSerial = 0;
bool g_LightCacheValid = false;

struct CachePage
{
    bool Valid = false, StaticValid = false;
};

CachePage g_VirtualShadowPageCache[4][16][16];

namespace RendererSettings
{
    ShadowMapMethod method = ShadowMapMethod::ShadowMap;
    UINT budget = 6;

    ShadowMapMethod GetShadowMapMethod()
    {
        return method;
    }

    UINT GetShadowLightBudget()
    {
        return budget;
    }

    UINT GetShadowCascadeCount()
    {
        return 2;
    }

    UINT GetVirtualClipmapLevels()
    {
        return 3;
    }
}

namespace GpuMemoryBudget
{
    struct
    {
        bool Enabled = true;
        UINT ShadowResolution = 1024;
    } Options;

    bool UnderPressure()
    {
        return true;
    }
}

namespace Raytracing
{
    bool needsRaster = true;

    bool NeedsRasterShadowMaps()
    {
        return needsRaster;
    }
}

namespace RenderCulling
{
    struct
    {
        UINT ShadowMapsSkipped;
    } stats;

    void BeginFrame(uint64_t) {}

    float LightWeight(const XMFLOAT3& position, float, bool)
    {
        return position.y >= 0 ? 1.0f : 0.0f;
    }

    auto& MutableStats()
    {
        return stats;
    }
}

namespace MaterialBindings
{
    void BeginFrame() {}
}

namespace InstancingSystem
{
    void BeginFrame() {}
}

namespace Camera
{
    EntityID GetCameraEntity()
    {
        return g_kINVALID_ENTITY;
    }
}

namespace World
{
    template <class...> const auto& GetView()
    {
        return activeLights;
    }
}

namespace ComponentManager
{
    template <class T> const T& GetComponentUnchecked(EntityID entity)
    {
        if constexpr (std::is_same_v<T, LightComponent>)
        {
            return lights.at(entity);
        }
        else
        {
            static_assert(std::is_same_v<T, TransformComponent>);
            return transforms.at(entity);
        }
    }
}

bool IsShadowReferenceDrawEnabled()
{
    return false;
}

XMFLOAT3 GetActiveCameraPosition()
{
    return {};
}

float LightInfluenceRadius(const LightComponent& light)
{
    return light.Range;
}

struct ShadowFocusBounds
{
    XMVECTOR Center;
    float Radius;
};

void BuildShadowFocusBounds(XMVECTOR& center, float& radius)
{
    center = XMVectorZero();
    radius = 1;
}

void BuildShadowViewProjection(const RuntimeLightState&, const ShadowFocusBounds&, bool, XMMATRIX& mat,
                               XMFLOAT4& params)
{
    mat = XMMatrixIdentity();
    params.x = 1.0f / RenderConstants::GetShadowMapSize();
}

void BuildVirtualDirectionalShadowViewProjection(const RuntimeLightState&, UINT level, XMMATRIX& mat, XMFLOAT4& params)
{
    const UINT actualLevel = level >= 4 ? level - 4 : level;
    mat = XMMatrixIdentity();
    params.x = 1.0f / RenderConstants::GetShadowMapSize();
    g_VirtualShadowPageOrigins[actualLevel].x = static_cast<float>(level);
}

struct LightingResources : RendererState
{
    static void BeginFrame();
};

#include "shadow_production.inl"

UINT failures = 0;

void Expect(bool ok, const char* message)
{
    if (!ok)
    {
        printf("FAIL: %s\n", message);
        ++failures;
    }
}

void Reset()
{
    m_ShadowDepthBuffer.Reset();
    m_ShadowConstantBuffer.Reset();
    m_DsvHeap.Reset();
    m_pShadowCbvDataBegin = nullptr;
    fakeDevice.fault = Failure::None;
    fakeDevice.depthAttempts = 0;
    GraphicsDevice::canIdle = true;
    GraphicsDevice::waitCalls = 0;
    RenderConstants::m_ShadowMapSize = 2048;
    RendererSettings::method = ShadowMapMethod::ShadowMap;
    m_ShadowViewport = {};
    m_ShadowScissorRect = {};
    g_DirectionalShadowMode = 0.0f;
    memset(g_VirtualShadowPageCache, 0, sizeof(g_VirtualShadowPageCache));
}

void ValidateDsvSlices(ID3D12Resource* resource, UINT layers)
{
    auto& device = fakeDevice.device;
    D3D12_COMMAND_QUEUE_DESC queueDesc{};
    ComPtr<ID3D12CommandQueue> queue;
    Check(device->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(&queue)));
    ComPtr<ID3D12CommandAllocator> allocator;
    Check(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)));
    ComPtr<ID3D12GraphicsCommandList> list;
    Check(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&list)));
    D3D12_RESOURCE_BARRIER transition = CD3DX12_RESOURCE_BARRIER::Transition(
        resource, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_DEPTH_WRITE);
    list->ResourceBarrier(1, &transition);
    const UINT increment = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_DSV);
    for (UINT layer = 0; layer < layers; ++layer)
    {
        const CD3DX12_CPU_DESCRIPTOR_HANDLE view(m_DsvHeap->GetCPUDescriptorHandleForHeapStart(), layer + 1, increment);
        list->ClearDepthStencilView(view, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);
    }
    std::swap(transition.Transition.StateBefore, transition.Transition.StateAfter);
    list->ResourceBarrier(1, &transition);
    Check(list->Close());
    ID3D12CommandList* lists[] = {list.Get()};
    queue->ExecuteCommandLists(1, lists);
    ComPtr<ID3D12Fence> fence;
    Check(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
    Check(queue->Signal(fence.Get(), 1));
    Check(fence->SetEventOnCompletion(1, nullptr));
}

void TestCommittedTargets(ID3D12Resource* old, UINT expectedLayers, UINT expectedSize, UINT referencedLayers)
{
    auto* current = RenderTargets::GetShadowDepthResource();
    Expect(current != nullptr, "shadow texture should remain available");
    if (current)
    {
        Expect(!old || current == old, "failed reconfiguration must keep prior allocation");
        const auto description = current->GetDesc();
        Expect(description.DepthOrArraySize == expectedLayers && description.Width == expectedSize,
               "actual allocation layout");
        Expect(g_ShadowLightCount <= description.DepthOrArraySize, "no generated nonresident array slices");
        ValidateDsvSlices(current, (min)(g_ShadowLightCount, static_cast<UINT>(description.DepthOrArraySize)));
    }
    Expect(g_ShadowLightCount == referencedLayers, "valid earlier maps retained with only excess maps dropped");
    Expect(FindShadowLightIndex(1) == 0, "highest-priority directional map stays first");
    for (UINT i = 0; i < (min)(g_ShadowLightCount, expectedLayers); i++)
    {
        Expect(g_ShadowMapParams[i].x == 1.f / expectedSize, "projection constants reflect actual texture resolution");
    }
}

int main()
{
    ComPtr<ID3D12Debug> debug;
    Check(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)));
    debug->EnableDebugLayer();
    ComPtr<IDXGIFactory4> factory;
    Check(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
    ComPtr<IDXGIAdapter> warp;
    Check(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp)));
    Check(D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&fakeDevice.device)));
    D3D12_DESCRIPTOR_HEAP_DESC views{};
    views.NumDescriptors = 1;
    views.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    Check(fakeDevice.device->CreateDescriptorHeap(&views, IID_PPV_ARGS(&m_CbvHeap)));
    m_CbvIncrementSize = fakeDevice.device->GetDescriptorHandleIncrementSize(views.Type);

    activeLights = {5, 3, 2, 4, 1};
    lights[1].Type = LightType::Directional;
    for (auto id : activeLights)
    {
        transforms[id].Position.x = static_cast<float>(id);
    }
    // A zero-weight spot must not affect the layer estimate or consume a retained map.
    transforms[2].Position.y = -1;

    for (Failure stage : {Failure::DescriptorHeap, Failure::ConstantBuffer})
    {
        Reset();
        fakeDevice.fault = stage;
        Expect(!RenderTargets::CreateShadowDepthBuffer(2, 1024), "injected initial allocation failure");
        Expect(!m_ShadowDepthBuffer && !m_ShadowConstantBuffer && !m_pShadowCbvDataBegin && !m_DsvHeap,
               "failed initialization publishes no texture or view heap");
        Expect(RenderConstants::GetShadowMapSize() == 2048, "failed initialization does not change resolution");
    }

    for (bool waitFailure : {false, true})
    {
        Reset();
        Expect(RenderTargets::CreateShadowDepthBuffer(2, 1024), "initial two-layer conventional array");
        auto* prior = RenderTargets::GetShadowDepthResource();
        GraphicsDevice::canIdle = !waitFailure;
        fakeDevice.fault = Failure::DepthAllocation;
        LightingResources::BeginFrame();
        TestCommittedTargets(prior, 2, 1024, 2);
        Expect(FindShadowLightIndex(3) < 0, "lights without layers publish no shadow index");
        Expect(g_VirtualShadowLevelCount == 2 && g_DirectionalShadowMode == 2.0f, "valid cascade prefix retained");
        Expect(fakeDevice.depthAttempts == (waitFailure ? 1u : 2u), "failed wait never allocates");
        GraphicsDevice::canIdle = true;
        fakeDevice.fault = Failure::None;
        LightingResources::BeginFrame();
        TestCommittedTargets(nullptr, 5, 1024, 5);
        Expect(FindShadowLightIndex(3) == 2 && FindShadowLightIndex(2) < 0, "recovery preserves priority/cull");
    }

    Reset();
    Expect(RenderTargets::CreateShadowDepthBuffer(2, 1024), "small atlas before VSM toggle");
    auto* prior = RenderTargets::GetShadowDepthResource();
    RendererSettings::method = ShadowMapMethod::VirtualShadowMap;
    fakeDevice.fault = Failure::DepthAllocation;
    LightingResources::BeginFrame();
    TestCommittedTargets(prior, 2, 1024, 2);
    Expect(g_DirectionalShadowMode == 2.0f && g_VirtualShadowPageOrigins[0].x == 4.0f,
           "1024 fallback must use conventional cascade projection, never virtual tiles");
    fakeDevice.fault = Failure::None;
    LightingResources::BeginFrame();
    TestCommittedTargets(nullptr, 6, 2048, 6);
    Expect(g_DirectionalShadowMode == 1.0f && g_VirtualShadowLevelCount == 3, "VSM recovers at 2048");

    Reset();
    Expect(RenderTargets::CreateShadowDepthBuffer(2, 2048), "small depth array with compatible VSM dimensions");
    prior = RenderTargets::GetShadowDepthResource();
    RendererSettings::method = ShadowMapMethod::VirtualShadowMap;
    g_VirtualShadowPageCache[0][0][0] = {true, true};
    fakeDevice.fault = Failure::DepthAllocation;
    LightingResources::BeginFrame();
    TestCommittedTargets(prior, 2, 2048, 2);
    Expect(g_DirectionalShadowMode == 1.0f && g_VirtualShadowLevelCount == 2 &&
               g_VirtualShadowPageCache[0][0][0].Valid && g_VirtualShadowPageCache[0][0][0].StaticValid,
           "compatible atlas retains two VSM levels and cached pages when allocation fails");
    fakeDevice.fault = Failure::None;
    LightingResources::BeginFrame();
    Expect(!g_VirtualShadowPageCache[0][0][0].Valid && !g_VirtualShadowPageCache[0][0][0].StaticValid,
           "successful replacement invalidates old VSM pages");
    g_VirtualShadowPageCache[0][0][0] = {true, true};
    prior = RenderTargets::GetShadowDepthResource();
    const UINT priorWaits = GraphicsDevice::waitCalls;
    const UINT priorAttempts = fakeDevice.depthAttempts;
    LightingResources::BeginFrame();
    TestCommittedTargets(prior, 6, 2048, 6);
    Expect(GraphicsDevice::waitCalls == priorWaits && fakeDevice.depthAttempts == priorAttempts,
           "compatible no-op neither waits nor allocates");
    Expect(g_VirtualShadowPageCache[0][0][0].Valid && g_VirtualShadowPageCache[0][0][0].StaticValid,
           "compatible no-op keeps existing VSM pages");

    Reset();
    fakeDevice.fault = Failure::DepthAllocation;
    LightingResources::BeginFrame();
    Expect(g_ShadowLightCount == 0 && g_VirtualShadowLevelCount == 0 && g_DirectionalShadowMode == 0.0f,
           "no physical array publishes no shadow layers");

    ComPtr<ID3D12InfoQueue> info;
    Check(fakeDevice.device.As(&info));
    for (UINT64 i = 0; i < info->GetNumStoredMessages(); ++i)
    {
        SIZE_T size = 0;
        Check(info->GetMessage(i, nullptr, &size));
        vector<char> data(size);
        auto* message = reinterpret_cast<D3D12_MESSAGE*>(data.data());
        Check(info->GetMessage(i, message, &size));
        if (message->Severity <= D3D12_MESSAGE_SEVERITY_WARNING)
        {
            printf("D3D12 warning %u: %s\n", message->ID, message->pDescription);
            failures++;
        }
    }
    printf("Shadow allocation fault injection: %u failures\n", failures);
    return failures != 0;
}
