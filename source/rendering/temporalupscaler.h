#pragma once
#include "pch.h"
#include "graphicsdevice.h"
#include "camera.h"
#include "renderersettings.h"
#include "temporalhistorycontext.h"
#include "persistentpsocache.h"
#include "renderprofiler.h"
#include "graphicslog.h"

class TemporalUpscaler final
{
  public:
    static bool IsRequested()
    {
        return RendererSettings::GetUpscaleMode() == UpscaleMode::Tsr;
    }

    static bool HasValidHistory()
    {
        return s_Valid;
    }

    static bool IsSubpixelAAEnabled()
    {
        return s_SubpixelAA;
    }

    static bool IsInputTaaEnabled()
    {
        return s_InputTaa;
    }

    static bool IsDetailStabilityEnabled()
    {
        return s_DetailStability;
    }

    static bool IsPlanarDepthEnabled()
    {
        return s_PlanarDepth;
    }

    static bool IsThinGeometryEnabled()
    {
        return s_ThinGeometry;
    }

    // TSR 後段の RCAS シャープン（0 = 無効、1 = 最大）。履歴には掛けず、表示する画像にだけ掛ける。
    static float& Sharpness()
    {
        return s_Sharpness;
    }

    // RCAS に渡す値（stops。0 = 最強、2 = ごく弱い）。Sharpness が 0 なら負（掛けない）。
    static float GetSharpnessStops()
    {
        const float strength = std::clamp(s_Sharpness, 0.0f, 1.0f);
        return strength <= 0.001f ? -1.0f : (1.0f - strength) * 2.0f;
    }

    static void SetThinGeometryEnabled(bool enabled)
    {
        if (s_ThinGeometry != enabled)
        {
            Invalidate();
        }
        s_ThinGeometry = enabled;
    }

    static void SetPlanarDepthEnabled(bool enabled)
    {
        if (s_PlanarDepth != enabled)
        {
            Invalidate();
        }
        s_PlanarDepth = enabled;
    }

    static void SetDetailStabilityEnabled(bool enabled)
    {
        if (s_DetailStability != enabled)
        {
            Invalidate();
        }
        s_DetailStability = enabled;
    }

    static void SetInputTaaEnabled(bool enabled)
    {
        if (s_InputTaa != enabled)
        {
            Invalidate();
        }
        s_InputTaa = enabled;
    }

    static void SetSubpixelAAEnabled(bool enabled)
    {
        if (s_SubpixelAA != enabled)
        {
            Invalidate();
        }
        s_SubpixelAA = enabled;
    }

    static XMFLOAT2 Jitter()
    {
        auto halton = [](UINT i, UINT base) {
            float r = 0, f = 1;
            while (i)
            {
                f /= base;
                r += f * (i % base);
                i /= base;
            }
            return r;
        };
        const float scaleX = float(GraphicsDevice::GetWidth()) / (std::max)(1u, GraphicsDevice::GetSceneWidth());
        const float scaleY = float(GraphicsDevice::GetHeight()) / (std::max)(1u, GraphicsDevice::GetSceneHeight());
        const float scale = (std::max)(scaleX, scaleY);
        // The number of subpixel positions to cover grows with the upscale area.
        const UINT phaseCount = static_cast<UINT>(std::clamp(8.f * scale * scale, 8.f, 384.f));
        const UINT phase = RendererState::m_TaaFrameIndex % phaseCount + 1;
        return {halton(phase, 2) - .5f, halton(phase, 3) - .5f};
    }

    static void Invalidate()
    {
        s_Valid = false;
    }

    static void Shutdown()
    {
        for (auto& color : s_Color)
        {
            color.Reset();
        }
        for (auto& depth : s_Depth)
        {
            depth.Reset();
        }
        for (auto& detail : s_Detail)
        {
            detail.Reset();
        }
        s_Heap.Reset();
        s_HistoryViewsReady = {};
        if (s_MappedConstants)
        {
            s_Constants->Unmap(0, nullptr);
            s_MappedConstants = nullptr;
        }
        s_Constants.Reset();
        s_Root.Reset();
        s_Pso.Reset();
        s_StaticDepthPso.Reset();
        s_Width = s_Height = 0;
        s_Valid = false;
    }

