// Run via test_taa_native_history.py. Exercise the actual native AA pass on D3D12 WARP.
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

using namespace DirectX;
using Microsoft::WRL::ComPtr;
#define CHECK(expr) do { const HRESULT hr = (expr); if (FAILED(hr)) { \
    std::fprintf(stderr, "line %d: %s: %08x\n", __LINE__, #expr, unsigned(hr)); std::exit(2); } } while (0)

// The engine descriptor slots are packed into a small test heap. Deliberately
// keep the legacy AA-history view: the real descriptor code binds the AA RTV.
enum class RenderTargetType : UINT { EditorScene, PreUpscaleAaHistory };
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
ComPtr<ID3D12Resource> targets[2], depth, velocity, material, neutral, readback;
ComPtr<ID3D12RootSignature> m_AaRootSignature;
ComPtr<ID3D12PipelineState> taa, fxaa;
CD3DX12_GPU_DESCRIPTOR_HANDLE m_GBufferSrvHandles[g_kGBUFFER_COUNT];
CD3DX12_CPU_DESCRIPTOR_HANDLE m_AaRtvHandle;
CD3DX12_VIEWPORT m_FullViewport;
CD3DX12_RECT m_FullScissorRect;
XMFLOAT4X4 m_PrevViewMatrix{}, m_PrevProjMatrix{};
UINT m_Width, m_Height, m_SceneWidth, m_SceneHeight, m_CbvIncrementSize, rtvStep, m_TaaFrameIndex;
DXGI_FORMAT m_SceneColorFormat;
RenderMode m_RenderMode = RenderMode::DEFERRED;
AntiAliasingMode m_AntiAliasingMode = AntiAliasingMode::TAA;
UpscaleMode upscale = UpscaleMode::Bilateral;
TemporalHistory::State g_PreviousTaaState, g_CurrentTaaState;
bool g_CanReuseTaaHistory = false, g_TaaHistoryValid = false;
namespace Camera { UINT GetCameraEntity() { return 7; } }
namespace ImGuiManager { float GetExposure() { return 1; } }
namespace TemporalUpscaler
{
    bool IsInputTaaEnabled() { return false; }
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
        D3D12_DESCRIPTOR_HEAP_DESC desc{type, 8, flags};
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
    // Generate one-pixel shifts in clip space. The production velocity PS must
    // encode current UV - previous UV in BA, not the visualization stored in RG.
    constexpr char motionSource[] = R"(
        struct V { float4 pos:SV_POSITION; float4 now:TEXCOORD0; float4 prev:TEXCOORD1; };
        V main(uint id:SV_VertexID, uint dir:SV_InstanceID)
        {
            float2 uv = float2((id << 1) & 2, id & 2);
            float2 shift = dir < 2 ? float2(1, 0) : float2(0, 1);
            shift *= (dir & 1) ? -1 : 1;
            V v;
            v.pos = v.now = float4(uv * float2(2, -2) + float2(-1, 1), .5, 1);
            v.prev = v.now + float4(shift * float2(-2, 2) / 16, 0, 0);
            return v;
        })";
    ComPtr<ID3DBlob> motionVs;
    CHECK(D3DCompile(motionSource, sizeof(motionSource) - 1, nullptr, nullptr, nullptr, "main", "vs_5_1",
                     D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &motionVs, nullptr));
    auto motionPs = Compile(L"shader/hlsl/VelocityGeometryPS.hlsl", "ps_5_1");
    ComPtr<ID3D12PipelineState> motionPso;
    pipeline(motionPso, motionVs, motionPs, velocityFormat);
    auto resize = [&](UINT w, UINT h, DXGI_FORMAT format) {
        m_SceneWidth = m_Width = w;
        m_SceneHeight = m_Height = h;
        if (m_SceneColorFormat != format)
        {
            m_SceneColorFormat = format;
            pipeline(taa, vs, ps, format);
            pipeline(fxaa, vs, spatial, format);
        }
        m_FullViewport = CD3DX12_VIEWPORT(0.f, 0.f, float(w), float(h));
        m_FullScissorRect = CD3DX12_RECT(0, 0, w, h);
        const auto cbvHeapCpuStart = m_CbvHeap->GetCPUDescriptorHandleForHeapStart();
        const auto cbvIncrement = m_CbvIncrementSize;
        auto texture = [&](auto& result, UINT slot, auto fmt) {
            const auto props = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_DEFAULT);
            const auto desc = CD3DX12_RESOURCE_DESC::Tex2D(fmt, w, h, 1, 1, 1, 0, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);
            CHECK(device->CreateCommittedResource(&props, D3D12_HEAP_FLAG_NONE, &desc, psr, nullptr,
                                                  IID_PPV_ARGS(&result)));
            device->CreateRenderTargetView(result.Get(), nullptr, Rtv(slot));
            device->CreateShaderResourceView(result.Get(), nullptr,
                                              CD3DX12_CPU_DESCRIPTOR_HANDLE(cbvHeapCpuStart, slot, cbvIncrement));
        };
        texture(targets[0], 0, format);
        texture(targets[1], 1, format);
        texture(m_AaRenderTarget, 2, format);
        m_AaRtvHandle = Rtv(2);
        const auto aaSrvCpuHandle = CD3DX12_CPU_DESCRIPTOR_HANDLE(cbvHeapCpuStart, 2, cbvIncrement);
        auto& m_Device = device;
#include "aa_descriptor.inl"
        m_TaaFrameIndex = 0;
        // Fill the otherwise uninitialized legacy velocity slot with valid neutral data
        // to isolate history hazards instead of depending on undefined descriptors.
        texture(neutral, 4, DXGI_FORMAT_R16G16B16A16_FLOAT);
        texture(depth, 5, DXGI_FORMAT_R32_FLOAT);
        texture(material, 6, DXGI_FORMAT_R8G8B8A8_UNORM);
        texture(velocity, 7, velocityFormat);
        m_GBufferSrvHandles[UINT(GBufferType::BASE_COLOR)] = Srv(6);
        m_GBufferSrvHandles[UINT(GBufferType::VELOCITY)] = Srv(7);
    };

    using Color = std::array<float, 4>;
    constexpr Color white{1, 1, 1, 1}, black{0, 0, 0, 1}, still{.5f, .5f, 0, 0};
    UINT frames = 0, failures = 0;
    auto frame = [&](const char* label, bool darkCenter, float expected, bool animated = false, int dir = -1) {
        CHECK(allocator->Reset());
        CHECK(m_CommandList->Reset(allocator.Get(), nullptr));
        Capture();
        const UINT x = m_Width / 2, y = m_Height / 2;
        const CD3DX12_RECT center(x, y, x + 1, y + 1);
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
            clear(targets[0], 0, black, &white, &previous);
        }
        else
            clear(targets[0], 0, white, darkCenter ? &black : nullptr);
        clear(depth, 5, {.125f}, &white);
        clear(neutral, 4, still);
        clear(velocity, 7, still);
        if (dir >= 0 && !animated)
        {
            Transition(velocity.Get(), psr, D3D12_RESOURCE_STATE_RENDER_TARGET);
            const auto rtv = Rtv(7);
            m_CommandList->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
            m_CommandList->SetGraphicsRootSignature(m_AaRootSignature.Get());
            m_CommandList->SetPipelineState(motionPso.Get());
            m_CommandList->RSSetViewports(1, &m_FullViewport);
            m_CommandList->RSSetScissorRects(1, &center);
            m_CommandList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            // SV_InstanceID starts at zero; the last opaque instance supplies the requested shift.
            m_CommandList->DrawInstanced(3, UINT(dir) + 1, 0, 0);
            m_CommandList->OMSetRenderTargets(0, nullptr, FALSE, nullptr);
            Transition(velocity.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, psr);
        }
        clear(material, 6, {1, 1, 1, animated ? 0.f : 1.f});
        if (m_TaaFrameIndex == 0)
        {
            clear(targets[1], 1, white);
            clear(m_AaRenderTarget, 2, white);
        }
        const bool resolve = m_AntiAliasingMode == AntiAliasingMode::TAA && !TemporalUpscaler::IsRequested();
        const auto index = m_TaaFrameIndex;
        PostProcessPass::ApplyAntiAliasing();
        if (m_TaaFrameIndex != index + UINT(resolve)) ++failures;
        const D3D12_BOX region{x, y, 0, x + 1, y + 1, 1};
        for (UINT i = 0; i < 3; ++i)
        {
            auto* texture = i == 2 ? velocity.Get() : targets[i].Get();
            Transition(texture, psr, D3D12_RESOURCE_STATE_COPY_SOURCE);
            const auto format = i == 2 ? velocityFormat : m_SceneColorFormat;
            D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{512ull * i, {format, 1, 1, 1, 256}};
            CD3DX12_TEXTURE_COPY_LOCATION dst(readback.Get(), fp), src(texture, 0);
            m_CommandList->CopyTextureRegion(&dst, 0, 0, 0, &src, &region);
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
            const float shift = (dir & 1) ? -1.f / 16 : 1.f / 16;
            if (u != (dir < 2 ? shift : 0.f) || vCoord != (dir < 2 ? 0.f : shift))
            {
                std::fprintf(stderr, "dir=%d: unexpected BA velocity (%f, %f)\n", dir, u, vCoord);
                ++failures;
            }
        }
        readback->Unmap(0, nullptr);
        if (!(std::abs(output - expected) < .005f && (!resolve || output == history)))
        {
            std::fprintf(stderr, "%s: editor=%f history=%f expected=%f\n", label, output, history, expected);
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
    std::printf("Native TAA: %u frames, %u failures, %u D3D12 errors\n", frames, failures, errors);
    return errors != 0 || failures != 0;
}
