// Run via test_taa_native_history.py. Exercise both real TAA passes on D3D12 WARP.
#define NOMINMAX
#include <windows.h>
#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <d3dcompiler.h>
#include <d3dx12.h>
#include <dxgi1_4.h>
#include <DirectXMath.h>
#include <DirectXPackedVector.h>
#include <wrl/client.h>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>
#include "rendering/temporalhistorycontext.h"
#include "d3d12bufferstate.h"

using namespace DirectX;
using Microsoft::WRL::ComPtr;
#define CHECK(expr) do { const HRESULT hr = (expr); if (FAILED(hr)) { \
    std::fprintf(stderr, "line %d: %s: %08x\n", __LINE__, #expr, unsigned(hr)); std::exit(2); } } while (0)

// The engine's distinct AA, alternate history, and auxiliary SRVs occupy fixed slots in a small test heap.
enum class RenderTargetType : UINT { EditorScene, PreUpscaleAaHistory, PostProcess = 8, PreUpscaleAa, Scene, Count };
constexpr UINT kRenderTargetCount = UINT(RenderTargetType::Count);
#include "aa_formats.inl"
constexpr auto velocityFormat = m_kDeferredRtvFormats[UINT(GBufferType::VELOCITY)];
static_assert(velocityFormat == DXGI_FORMAT_R16G16B16A16_FLOAT);
enum class AntiAliasingMode { NONE, FXAA, TAA };
enum class UpscaleMode { Bilateral, Fsr1, Nis, Dlss, Tsr };
namespace RendererState
{
    constexpr UINT g_kAA_HISTORY_SRV_INDEX = 3, g_kVELOCITY_CALCULATION_SRV_INDEX = 4, g_kDEPTH_SRV_INDEX = 5;
}

ComPtr<ID3D12Device> device;
ComPtr<ID3D12GraphicsCommandList> m_CommandList;
ComPtr<ID3D12DescriptorHeap> m_CbvHeap, rtvHeap;
ComPtr<ID3D12Resource> m_AaRenderTarget, m_PostProcessConstantBuffer;
ComPtr<ID3D12Resource> targets[kRenderTargetCount], depth, fullDepth, velocity, material, readback;
ComPtr<ID3D12RootSignature> m_AaRootSignature;
ComPtr<ID3D12PipelineState> taa, fxaa;
CD3DX12_GPU_DESCRIPTOR_HANDLE m_GBufferSrvHandles[g_kGBUFFER_COUNT];
CD3DX12_CPU_DESCRIPTOR_HANDLE m_AaRtvHandle;
D3D12_GPU_DESCRIPTOR_HANDLE m_AaSrvHandle, m_ScaledTaaAlternateSrv;
D3D12_CPU_DESCRIPTOR_HANDLE m_ScaledTaaAlternateRtv;
ComPtr<ID3D12Resource> m_ScaledTaaAlternate;
bool m_ScaledTaaAllocationAttempted = false;
auto& m_Device = device;
namespace Debug { void Log(const char* s) { std::fputs(s, stderr); } }
CD3DX12_VIEWPORT m_FullViewport, m_Viewport;
CD3DX12_RECT m_FullScissorRect, m_ScissorRect;
XMFLOAT4X4 m_PrevViewMatrix{}, m_PrevProjMatrix{};
UINT m_Width, m_Height, m_SceneWidth, m_SceneHeight, m_CbvIncrementSize, rtvStep, m_TaaFrameIndex;
DXGI_FORMAT m_SceneColorFormat;
RenderMode m_RenderMode = RenderMode::DEFERRED;
AntiAliasingMode m_AntiAliasingMode = AntiAliasingMode::TAA;
UpscaleMode upscale = UpscaleMode::Bilateral;
TemporalHistory::State g_PreviousTaaState, g_CurrentTaaState;
bool g_CanReuseTaaHistory = false, g_TaaHistoryValid = false;
bool inputTaa = false;
bool newlyAllocated = false;
#include "aa_generations.inl"
UINT preUpscaleActivations = 0;
constexpr float m_kSceneClearColor[] = {.10f, .20f, .40f, 1.f};
namespace Camera { UINT GetCameraEntity() { return 7; } }
namespace ImGuiManager { float GetExposure() { return 1; } }
namespace TemporalUpscaler
{
    bool IsInputTaaEnabled() { return inputTaa; }
    bool IsRequested() { return upscale == UpscaleMode::Tsr; }
}
namespace PsoManager
{
    ID3D12PipelineState* GetFxaaPso() { return fxaa.Get(); }
    ID3D12PipelineState* GetTaaBlendPso() { return taa.Get(); }
}
namespace RenderFrame
{
    void SetDescriptorHeap() { m_CommandList->SetDescriptorHeaps(1, m_CbvHeap.GetAddressOf()); }
}
namespace RenderProfiler { struct ScopedEvent { ScopedEvent(const char*, ID3D12GraphicsCommandList*) {} }; }
namespace RenderTargets { void ActivatePreUpscaleAa(ID3D12GraphicsCommandList*) { ++preUpscaleActivations; } }
using std::max;
UpscaleMode ResolveUpscaleMode(UINT, UINT, UINT, UINT) { return upscale; }
UINT GetPostProcessFrameOffset() { return 0; }
auto& GetRenderTarget(RenderTargetType type) { return targets[UINT(type)]; }
CD3DX12_GPU_DESCRIPTOR_HANDLE Srv(UINT slot)
{
    return CD3DX12_GPU_DESCRIPTOR_HANDLE(m_CbvHeap->GetGPUDescriptorHandleForHeapStart(), slot, m_CbvIncrementSize);
}
auto GetRenderTargetSrvHandle(RenderTargetType type) { return Srv(UINT(type)); }
CD3DX12_CPU_DESCRIPTOR_HANDLE Rtv(UINT slot)
{
    return CD3DX12_CPU_DESCRIPTOR_HANDLE(rtvHeap->GetCPUDescriptorHandleForHeapStart(), slot, rtvStep);
}
D3D12_CPU_DESCRIPTOR_HANDLE& GetRenderTargetRtvHandle(RenderTargetType type)
{
    static D3D12_CPU_DESCRIPTOR_HANDLE handles[10];
    return handles[UINT(type)] = Rtv(UINT(type));
}
static bool ApplyPreUpscaleAa()
{
#include "aa_preupscale.inl"
    const bool usedAa = upscaleSource == GetRenderTarget(RenderTargetType::PreUpscaleAa).Get();
    const auto selected = usedAa ? RenderTargetType::PreUpscaleAa : RenderTargetType::PostProcess;
    if (upscaleSource != GetRenderTarget(selected).Get() || upscaleSourceSrv.ptr != GetRenderTargetSrvHandle(selected).ptr)
        std::exit(2);
    return usedAa;
}
static void AdvanceTsrPhase()
{
#include "aa_tsr_phase.inl"
}
#include "aa_allocate_alternate.inl"
namespace PostProcessPass { void ApplyAntiAliasing(); }
#include "aa_resolve.inl"

static void Capture()
{
    TemporalHistory::Context::BeginFrame(m_Width, m_Height);
#include "aa_capture.inl"
}

static ComPtr<ID3DBlob> Compile(const wchar_t* path, const char* target)
{
    ComPtr<ID3DBlob> blob, errors;
    const auto hr = D3DCompileFromFile(path, nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE, "main", target,
                                      D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &blob, &errors);
    if (errors) std::fprintf(stderr, "%s", static_cast<const char*>(errors->GetBufferPointer()));
    if (FAILED(hr)) std::exit(2);
    return blob;
}

constexpr auto psr = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
void ReleaseGBufferResources() {}
static bool RecreateRenderTargets(bool failHistory)
{
    // Use the real resource release and allocation control flow. The stub
    // injects OOM only at the history allocation; all other calls go to WARP.
    auto& m_RenderTargetResources = targets;
    const auto previousGeneration = m_SceneRenderTargetGeneration;
#include "aa_recreate.inl"
    if (m_SceneRenderTargetGeneration != previousGeneration + 1)
        std::exit(2);
    struct Allocation
    {
        bool FailHistory;
        UINT Attempts = 0;
        HRESULT CreateCommittedResource(const D3D12_HEAP_PROPERTIES* heapProps, D3D12_HEAP_FLAGS flags,
                                        const D3D12_RESOURCE_DESC* desc, D3D12_RESOURCE_STATES state,
                                        const D3D12_CLEAR_VALUE* clearValue, REFIID iid, void** out)
        {
            if (Attempts++ == UINT(RenderTargetType::PreUpscaleAaHistory) && FailHistory)
                return E_OUTOFMEMORY;
            return device->CreateCommittedResource(heapProps, flags, desc, state, clearValue, iid, out);
        }
    } alloc{failHistory};
    auto* m_Device = &alloc;
    const auto heapProps = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_DEFAULT);
    const auto resDesc = CD3DX12_RESOURCE_DESC::Tex2D(m_SceneColorFormat, m_SceneWidth, m_SceneHeight, 1, 1, 1, 0,
                                                      D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);
    const auto fullResDesc = CD3DX12_RESOURCE_DESC::Tex2D(m_SceneColorFormat, m_Width, m_Height, 1, 1, 1, 0,
                                                          D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);
    D3D12_CLEAR_VALUE clearValue{};
    clearValue.Format = m_SceneColorFormat;
    constexpr bool m_TransparentAaAliased = false;
    std::array<LPCWSTR, kRenderTargetCount> kRenderTargetNames{};
    kRenderTargetNames.fill(L"TAA WARP fixture surface");
#include "aa_allocate_targets.inl"
    return true;
}