    static bool Execute(ID3D12GraphicsCommandList* list, UINT slot, ID3D12Resource* color, ID3D12Resource* depth,
                        ID3D12Resource* velocity, ID3D12Resource* reveal, ID3D12Resource* output, double exposure,
                        D3D12_RESOURCE_STATES outputState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE)
    {
        if (!list || !color || !depth || !velocity || !output)
        {
            Invalidate();
            return false;
        }
        auto* device = GraphicsDevice::GetDevice();
        const auto in = color->GetDesc(), out = output->GetDesc();
        if (!(out.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) || !Initialize(device) ||
            !EnsureTargets(device, UINT(out.Width), out.Height, out.Format))
        {
            Invalidate();
            return false;
        }
        RenderProfiler::ScopedEvent profile("Custom TSR", list);
        slot %= RendererState::g_kFRAME_COUNT;
        const UINT write = s_Write;
        const UINT history = write ^ 1u;
        const UINT base = (slot * 2 + write) * (kSrvCount + kUavCount);
        const UINT increment = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        const auto cpuStart = s_Heap->GetCPUDescriptorHandleForHeapStart();
        const auto gpuStart = s_Heap->GetGPUDescriptorHandleForHeapStart();
        auto cpu = [&](UINT i) {
            return CD3DX12_CPU_DESCRIPTOR_HANDLE(cpuStart, base + i, increment);
        };
        auto gpu = [&](UINT i) {
            return CD3DX12_GPU_DESCRIPTOR_HANDLE(gpuStart, base + i, increment);
        };
        auto srv = [&](UINT i, ID3D12Resource* resource, DXGI_FORMAT format) {
            D3D12_SHADER_RESOURCE_VIEW_DESC d{};
            d.Format = format;
            d.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
            d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            d.Texture2D.MipLevels = 1;
            device->CreateShaderResourceView(resource, &d, cpu(i));
        };
        srv(0, color, in.Format);
        srv(1, depth, DXGI_FORMAT_R32_FLOAT);
        srv(2, velocity, velocity->GetDesc().Format);
        srv(5, reveal, reveal ? reveal->GetDesc().Format : DXGI_FORMAT_R16_FLOAT);
        const auto uav = [&](UINT i, ID3D12Resource* resource, DXGI_FORMAT format) {
            D3D12_UNORDERED_ACCESS_VIEW_DESC d{};
            d.Format = format;
            d.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
            device->CreateUnorderedAccessView(resource, nullptr, &d, cpu(kSrvCount + i));
        };
        // Each back-buffer slot has both ping-pong layouts. History views only change when targets are recreated.
        if (!s_HistoryViewsReady[slot][write])
        {
            srv(3, s_Color[history].Get(), out.Format);
            srv(4, s_Depth[history].Get(), DXGI_FORMAT_R32_FLOAT);
            srv(6, s_Detail[history].Get(), DXGI_FORMAT_R16G16_FLOAT);
            uav(0, s_Color[write].Get(), out.Format);
            uav(1, s_Depth[write].Get(), DXGI_FORMAT_R32_FLOAT);
            uav(2, s_Detail[write].Get(), DXGI_FORMAT_R16G16_FLOAT);
            s_HistoryViewsReady[slot][write] = true;
        }
        uav(3, output, out.Format);

        struct alignas(16) Constants
        {
            XMFLOAT4 Extent, Jitter, Parameters;
            XMFLOAT4X4 InvCurrent, Previous;
            XMFLOAT4 Reconstruction;
        } constants{};

        static_assert(sizeof(Constants) <= 256);
        constants.Extent = {float(in.Width), float(in.Height), float(out.Width), float(out.Height)};
        const auto jitter = Jitter();
        constants.Jitter = {jitter.x / in.Width, jitter.y / in.Height, s_PreviousJitter.x, s_PreviousJitter.y};
        const auto state = TemporalHistory::Context::Capture(
            Camera::GetCameraEntity(), UINT(in.Width), in.Height,
            (uint64_t(out.Width) << 32) ^ out.Height ^ uint64_t(out.Format), exposure);
        XMMATRIX view, projection;
        Camera::GetCameraMatrices(Camera::GetCameraEntity(), view, projection);
        XMFLOAT4X4 currentView{};
        XMStoreFloat4x4(&currentView, view);
        float delta = 0;
        for (UINT r = 0; r < 4; ++r)
        {
            for (UINT c = 0; c < 4; ++c)
            {
                const float d = currentView.m[r][c] - s_PreviousView.m[r][c];
                delta += d * d;
            }
        }
        const bool reuse = TemporalHistory::Evaluate(s_State, state, s_Valid).CanReuse && delta < 16;
        constants.Parameters = {reuse ? 1.f : 0.f, reveal ? 1.f : 0.f, s_SubpixelAA ? 1.f : 0.f,
                                s_DetailStability ? 1.f : 0.f};
        constants.Reconstruction.x = s_PlanarDepth ? 1.f : 0.f;
        constants.Reconstruction.y = s_ThinGeometry ? 1.f : 0.f;
        const auto& previousView = GraphicsDevice::GetPreviousViewMatrix();
        const XMMATRIX previousProjection = XMLoadFloat4x4(&GraphicsDevice::GetPreviousProjectionMatrix());
        const XMMATRIX projectionColumns = XMMatrixTranspose(projection);
        const XMMATRIX previousProjectionColumns = XMMatrixTranspose(previousProjection);
        // Jitter changes only clip-space XY. Matching view and depth columns leave NDC depth unchanged.
        const bool sameDepthProjection = memcmp(&currentView, &previousView, sizeof(currentView)) == 0 &&
                                         XMVector4Equal(projectionColumns.r[2], previousProjectionColumns.r[2]) &&
                                         XMVector4Equal(projectionColumns.r[3], previousProjectionColumns.r[3]);
        ID3D12PipelineState* pipeline = s_Pso.Get();
        if (sameDepthProjection && s_StaticDepthPso)
        {
            pipeline = s_StaticDepthPso.Get();
        }
        XMStoreFloat4x4(&constants.InvCurrent, XMMatrixTranspose(XMMatrixInverse(nullptr, view * projection)));
        XMStoreFloat4x4(&constants.Previous, XMMatrixTranspose(XMLoadFloat4x4(&previousView) * previousProjection));
        memcpy(s_MappedConstants + slot * 256, &constants, sizeof(constants));
        constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        constexpr auto pixelRead = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        constexpr auto writeUav = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        D3D12_RESOURCE_BARRIER barriers[8];
        UINT barrierCount = 0;
        auto transition = [&](ID3D12Resource* resource, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
            barriers[barrierCount++] = CD3DX12_RESOURCE_BARRIER::Transition(resource, before, after);
        };
        for (auto* resource : {color, depth, velocity})
        {
            transition(resource, pixelRead, read);
        }
        if (reveal)
        {
            transition(reveal, pixelRead, read);
        }
        transition(s_Color[write].Get(), read, writeUav);
        transition(s_Depth[write].Get(), read, writeUav);
        transition(s_Detail[write].Get(), read, writeUav);
        transition(output, outputState, writeUav);
        list->ResourceBarrier(barrierCount, barriers);
        ID3D12DescriptorHeap* heaps[] = {s_Heap.Get()};
        list->SetDescriptorHeaps(1, heaps);
        list->SetComputeRootSignature(s_Root.Get());
        list->SetPipelineState(pipeline);
        list->SetComputeRootConstantBufferView(0, s_Constants->GetGPUVirtualAddress() + slot * 256);
        list->SetComputeRootDescriptorTable(1, gpu(0));
        list->SetComputeRootDescriptorTable(2, gpu(kSrvCount));
        list->Dispatch((s_Width + 7) / 8, (s_Height + 7) / 8, 1);
        for (UINT i = 0; i < barrierCount; ++i)
        {
            std::swap(barriers[i].Transition.StateBefore, barriers[i].Transition.StateAfter);
        }
        list->ResourceBarrier(barrierCount, barriers);
        s_Write ^= 1;
        s_Valid = true;
        s_State = state;
        s_PreviousJitter = {constants.Jitter.x, constants.Jitter.y};
        s_PreviousView = currentView;
        return true;
    }

  private:
    static constexpr UINT kSrvCount = 7;
    static constexpr UINT kUavCount = 4;

    static bool CreatePipeline(ID3D12Device* device, bool staticDepth, ComPtr<ID3D12PipelineState>& pipeline)
    {
        const D3D_SHADER_MACRO defines[] = {
            {"TSR_WRITE_DISPLAY", "1"}, {"TSR_STATIC_DEPTH_PROJECTION", staticDepth ? "1" : "0"}, {nullptr, nullptr}};
        ComPtr<ID3DBlob> shader, error;
        if (FAILED(D3DCompileFromFile(L"shader/hlsl/TemporalUpscaleCS.hlsl", defines, D3D_COMPILE_STANDARD_FILE_INCLUDE,
                                     "main", "cs_6_5", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &shader, &error)))
        {
            if (error)
            {
                WriteGraphicsLog("Custom TSR: %s\n", static_cast<const char*>(error->GetBufferPointer()));
            }
            return false;
        }
        D3D12_COMPUTE_PIPELINE_STATE_DESC p{};
        p.pRootSignature = s_Root.Get();
        p.CS = {shader->GetBufferPointer(), shader->GetBufferSize()};
        return SUCCEEDED(PersistentPsoCache::Compute(device, p, pipeline));
    }