static void Transition(ID3D12Resource* texture, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to)
{
    const auto barrier = CD3DX12_RESOURCE_BARRIER::Transition(texture, from, to);
    m_CommandList->ResourceBarrier(1, &barrier);
}

int main()
{
    ComPtr<ID3D12Debug> debug;
    CHECK(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)));
    debug->EnableDebugLayer();
    ComPtr<ID3D12Debug1> validation;
    CHECK(debug.As(&validation));
    validation->SetEnableGPUBasedValidation(TRUE);
    ComPtr<IDXGIFactory4> factory;
    CHECK(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
    ComPtr<IDXGIAdapter> warp;
    CHECK(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp)));
    CHECK(D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)));
    ComPtr<ID3D12InfoQueue> info;
    CHECK(device.As(&info));
    ComPtr<ID3D12CommandAllocator> allocator;
    CHECK(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)));
    CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr,
                                    IID_PPV_ARGS(&m_CommandList)));
    CHECK(m_CommandList->Close());
    ComPtr<ID3D12CommandQueue> queue;
    D3D12_COMMAND_QUEUE_DESC qd{};
    CHECK(device->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue)));
    ComPtr<ID3D12Fence> fence;
    CHECK(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
    HANDLE event = CreateEvent(nullptr, FALSE, FALSE, nullptr);
    if (!event) return 2;
    auto heap = [&](auto type, auto flags, auto& result) {
        D3D12_DESCRIPTOR_HEAP_DESC desc{type, 12, flags};
        CHECK(device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&result)));
        return device->GetDescriptorHandleIncrementSize(type);
    };
    m_CbvIncrementSize = heap(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE,
                              m_CbvHeap);
    rtvStep = heap(D3D12_DESCRIPTOR_HEAP_TYPE_RTV, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, rtvHeap);
    auto buffer = [&](auto& result, auto type, auto state) {
        const auto props = CD3DX12_HEAP_PROPERTIES(type);
        const auto desc = CD3DX12_RESOURCE_DESC::Buffer(1536);
        CHECK(device->CreateCommittedResource(&props, D3D12_HEAP_FLAG_NONE, &desc, state, nullptr,
                                              IID_PPV_ARGS(&result)));
    };
    buffer(m_PostProcessConstantBuffer, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
    buffer(readback, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
#include "aa_root.inl"
    ComPtr<ID3DBlob> root;
    CHECK(D3D12SerializeRootSignature(&aaRsDesc, D3D_ROOT_SIGNATURE_VERSION_1, &root, nullptr));
    CHECK(device->CreateRootSignature(0, root->GetBufferPointer(), root->GetBufferSize(),
                                      IID_PPV_ARGS(&m_AaRootSignature)));
    auto vs = Compile(L"shader/hlsl/postProcessVS.hlsl", "vs_5_1");
    auto ps = Compile(L"shader/hlsl/TAA_BlendPS.hlsl", "ps_5_1");
    auto spatial = Compile(L"shader/hlsl/FXAA_PS.hlsl", "ps_5_1");
    auto pipeline = [&](auto& result, auto& vertex, auto& shader, DXGI_FORMAT format) {
        D3D12_GRAPHICS_PIPELINE_STATE_DESC d{};
        d.VS = CD3DX12_SHADER_BYTECODE(vertex.Get());
        d.PS = CD3DX12_SHADER_BYTECODE(shader.Get());
        d.pRootSignature = m_AaRootSignature.Get();
        d.RasterizerState = CD3DX12_RASTERIZER_DESC(D3D12_DEFAULT);
        d.BlendState = CD3DX12_BLEND_DESC(D3D12_DEFAULT);
        d.SampleMask = UINT_MAX;
        d.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        d.NumRenderTargets = d.SampleDesc.Count = 1;
        d.RTVFormats[0] = format;
        CHECK(device->CreateGraphicsPipelineState(&d, IID_PPV_ARGS(&result)));
    };
    // Generate one-internal-pixel shifts in clip space. The production velocity PS must
    // encode current UV - previous UV in BA, not the visualization stored in RG.
    constexpr char motionSource[] = R"(
        cbuffer Extent : register(b0) { float2 InvRenderExtent; };
        struct V { float4 pos:SV_POSITION; float4 now:TEXCOORD0; float4 prev:TEXCOORD1; };
        V main(uint id:SV_VertexID, uint dir:SV_InstanceID)
        {
            float2 uv = float2((id << 1) & 2, id & 2);
            float2 shift = dir < 2 ? float2(1, 0) : float2(0, 1);
            shift *= (dir & 1) ? -1 : 1;
            V v;
            v.pos = v.now = float4(uv * float2(2, -2) + float2(-1, 1), .5, 1);
            v.prev = v.now + float4(shift * float2(-2, 2) * InvRenderExtent, 0, 0);
            return v;
        })";
    ComPtr<ID3DBlob> motionVs;
    CHECK(D3DCompile(motionSource, sizeof(motionSource) - 1, nullptr, nullptr, nullptr, "main", "vs_5_1",
                     D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &motionVs, nullptr));
    auto motionPs = Compile(L"shader/hlsl/VelocityGeometryPS.hlsl", "ps_5_1");
    ComPtr<ID3D12PipelineState> motionPso;
    // The real AA root has b0 visible only to the PS. This synthetic VS supplies clip positions.
    CD3DX12_ROOT_PARAMETER motionParam;
    motionParam.InitAsConstantBufferView(0, 0, D3D12_SHADER_VISIBILITY_VERTEX);
    CD3DX12_ROOT_SIGNATURE_DESC motionDesc(1, &motionParam);
    ComPtr<ID3DBlob> motionRootBlob;
    ComPtr<ID3D12RootSignature> motionRoot;
    CHECK(D3D12SerializeRootSignature(&motionDesc, D3D_ROOT_SIGNATURE_VERSION_1, &motionRootBlob, nullptr));
    CHECK(device->CreateRootSignature(0, motionRootBlob->GetBufferPointer(), motionRootBlob->GetBufferSize(),
                                      IID_PPV_ARGS(&motionRoot)));
    auto aaRoot = m_AaRootSignature;
    m_AaRootSignature = motionRoot;
    pipeline(motionPso, motionVs, motionPs, velocityFormat);
    m_AaRootSignature = aaRoot;
    auto resize = [&](UINT w, UINT h, DXGI_FORMAT format, UINT outputW = 0, UINT outputH = 0) {
        m_SceneWidth = m_Width = w;
        m_SceneHeight = m_Height = h;
        if (outputW) m_Width = outputW;
        if (outputH) m_Height = outputH;
        if (m_SceneColorFormat != format)
        {
            m_SceneColorFormat = format;
            pipeline(taa, vs, ps, format);
            pipeline(fxaa, vs, spatial, format);
        }
        if (!RecreateRenderTargets(false))
            std::exit(2);
        m_Viewport = CD3DX12_VIEWPORT(0.f, 0.f, float(w), float(h));
        m_ScissorRect = CD3DX12_RECT(0, 0, w, h);
        m_FullViewport = CD3DX12_VIEWPORT(0.f, 0.f, float(m_Width), float(m_Height));
        m_FullScissorRect = CD3DX12_RECT(0, 0, m_Width, m_Height);
        float* motionConstants = nullptr;
        const D3D12_RANGE noRead{0, 0};
        CHECK(m_PostProcessConstantBuffer->Map(0, &noRead, reinterpret_cast<void**>(&motionConstants)));
        motionConstants[0] = 1.f / w;
        motionConstants[1] = 1.f / h;
        m_PostProcessConstantBuffer->Unmap(0, nullptr);
        const auto cbvHeapCpuStart = m_CbvHeap->GetCPUDescriptorHandleForHeapStart();
        const auto cbvIncrement = m_CbvIncrementSize;
        auto views = [&](const auto& resource, UINT slot) {
            device->CreateRenderTargetView(resource.Get(), nullptr, Rtv(slot));
            device->CreateShaderResourceView(resource.Get(), nullptr,
                                              CD3DX12_CPU_DESCRIPTOR_HANDLE(cbvHeapCpuStart, slot, cbvIncrement));
        };
        auto texture = [&](auto& result, UINT slot, auto fmt, bool full = false) {
            const auto props = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_DEFAULT);
            const auto desc = CD3DX12_RESOURCE_DESC::Tex2D(fmt, full ? m_Width : w, full ? m_Height : h,
                                                           1, 1, 1, 0, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);
            CHECK(device->CreateCommittedResource(&props, D3D12_HEAP_FLAG_NONE, &desc, psr, nullptr,
                                                  IID_PPV_ARGS(&result)));
            views(result, slot);
        };
        views(targets[0], 0);
        views(targets[1], 1);
        texture(m_AaRenderTarget, 2, format, true);
        m_AaRtvHandle = Rtv(2);
        m_AaSrvHandle = Srv(2);
        m_ScaledTaaAlternate.Reset();
        m_ScaledTaaAllocationAttempted = false;
        m_ScaledTaaAlternateRtv = Rtv(3);
        m_ScaledTaaAlternateSrv = Srv(3);
        const auto aaSrvCpuHandle = CD3DX12_CPU_DESCRIPTOR_HANDLE(cbvHeapCpuStart, 2, cbvIncrement);
        auto& m_Device = device;
#include "aa_descriptor.inl"
        m_TaaFrameIndex = 0;
        newlyAllocated = true;
        // Slot 4 is the actual production null SRV, not a hand-seeded replacement.
        texture(depth, 10, DXGI_FORMAT_R32_FLOAT);
        texture(fullDepth, 5, DXGI_FORMAT_R32_FLOAT, true);
        texture(material, 6, DXGI_FORMAT_R8G8B8A8_UNORM);
        texture(velocity, 7, velocityFormat);
        m_GBufferSrvHandles[UINT(GBufferType::BASE_COLOR)] = Srv(6);
        m_GBufferSrvHandles[UINT(GBufferType::DEPTH)] = Srv(10);
        m_GBufferSrvHandles[UINT(GBufferType::VELOCITY)] = Srv(7);
        for (auto type : {RenderTargetType::PostProcess, RenderTargetType::PreUpscaleAa})
            views(GetRenderTarget(type), UINT(type));
    };

    using Color = std::array<float, 4>;
    constexpr Color white{1, 1, 1, 1}, black{0, 0, 0, 1}, still{.5f, .5f, 0, 0};
    UINT frames = 0, failures = 0;
    auto frame = [&](const char* label, bool darkCenter, float expected, bool animated = false, int dir = -1,
                     bool beforeUpscale = false, bool expectPreAa = false) {
        CHECK(allocator->Reset());
        CHECK(m_CommandList->Reset(allocator.Get(), nullptr));
        Capture();
        const UINT x = (beforeUpscale ? m_SceneWidth : m_Width) / 2,
                   y = (beforeUpscale ? m_SceneHeight : m_Height) / 2;
        const CD3DX12_RECT center(x, y, x + 1, y + 1);
        const auto currentType = beforeUpscale ? RenderTargetType::PostProcess : RenderTargetType::EditorScene;
        auto& current = GetRenderTarget(currentType);
        auto clear = [&](auto& resource, UINT slot, Color base, const Color* point = nullptr,
                         const D3D12_RECT* rect = nullptr) {
            Transition(resource.Get(), psr, D3D12_RESOURCE_STATE_RENDER_TARGET);
            m_CommandList->ClearRenderTargetView(Rtv(slot), base.data(), 0, nullptr);
            if (point) m_CommandList->ClearRenderTargetView(Rtv(slot), point->data(), 1, rect ? rect : &center);
            Transition(resource.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, psr);
        };
        if (dir >= 0 && animated)
        {
            // One white texel at the previous position; all wrong signs/channels give black.
            const LONG px = LONG(x) + (dir == 0 ? -1 : dir == 1 ? 1 : 0);
            const LONG py = LONG(y) + (dir == 2 ? -1 : dir == 3 ? 1 : 0);
            const CD3DX12_RECT previous(px, py, px + 1, py + 1);
            clear(current, UINT(currentType), black, &white, &previous);
        }
        else
            clear(current, UINT(currentType), white, darkCenter ? &black : nullptr);
        clear(depth, 10, {.125f}, beforeUpscale ? &white : nullptr);
        clear(fullDepth, 5, {.125f}, beforeUpscale ? nullptr : &white);
        clear(velocity, 7, still);
        if (dir >= 0 && !animated)
        {
            Transition(velocity.Get(), psr, D3D12_RESOURCE_STATE_RENDER_TARGET);
            const auto rtv = Rtv(7);
            m_CommandList->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
            m_CommandList->SetGraphicsRootSignature(motionRoot.Get());
            m_CommandList->SetPipelineState(motionPso.Get());
            m_CommandList->SetGraphicsRootConstantBufferView(0, m_PostProcessConstantBuffer->GetGPUVirtualAddress());
            m_CommandList->RSSetViewports(1, &m_Viewport);
            m_CommandList->RSSetScissorRects(1, &center);
            m_CommandList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            // SV_InstanceID starts at zero; the last opaque instance supplies the requested shift.
            m_CommandList->DrawInstanced(3, UINT(dir) + 1, 0, 0);
            m_CommandList->OMSetRenderTargets(0, nullptr, FALSE, nullptr);
            Transition(velocity.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, psr);
        }
        clear(material, 6, {1, 1, 1, animated ? 0.f : 1.f});
        if (newlyAllocated)
        {
            clear(targets[1], 1, white);
            clear(m_AaRenderTarget, 2, white);
            newlyAllocated = false;
        }
        const auto index = m_TaaFrameIndex;
        auto outputType = RenderTargetType::EditorScene;
        bool resolve;
        if (beforeUpscale)
        {
            constexpr Color marker{.25f, .25f, .25f, 1};
            clear(GetRenderTarget(RenderTargetType::PreUpscaleAa), UINT(RenderTargetType::PreUpscaleAa), marker);
            const auto activations = preUpscaleActivations;
            const bool didAa = ApplyPreUpscaleAa();
            resolve = expectPreAa && (m_AntiAliasingMode == AntiAliasingMode::TAA ||
                                     (upscale == UpscaleMode::Tsr && inputTaa));
            const bool isTsr = upscale == UpscaleMode::Tsr;
            const bool preStepCorrect = m_TaaFrameIndex == index + UINT(resolve && !isTsr);
            if (isTsr)
                AdvanceTsrPhase();
            if (didAa != expectPreAa || preUpscaleActivations != activations + UINT(expectPreAa) || !preStepCorrect ||
                m_TaaFrameIndex != index + UINT(isTsr || resolve))
            {
                std::fprintf(stderr, "%s: pre-upscale AA=%d expected=%d, jitter delta=%u\n",
                             label, didAa, expectPreAa, m_TaaFrameIndex - index);
                ++failures;
            }
            outputType = expectPreAa ? RenderTargetType::PreUpscaleAa : currentType;
        }
        else
        {
            resolve = m_AntiAliasingMode == AntiAliasingMode::TAA && !TemporalUpscaler::IsRequested();
            PostProcessPass::ApplyAntiAliasing();
            if (m_TaaFrameIndex != index + UINT(resolve)) ++failures;
        }
        const D3D12_BOX region{x, y, 0, x + 1, y + 1, 1};
        for (UINT i = 0; i < 3; ++i)
        {
            const auto target = i == 0 ? outputType : RenderTargetType::PreUpscaleAaHistory;
            auto* texture = i == 2 ? velocity.Get() : GetRenderTarget(target).Get();
            const bool scaledPost = !beforeUpscale && (m_Width != m_SceneWidth || m_Height != m_SceneHeight);
            if (i == 1 && scaledPost)
                texture = g_ScaledTaaAlternateIsHistory ? m_ScaledTaaAlternate.Get() : m_AaRenderTarget.Get();
            Transition(texture, psr, D3D12_RESOURCE_STATE_COPY_SOURCE);
            const auto format = i == 2 ? velocityFormat : m_SceneColorFormat;
            D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{512ull * i, {format, 1, 1, 1, 256}};
            CD3DX12_TEXTURE_COPY_LOCATION dst(readback.Get(), fp), src(texture, 0);
            const D3D12_BOX internalCenter{m_SceneWidth / 2, m_SceneHeight / 2, 0,
                                           m_SceneWidth / 2 + 1, m_SceneHeight / 2 + 1, 1};
            m_CommandList->CopyTextureRegion(&dst, 0, 0, 0, &src, scaledPost && i == 2 ? &internalCenter : &region);
            Transition(texture, D3D12_RESOURCE_STATE_COPY_SOURCE, psr);
        }
        CHECK(m_CommandList->Close());
        ID3D12CommandList* lists[]{m_CommandList.Get()};
        queue->ExecuteCommandLists(1, lists);
        CHECK(queue->Signal(fence.Get(), ++frames));
        CHECK(fence->SetEventOnCompletion(frames, event));
        if (WaitForSingleObject(event, 10000) != WAIT_OBJECT_0) std::exit(2);
        CHECK(device->GetDeviceRemovedReason());
        unsigned char* data;
        CHECK(readback->Map(0, nullptr, reinterpret_cast<void**>(&data)));
        auto red = [&](UINT offset) {
            if (m_SceneColorFormat == DXGI_FORMAT_R8G8B8A8_UNORM) return data[offset] / 255.f;
            return PackedVector::XMConvertHalfToFloat(*reinterpret_cast<const unsigned short*>(data + offset));
        };
        const float output = red(0), history = red(512);
        if (dir >= 0 && !animated)
        {
            const auto* v = reinterpret_cast<const unsigned short*>(data + 1024);
            const float u = PackedVector::XMConvertHalfToFloat(v[2]);
            const float vCoord = PackedVector::XMConvertHalfToFloat(v[3]);
            const float shift = ((dir & 1) ? -1.f : 1.f) / (dir < 2 ? m_SceneWidth : m_SceneHeight);
            if (std::abs(u - (dir < 2 ? shift : 0.f)) > .00003f ||
                std::abs(vCoord - (dir < 2 ? 0.f : shift)) > .00003f)
            {
                std::fprintf(stderr, "dir=%d: unexpected BA velocity (%f, %f)\n", dir, u, vCoord);
                ++failures;
            }
        }
        readback->Unmap(0, nullptr);
        if (!(std::abs(output - expected) < .005f && (!resolve || output == history)))
        {
            std::fprintf(stderr, "%s: output=%f history=%f expected=%f\n", label, output, history, expected);
            ++failures;
        }
    };
    for (auto format : {DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R16G16B16A16_FLOAT})
    {
        resize(17, 11, format);
        frame("first", true, 0);
        frame("seed", false, 1, true);
        frame("static", true, .96f / 1.04f);
        TemporalHistory::Context::NotifyCameraCut();
        frame("cut", true, 0);
        frame("seed", false, 1, true);
        TemporalHistory::Context::NotifySceneChanged();
        frame("scene", true, 0);
        frame("seed", false, 1, true);
        resize(17, 11, format);
        frame("same-size recreation", true, 0);
        resize(23, 15, format);
        frame("resize", true, 0);
        for (auto other : {AntiAliasingMode::NONE, AntiAliasingMode::FXAA})
        {
            m_AntiAliasingMode = other;
            frame("non-temporal", false, 1);
            m_AntiAliasingMode = AntiAliasingMode::TAA;
            frame("TAA restored", true, 0);
        }
        upscale = UpscaleMode::Tsr;
        frame("TSR bypass", false, 1);
        upscale = UpscaleMode::Bilateral;
        frame("TSR to TAA", true, 0);
        frame("seed", false, 1, true);
        upscale = UpscaleMode::Nis;
        frame("upscaler changed", true, 0);
        upscale = UpscaleMode::Bilateral;
        resize(16, 16, format);
        constexpr float historyWeight = .93f * (31.f / 32.f);
        for (int dir = 0; dir < 4; ++dir)
        {
            frame("motion seed", false, 0, true, dir);
            frame("motion reproject", true, historyWeight / (2.f - historyWeight), false, dir);
        }
        // Simulate a stale GBuffer in forward mode; only deferred has a velocity producer.
        frame("forward seed", false, 0, true, 0);
        m_RenderMode = RenderMode::FORWARD;
        frame("forward guard", true, 0, false, 0);
        m_RenderMode = RenderMode::DEFERRED;

        auto pre = [&](const char* label, bool dark, float expected, bool active, bool seed = false, int dir = -1) {
            frame(label, dark, expected, seed, dir, true, active);
        };
        const auto motion = historyWeight / (2.f - historyWeight);
        upscale = UpscaleMode::Fsr1;
        resize(16, 16, format, 31, 23);
        pre("FSR1 first history-off", true, 0, true, false, 0);
        for (int dir : {0, 3})
        {
            pre("FSR1 seed", false, 0, true, true, dir);
            pre("FSR1 motion", true, motion, true, false, dir);
        }
        pre("FSR1 seed before mode change", false, 0, true, true, 1);
        upscale = UpscaleMode::Nis;
        pre("NIS switch invalidates FSR1 history", true, 0, true, false, 1);

        resize(32, 16, format, 47, 31);
        pre("NIS new input extent", true, 0, true, false, 2);
        for (int dir : {1, 2})
        {
            pre("NIS seed", false, 0, true, true, dir);
            pre("NIS motion", true, motion, true, false, dir);
        }
        // Output-only resize also invalidates internal-size history.
        resize(32, 16, format, 51, 29);
        pre("NIS output-only resize", true, 0, true, false, 0);
        pre("NIS seed before cut", false, 0, true, true, 0);
        TemporalHistory::Context::NotifyCameraCut();
        pre("NIS camera cut", true, 0, true, false, 0);

        // TSR has an opt-in input TAA even with ordinary TAA disabled.
        upscale = UpscaleMode::Tsr;
        m_AntiAliasingMode = AntiAliasingMode::NONE;
        resize(16, 32, format, 16, 47);
        pre("TSR without input AA", false, 1, false);
        inputTaa = true;
        pre("TSR input enabled history-off", true, 0, true, false, 3);
        pre("TSR input seed", false, 0, true, true, 3);
        pre("TSR input motion", true, motion, true, false, 3);
        inputTaa = false;
        pre("TSR input disabled", false, 1, false);
        inputTaa = true;
        pre("TSR input reenabled history-off", true, 0, true, false, 3);
        inputTaa = false;
        m_AntiAliasingMode = AntiAliasingMode::FXAA;
        upscale = UpscaleMode::Fsr1;
        pre("FSR1 spatial AA still runs", false, 1, true);
        m_AntiAliasingMode = AntiAliasingMode::TAA;
        upscale = UpscaleMode::Bilateral;
        pre("Bilateral bypass", false, 1, false);
        frame("scaled bilateral first", true, 0);
        frame("scaled bilateral alternate seed", false, 1, true);
        frame("scaled bilateral reuses alternate", true, .96f / 1.04f);
        frame("scaled bilateral seed again", false, 1, true);
        TemporalHistory::Context::NotifyCameraCut();
        frame("scaled bilateral camera cut", true, 0);
        frame("scaled bilateral reseed", false, 1, true);
        resize(16, 32, format, 16, 47);
        m_TaaFrameIndex = 7;
        frame("scaled bilateral same-size recreation", true, 0);
        upscale = UpscaleMode::Dlss;
        pre("DLSS bypass", false, 1, false);
        upscale = UpscaleMode::Nis;
        resize(16, 16, format);
        pre("NIS 1:1 bypass", false, 1, false);
        resize(16, 16, format, 31, 23);
        pre("Forward seed", false, 0, true, true, 2);
        m_RenderMode = RenderMode::FORWARD;
        pre("Forward pre-upscale guard", true, 0, true, false, 2);
        m_RenderMode = RenderMode::DEFERRED;

        // Same viewport/mode/camera and a continuous frame serial. The new texture
        // contains poison until the next write, even though the scene did not change.
        upscale = UpscaleMode::Fsr1;
        resize(16, 16, format, 31, 23);
        pre("FSR1 seed before recreation", false, 1, true, true);
        resize(16, 16, format, 31, 23);
        pre("FSR1 same-size recreation", true, 0, true);
        upscale = UpscaleMode::Tsr;
        inputTaa = true;
        resize(16, 32, format, 16, 47);
        pre("TSR seed before recreation", false, 1, true, true);
        resize(16, 32, format, 16, 47);
        // Use a nonzero phase so a jitter-index-only guard cannot pass this test.
        m_TaaFrameIndex = 3;
        pre("TSR same-size recreation", true, 0, true);
        pre("TSR seed before HDR recreation", false, 1, true, true);
        const auto opposite = format == DXGI_FORMAT_R8G8B8A8_UNORM
                                  ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_R8G8B8A8_UNORM;
        resize(16, 32, opposite, 16, 47);
        pre("TSR same-size HDR recreation", true, 0, true);
        pre("TSR seed before allocation failure", false, 1, true, true);
        const auto writtenGeneration = g_PreUpscaleTaaHistoryGeneration;
        if (RecreateRenderTargets(true) || GetRenderTarget(RenderTargetType::PreUpscaleAaHistory) ||
            writtenGeneration == m_SceneRenderTargetGeneration)
            std::exit(2);
        resize(16, 32, opposite, 16, 47);
        if (g_PreUpscaleTaaHistoryGeneration != writtenGeneration)
            std::exit(2);
        pre("TSR same-size retry after allocation failure", true, 0, true);
        if (g_PreUpscaleTaaHistoryGeneration != m_SceneRenderTargetGeneration)
            std::exit(2);
        pre("TSR seed after recreation", false, 1, true, true);
        m_TaaFrameIndex = 0; // A phase reset alone must not discard valid texture history.
        pre("TSR valid history at phase zero", true, .96f / 1.04f, true);
        inputTaa = false;
        upscale = UpscaleMode::Bilateral;
    }
    CloseHandle(event);
    UINT errors = 0;
    for (UINT64 i = 0; i < info->GetNumStoredMessages(); ++i)
    {
        SIZE_T size = 0;
        CHECK(info->GetMessage(i, nullptr, &size));
        std::vector<unsigned char> bytes(size);
        auto* msg = reinterpret_cast<D3D12_MESSAGE*>(bytes.data());
        CHECK(info->GetMessage(i, msg, &size));
        if (msg->Severity <= D3D12_MESSAGE_SEVERITY_ERROR && ++errors <= 4)
            std::fprintf(stderr, "D3D12 error %u: %s\n", UINT(msg->ID), msg->pDescription);
    }
    std::printf("Native/pre-upscale AA: %u frames, %u failures, %u D3D12 errors\n", frames, failures, errors);
    return errors != 0 || failures != 0;
}