    static bool Initialize(ID3D12Device* device)
    {
        if (s_Pso && s_Heap && s_MappedConstants)
        {
            return true;
        }
        CD3DX12_DESCRIPTOR_RANGE ranges[2];
        ranges[0].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, kSrvCount, 0);
        ranges[1].Init(D3D12_DESCRIPTOR_RANGE_TYPE_UAV, kUavCount, 0);
        CD3DX12_ROOT_PARAMETER parameters[3];
        parameters[0].InitAsConstantBufferView(0);
        parameters[1].InitAsDescriptorTable(1, &ranges[0]);
        parameters[2].InitAsDescriptorTable(1, &ranges[1]);
        CD3DX12_STATIC_SAMPLER_DESC sampler(0, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
                                            D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_TEXTURE_ADDRESS_MODE_CLAMP);
        CD3DX12_ROOT_SIGNATURE_DESC root(3, parameters, 1, &sampler);
        ComPtr<ID3DBlob> blob, error;
        if (FAILED(D3D12SerializeRootSignature(&root, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &error)) ||
            FAILED(
                device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&s_Root))))
        {
            return false;
        }
        if (!CreatePipeline(device, false, s_Pso))
        {
            return false;
        }
        CreatePipeline(device, true, s_StaticDepthPso);
        D3D12_DESCRIPTOR_HEAP_DESC heap{};
        heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        heap.NumDescriptors = (kSrvCount + kUavCount) * 2 * RendererState::g_kFRAME_COUNT;
        heap.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        const auto upload = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_UPLOAD);
        const auto buffer = CD3DX12_RESOURCE_DESC::Buffer(256 * RendererState::g_kFRAME_COUNT);
        if (FAILED(device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&s_Heap))) ||
            FAILED(device->CreateCommittedResource(&upload, D3D12_HEAP_FLAG_NONE, &buffer,
                                                   D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                   IID_PPV_ARGS(&s_Constants))))
        {
            return false;
        }
        const D3D12_RANGE noRead{0, 0};
        void* mapped = nullptr;
        if (FAILED(s_Constants->Map(0, &noRead, &mapped)))
        {
            s_Constants.Reset();
            return false;
        }
        s_MappedConstants = static_cast<BYTE*>(mapped);
        return true;
    }

    static bool EnsureTargets(ID3D12Device* device, UINT width, UINT height, DXGI_FORMAT format)
    {
        if (width == s_Width && height == s_Height && format == s_Format && s_Color[0] && s_Color[1] && s_Detail[0] &&
            s_Detail[1])
        {
            return true;
        }
        if (!width || !height || !GraphicsDevice::WaitForGpuIdle())
        {
            return false;
        }

        const auto heap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_DEFAULT);
        std::array<ComPtr<ID3D12Resource>, 2> colors, depths, details;
        const auto createHistory = [&](DXGI_FORMAT historyFormat, ComPtr<ID3D12Resource>& resource) {
            const auto description = CD3DX12_RESOURCE_DESC::Tex2D(historyFormat, width, height, 1, 1, 1, 0,
                                                                  D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
            return SUCCEEDED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &description,
                                                             D3D12FixBufferState(&heap, &description, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE), nullptr,
                                                             IID_PPV_ARGS(&resource)));
        };
        for (UINT i = 0; i < 2; ++i)
        {
            if (!createHistory(format, colors[i]) || !createHistory(DXGI_FORMAT_R32_FLOAT, depths[i]) ||
                !createHistory(DXGI_FORMAT_R16G16_FLOAT, details[i]))
            {
                return false;
            }
        }
        s_Color = colors;
        s_Depth = depths;
        s_Detail = details;
        s_HistoryViewsReady = {};
        s_Width = width;
        s_Height = height;
        s_Format = format;
        s_Write = 0;
        s_Valid = false;
        return true;
    }

    static inline ComPtr<ID3D12RootSignature> s_Root;
    static inline ComPtr<ID3D12PipelineState> s_Pso;
    static inline ComPtr<ID3D12PipelineState> s_StaticDepthPso;
    static inline ComPtr<ID3D12DescriptorHeap> s_Heap;
    static inline ComPtr<ID3D12Resource> s_Constants;
    static inline BYTE* s_MappedConstants = nullptr;
    static inline std::array<std::array<bool, 2>, RendererState::g_kFRAME_COUNT> s_HistoryViewsReady{};
    static inline std::array<ComPtr<ID3D12Resource>, 2> s_Color, s_Depth, s_Detail;
    static inline UINT s_Width = 0, s_Height = 0, s_Write = 0;
    static inline DXGI_FORMAT s_Format = DXGI_FORMAT_UNKNOWN;
    static inline bool s_Valid = false;
    static inline XMFLOAT2 s_PreviousJitter{};
    static inline XMFLOAT4X4 s_PreviousView{};
    static inline TemporalHistory::State s_State;
    static inline bool s_SubpixelAA = true;
    static inline bool s_InputTaa = false;
    static inline bool s_DetailStability = true;
    static inline bool s_PlanarDepth = true;
    static inline bool s_ThinGeometry = true;
    static inline float s_Sharpness = 0.5f;
};


