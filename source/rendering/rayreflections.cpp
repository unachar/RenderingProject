#include "pch.h"
#include "dxccompiler.h"
#include "noisecachebindings.h"
#include "stbn.h"
#include "envflags.h"
#include "cpuculling.h"
#include "rayreflections.h"
#include "raytracing.h"
#include "scenedepth.h"
#include "rendererstate.h"
#include "rendertargets.h"
#include "graphicsdevice.h"
#include "graphicslog.h"
#include "persistentpsocache.h"
#include "lightingresources.h"
#include "world.h"
#include "camera.h"
#include "renderersettings.h"
#include "optixdenoiser.h"
#include "atmospherelut.h"
#include "cloud/cloudrenderer.h"
#include "renderquality.h"
#include "raytelemetry.h"
#include "lumensurfacecache.h"
#include "temporalhistory.h"
#include "gpumemorybudget.h"
#include "shader16bit.h"
#include "materialmanager.h"
#include "texturemanager.h"
#include "../../shader/hlsl/NeuralGiVisibility.hlsli"
#include <atomic>
#include <bit>
#include <chrono>
#include <map>
#include <numeric>
#include <thread>
#include <algorithm>

namespace
{
    constexpr UINT kFrames = RendererState::g_kFRAME_COUNT;
    constexpr UINT kNeuralGiRootParameter = 25;
    constexpr UINT kMaximumMeshes = 16384;
    // 0～3は GBuffer とフィルター済み入力、4～7は信号 UAV、8～11は GI 入力、12～13は空
    // LUT、16～19は放射輝度キャッシュ。
    constexpr UINT kSkyLutDescriptors = 12;
    constexpr UINT kCacheDescriptors = 16;
    // 20～21は ReSTIR リザーバー（現在、履歴）の UAV、22は速度 SRV。
    constexpr UINT kReSTIRDescriptors = 20;
    constexpr UINT kLumenDescriptors = 24;
    // 24～37は Lumen（SRV 3 + UAV 11）。38は反射に重ねる雲のパノラマ（t2 space6）。
    constexpr UINT kCloudPanoramaDescriptor = 38;
    constexpr UINT kCloudPanoramaRootParameter = 26;
    // Append the two cloud volumes to the panorama table; no extra descriptor table per pass.
    constexpr UINT kCloudNoiseDescriptors = kCloudPanoramaDescriptor + 1;
    constexpr UINT kCloudSunDescriptor = kCloudNoiseDescriptors + 2;
    constexpr UINT kVertexDescriptors = kCloudSunDescriptor + 1;
    // 2^18 セル。既存経路はキー1 + 蓄積8 + 解決済み8 + 年齢1 = 18 MiB。
    // SHaRC はキー2 + 蓄積4 + 解決済み4 + ロック1 = 11 MiB。
    constexpr UINT kCacheCapacity = 1u << 18;
    constexpr UINT kIndexDescriptors = kVertexDescriptors + kMaximumMeshes;
    constexpr UINT kTextureDescriptors = kIndexDescriptors + kMaximumMeshes;
    constexpr UINT kEmissionDescriptors = kTextureDescriptors + kMaximumMeshes;
    // POM の高さマップ（メッシュごと、t0 space12）。
    constexpr UINT kHeightDescriptors = kEmissionDescriptors + kMaximumMeshes;
    // マテリアルグラフのプログラムと、グラフが読むテクスチャ（t0 space13）。エンジンのテクスチャ表
    // （g_kTEXTURE_SRV_START_INDEX から g_kMAX_SRVS 個）と同じ番号で並べ、ラスターと同じ番号で読めるようにする。
    constexpr UINT kMaterialTextureCount = RendererState::g_kMAX_SRVS;
    constexpr UINT kMaterialSlotGroupWidth = sizeof(uint32_t);
    constexpr UINT kMaterialSlotGroupCount = (kMaterialTextureCount + kMaterialSlotGroupWidth - 1) / kMaterialSlotGroupWidth;
    using MaterialSlotWords = std::array<uint32_t, kMaterialSlotGroupCount>;
    constexpr UINT kMaterialTextureDescriptors = kHeightDescriptors + kMaximumMeshes;
    constexpr UINT kMaterialTextureRootParameter = 27;
    constexpr UINT kCloudConstantsRootParameter = kMaterialTextureRootParameter + 1;
    constexpr UINT kGiSrv = RendererState::g_kHIZ_MIP_SRV_START_INDEX + 2 * RendererState::g_kHIZ_MAX_MIPS + 44;
    static_assert(kGiSrv + kFrames <= RendererState::g_kCLOUD_DESCRIPTOR_START);
    constexpr UINT kResultSrv = RendererState::g_kHIZ_MIP_SRV_START_INDEX + 2 * RendererState::g_kHIZ_MAX_MIPS + 40;
    static_assert(kResultSrv + kFrames <= RendererState::g_kENGINE_DESCRIPTOR_END);

    struct MeshConstants
    {
        XMFLOAT4X4 World{};
        XMFLOAT4X4 NormalToWorld{};
        XMUINT4 Layout{};
        XMFLOAT4 Material{};
        XMFLOAT4 BaseColor{};
        XMFLOAT4 Emission{};
        XMUINT4 Surface{};
        std::array<ProcStudio::TextureGpuParams, 3> Noise{};
        XMFLOAT4 NoiseSurface{};
        // x = プログラムのテクスチャ表の番号 + 1（0 = なし）、y = 乱数の種、z = 種の有無
        XMUINT4 Graph{};
        XMFLOAT4 GraphBoundsCenter{};
        XMFLOAT4 GraphBoundsExtents{}; // w = 範囲の有無
    };

    struct FrameConstants
    {
        XMFLOAT4X4 InvViewProjection{};
        XMFLOAT4X4 View{};
        XMFLOAT4X4 ViewProjection{};
        XMFLOAT4 Camera{};
        XMUINT4 Extent{};
        XMFLOAT4 GiParameters{};
        XMFLOAT4 CacheParameters{};  // 有効、基準セルサイズ、容量、最大履歴フレーム数
        XMFLOAT4 ReSTIRParameters{}; // 有効、時間方向の最大 M、空間サンプル数、空間半径
        XMFLOAT4X4 AdaptivePreviousViewProjection{};
        XMFLOAT4 AdaptiveSampling{};
        XMUINT4 ReSTIRState{}; // 履歴有効、リザーバー幅、空間可視性、未使用
        XMFLOAT4 Stability{};
        XMFLOAT4 SharcPreviousCamera{};
        XMFLOAT4 CloudParallax{}; // x = 雲の代表高度、y = 有効
    };

    struct ReflectionLight
    {
        XMFLOAT4 Direction{}, Color{}, PositionType{}, Extras{};
        XMUINT4 Flags{};
    };

    static_assert(sizeof(ReflectionLight) == 80);
    static_assert(sizeof(MeshConstants) == 896 && sizeof(FrameConstants) <= 512);
    ComPtr<ID3D12Resource> g_AdaptiveRadiance, g_AdaptiveGuide;
    ComPtr<ID3D12PipelineState> g_AdaptiveCapture;
    bool g_AdaptiveValid = false, g_BudgetValid = false;
    uint64_t g_AdaptiveSignature = 0, g_BudgetSignature = 0;
    UINT g_AdaptiveSequence = 0, g_BudgetSequence = 0;

    struct RadianceCache
    {
        ComPtr<ID3D12Resource> Keys, Accumulation, Resolved, Ages;
        bool NeedsClear = true;
        bool Sharc = false;
    };

    struct MappedUploadBuffer
    {
        ComPtr<ID3D12Resource> Resource;
        void* Mapped = nullptr;
        UINT64 Capacity = 0;

        MappedUploadBuffer() = default;
        MappedUploadBuffer(const MappedUploadBuffer&) = delete;
        MappedUploadBuffer& operator=(const MappedUploadBuffer&) = delete;

        MappedUploadBuffer(MappedUploadBuffer&& other) noexcept
            : Resource(std::move(other.Resource)), Mapped(other.Mapped), Capacity(other.Capacity)
        {
            other.Mapped = nullptr;
            other.Capacity = 0;
        }

        MappedUploadBuffer& operator=(MappedUploadBuffer&& other) noexcept
        {
            if (this != &other)
            {
                Release();
                Resource = std::move(other.Resource);
                Mapped = other.Mapped;
                Capacity = other.Capacity;
                other.Mapped = nullptr;
                other.Capacity = 0;
            }
            return *this;
        }

        ~MappedUploadBuffer()
        {
            Release();
        }

        void Release()
        {
            if (Resource && Mapped != nullptr)
            {
                Resource->Unmap(0, nullptr);
            }
            Mapped = nullptr;
            Capacity = 0;
            Resource.Reset();
        }
    };

    struct FrameResources
    {
        ComPtr<ID3D12Resource> DisabledConstants;
        ComPtr<ID3D12DescriptorHeap> Heap;
        MappedUploadBuffer Meshes, Lights, Emitters, Constants;
        ComPtr<ID3D12Resource> Noisy, Result, GiNoisy, GiResult;
        // このフレームスロットのフェンスが完了するまで、参照するリソースを保持する。
        vector<RaytracingGeometry> Geometry;

        // 負荷削減：メッシュごとの SRV（頂点 / インデックス / テクスチャ / 発光）が前回と同じなら作り直さない
        // （参照を保持するので、解放されたアドレスに別のリソースが入って同じポインタになることはない）
        struct DescriptorRecord
        {
            ComPtr<ID3D12Resource> Vertices, Indices, Texture, Emission, Height;
            UINT TextureMip = 0;
            UINT EmissionMip = 0;
            UINT HeightMip = 0;
            bool Valid = false;
        };

        vector<DescriptorRecord> Descriptors;
        // マテリアルグラフ用のテクスチャ表（kMaterialTextureDescriptors から）。前回と同じなら SRV を作り直さない
        struct MaterialTextureRecord
        {
            ComPtr<ID3D12Resource> Resource;
            UINT Mip = 0;
            bool Valid = false;
        };
        vector<MaterialTextureRecord> MaterialTextures;
        MaterialSlotWords MaterialActiveSlots{};
        bool MaterialTableInitialized = false;
        UINT Width = 0, Height = 0;
        bool LumenDescriptorsInitialized = false;
        bool LumenDescriptorsActive = false;
    };

    ComPtr<ID3D12Device> g_Device;

    bool EnsureAdaptiveHistory(UINT width, UINT height)
    {
        if (g_AdaptiveRadiance && g_AdaptiveRadiance->GetDesc().Width == width &&
            g_AdaptiveRadiance->GetDesc().Height == height)
        {
            return true;
        }
        if (!GraphicsDevice::WaitForGpuIdle())
        {
            return false;
        }
        g_AdaptiveValid = false;
        ComPtr<ID3D12Resource> a, b;
        const auto heap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_DEFAULT);
        const auto radiance = CD3DX12_RESOURCE_DESC::Tex2D(DXGI_FORMAT_R16G16B16A16_FLOAT, width, height, 1, 1);
        const auto guide = CD3DX12_RESOURCE_DESC::Tex2D(DXGI_FORMAT_R32G32B32A32_FLOAT, width, height, 1, 1, 1, 0,
                                                        D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        if (FAILED(g_Device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &radiance,
                                                     D3D12FixBufferState(&heap, &radiance, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE), nullptr,
                                                     IID_PPV_ARGS(&a))) ||
            FAILED(g_Device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &guide,
                                                     D3D12FixBufferState(&heap, &guide, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE), nullptr,
                                                     IID_PPV_ARGS(&b))))
        {
            return false;
        }
        g_AdaptiveRadiance = a;
        g_AdaptiveGuide = b;
        return true;
    }

    ComPtr<ID3D12DescriptorHeap> g_EngineHeap;
    ComPtr<ID3D12RootSignature> g_Root;
    ComPtr<ID3D12PipelineState> g_Trace, g_Compose, g_GiTrace, g_GiCompose, g_GiFilter, g_CacheResolve, g_CacheClear;
    ComPtr<ID3D12PipelineState> g_ReSTIRTemporal, g_ReSTIRSpatial;
    ComPtr<ID3D12PipelineState> g_TraceTelemetry, g_GiTraceTelemetry, g_ReSTIRSpatialTelemetry;
    bool g_TelemetryPipelinesTried = false;
    // SER（DXR 1.2）版の反射トレース：raygeneration シェーダー 1 つだけの DXR パイプラインと、
    // そのレコード 1 件のシェーダーテーブル。作れなければ従来のコンピュート版（g_Trace）を使う。
    ComPtr<ID3D12StateObject> g_SerTrace;
    ComPtr<ID3D12Resource> g_SerRayGenTable;
    // g_SerRayGenTable 内の GI 用レイ生成レコードの位置（レコードの開始は 64 バイト境界）。
    constexpr UINT64 kSerGiRecordOffset = D3D12_RAYTRACING_SHADER_TABLE_BYTE_ALIGNMENT;
    ComPtr<ID3D12PipelineState> g_NeuralGiTrace[2], g_NeuralGiClear;
    ComPtr<ID3D12Resource> g_NeuralGiCells;
    bool g_NeuralGiTried[2]{};
    bool g_NeuralGiActive = false;
    uint64_t g_NeuralGiSignature = 0;
    UINT g_NeuralGiSequence = 0;
    // ReSTIR GI リザーバー（追跡ピクセルごとに32バイト）。現在と履歴を交互に使う。
    ComPtr<ID3D12Resource> g_Reservoirs[2];
    UINT g_ReservoirWidth = 0, g_ReservoirHeight = 0, g_ReservoirCurrent = 0;
    bool g_ReSTIRHistoryValid = false;
    UINT g_ReSTIRSequence = 0;
    float g_ReSTIRTraceDistance = 0.0f;
    RadianceCache g_Cache;
    ComPtr<ID3D12PipelineState> g_SharcTrace, g_SharcTraceTelemetry, g_SharcResolve, g_SharcClear;
    bool g_SharcPipelinesTried = false;
    XMFLOAT4 g_SharcPreviousCamera{};
    LumenSurfaceCache g_Lumen;
    ComPtr<ID3D12PipelineState> g_LumenBounds, g_LumenCapture, g_LumenClear, g_LumenLighting, g_LumenGather;
    ComPtr<ID3D12PipelineState> g_LumenCaptureTelemetry, g_LumenLightingTelemetry, g_LumenGatherTelemetry;
    uint64_t g_LumenSignature = 0;
    UINT g_LumenSequence = 0;
    UINT g_LumenQuietFrames = 8;
    bool g_LumenWasEnabled = false;
    bool g_CacheWasEnabled = false;
    // 反射とリアルタイム GI が動作しない理由を示す診断情報。
    const char* g_Status = "未初期化";
    string g_LastShaderError;
    // 対話的な起動では、重い RayReflectionsCS のパイプライン（コンピュート 16 本 + SER）をバックグラウンドで作り、
    // ウィンドウ表示を待たせない（UE の非同期シェーダーコンパイルと同じ考え方）。準備が済むまでの間、
    // Execute は false を返し、反射 / Realtime GI はそのフレームだけ無効になる。
    // 準備中はバックグラウンドのスレッドがパイプラインの各変数・g_Status・g_LastShaderError を書くので、
    // メインスレッドは g_PipelinesReady が true になるまでそれらに触れない。
    bool g_AsyncPipelineCreation = false;
    std::atomic<bool> g_PipelinesReady{true};
    std::thread g_PipelineBuilder;
    constexpr const char* kPipelinesPreparingStatus = "シェーダーを準備中（準備でき次第、反射 / Realtime GI を有効化）";
    bool CreateRadiancePipelines();
    array<FrameResources, kFrames> g_Frames;
    unique_ptr<NrdDenoiser> g_Denoiser, g_GiDenoiser;
    unique_ptr<OptixDenoiser> g_OptixGi, g_OptixReflections;
    bool g_OptixGiActive = false, g_OptixReflectionActive = false;
    UINT g_GiWidth = 0, g_GiHeight = 0;
    bool g_GiActive = false, g_GiHistoryValid = false;
    uint64_t g_GiEmissionSignature = 0;
    // 発光のシグネチャが変化しなかったフレーム数。変化が止まった後だけ再開する。
    constexpr UINT kGiEmissionRestartQuietFrames = 8;
    UINT g_GiEmissionStableFrames = kGiEmissionRestartQuietFrames;
    UINT g_Increment = 0, g_Width = 0, g_Height = 0, g_Dispatches = 0;
    bool g_ReflectionCheckerboard = false; // このフレームの反射を半分のピクセルでトレースした
    bool g_DenoiserCheckerboard = false;   // 作成済みの反射デノイザーのモード
    UINT g_LastFrame = 0;
    bool g_HistoryValid = false;
    RayReflections::SamplingLayout g_ReflectionSampling;
    UINT g_ReflectionRecoveryFrames = 0;

    D3D12_CPU_DESCRIPTOR_HANDLE Cpu(ID3D12DescriptorHeap* heap, UINT index)
    {
        return CD3DX12_CPU_DESCRIPTOR_HANDLE(heap->GetCPUDescriptorHandleForHeapStart(), index, g_Increment);
    }

    D3D12_GPU_DESCRIPTOR_HANDLE Gpu(ID3D12DescriptorHeap* heap, UINT index)
    {
        return CD3DX12_GPU_DESCRIPTOR_HANDLE(heap->GetGPUDescriptorHandleForHeapStart(), index, g_Increment);
    }

    bool EnsureMappedUpload(MappedUploadBuffer& buffer, UINT64 bytes)
    {
        const UINT64 requiredBytes = (std::max)(bytes, 256ull);
        if (buffer.Resource && buffer.Mapped != nullptr && buffer.Capacity >= requiredBytes)
        {
            return true;
        }
        buffer.Release();
        const auto heap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_UPLOAD);
        const auto desc = CD3DX12_RESOURCE_DESC::Buffer(requiredBytes);
        if (FAILED(g_Device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                                                     D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                     IID_PPV_ARGS(&buffer.Resource))))
        {
            return false;
        }
        D3D12_RANGE noRead{0, 0};
        if (FAILED(buffer.Resource->Map(0, &noRead, &buffer.Mapped)))
        {
            buffer.Release();
            return false;
        }
        buffer.Capacity = requiredBytes;
        return true;
    }

    void WriteMappedUpload(const MappedUploadBuffer& buffer, const void* data, size_t bytes)
    {
        if (bytes != 0)
        {
            memcpy(buffer.Mapped, data, bytes);
        }
    }

    bool EnsureUpload(ComPtr<ID3D12Resource>& resource, UINT64 bytes)
    {
        if (resource && resource->GetDesc().Width >= bytes)
        {
            return true;
        }
        const auto heap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_UPLOAD);
        const auto desc = CD3DX12_RESOURCE_DESC::Buffer(bytes);
        return SUCCEEDED(g_Device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                                                           D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                           IID_PPV_ARGS(resource.ReleaseAndGetAddressOf())));
    }

    bool Upload(ID3D12Resource* resource, const void* data, size_t bytes)
    {
        void* mapped = nullptr;
        D3D12_RANGE noRead{0, 0};
        if (FAILED(resource->Map(0, &noRead, &mapped)))
        {
            return false;
        }
        memcpy(mapped, data, bytes);
        resource->Unmap(0, nullptr);
        return true;
    }

    void HashEmission(uint64_t& signature, const void* data, size_t bytes)
    {
        // 8 バイト単位でミキシングしてフレームごとのシーンハッシュ計算を高速化する。
        const auto* values = static_cast<const uint8_t*>(data);
        size_t offset = 0;
        while (offset + sizeof(uint64_t) <= bytes)
        {
            uint64_t word = 0;
            memcpy(&word, values + offset, sizeof(uint64_t));
            signature ^= word;
            signature *= 1099511628211ull;
            offset += sizeof(uint64_t);
        }
        while (offset < bytes)
        {
            signature ^= values[offset];
            signature *= 1099511628211ull;
            ++offset;
        }
    }

    void TextureSrv(ID3D12Resource* resource, D3D12_CPU_DESCRIPTOR_HANDLE handle, UINT minimumResidentMip = 0)
    {
        D3D12_SHADER_RESOURCE_VIEW_DESC desc{};
        desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        desc.Format = resource ? resource->GetDesc().Format : DXGI_FORMAT_R8G8B8A8_UNORM;
        if (desc.Format == DXGI_FORMAT_R32_TYPELESS)
        {
            desc.Format = DXGI_FORMAT_R32_FLOAT;
        }
        desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        desc.Texture2D.MipLevels = resource ? resource->GetDesc().MipLevels : 1;
        desc.Texture2D.ResourceMinLODClamp = static_cast<float>(minimumResidentMip);
        g_Device->CreateShaderResourceView(resource, &desc, handle);
    }

    // マテリアルグラフが読むテクスチャ表（t0 space13）を、エンジンのテクスチャ表と同じ番号で並べる。
    // 反射に映るグラフのプログラムと、そのプログラムが参照するテクスチャだけを並べ、残りは null SRV にする
    // （表の全 512 枚に毎フレーム状態遷移を掛けないため）。
    template <typename TrackSampled>
    void WriteMaterialTextureTable(FrameResources& frame, const vector<RaytracingGeometry>& geometry,
                                   TrackSampled&& trackSampledResource)
    {
        std::array<uint8_t, kMaterialSlotGroupCount * kMaterialSlotGroupWidth> wanted{};
        bool anyGraph = false;
        for (const auto& entry : geometry)
        {
            const int program = entry.GraphProgramID - static_cast<int>(RendererState::g_kTEXTURE_SRV_START_INDEX);
            if (entry.GraphProgramID < 0 || program < 0 || program >= static_cast<int>(kMaterialTextureCount))
            {
                continue;
            }
            anyGraph = true;
            wanted[program] = 2;
            if (const auto* slots = MaterialManager::GetGraphTextureSlots(entry.GraphMaterial))
            {
                for (const int slot : *slots)
                {
                    if (slot >= 0 && slot < static_cast<int>(kMaterialTextureCount) && wanted[slot] == 0)
                    {
                        wanted[slot] = 1;
                    }
                }
            }
        }
        if (!anyGraph && frame.MaterialTextures.empty())
        {
            return; // グラフを使うメッシュが一度も無い：表は使われない
        }
        if (frame.MaterialTextures.size() != kMaterialTextureCount)
        {
            frame.MaterialTextures.assign(kMaterialTextureCount, {});
        }
        const auto updateSlot = [&](UINT index) {
            const int srvIndex = static_cast<int>(RendererState::g_kTEXTURE_SRV_START_INDEX + index);
            ComPtr<ID3D12Resource> resource;
            UINT mip = 0;
            if (wanted[index] == 2)
            {
                resource = TextureManager::GetDataTextureResource(srvIndex);
            }
            else if (wanted[index] == 1)
            {
                resource = TextureManager::GetTextureResource(srvIndex, &mip);
            }
            // 2D の単一テクスチャ以外（配列・キューブ・3D）は、Texture2D の SRV にできないので読まない
            if (resource)
            {
                const auto desc = resource->GetDesc();
                if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.DepthOrArraySize != 1)
                {
                    resource.Reset();
                    mip = 0;
                }
            }
            auto& record = frame.MaterialTextures[index];
            if (!record.Valid || record.Resource.Get() != resource.Get() || record.Mip != mip)
            {
                TextureSrv(resource.Get(), Cpu(frame.Heap.Get(), kMaterialTextureDescriptors + index), mip);
                record.Resource = resource;
                record.Mip = mip;
                record.Valid = true;
            }
            // データテクスチャは常に全ステージの読み取り状態。マテリアルのテクスチャは他のメッシュの
            // テクスチャと同じく、ピクセルシェーダー読み取りからコンピュートでも読める状態へ一時的に移す。
            if (wanted[index] == 1)
            {
                trackSampledResource(resource.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            }
        };
        // 4 スロットの要否を一度に調べる。全スロットを初期化した後は今も前回も空の組を飛ばす。
        for (UINT word = 0; word < frame.MaterialActiveSlots.size(); ++word)
        {
            const UINT first = word * kMaterialSlotGroupWidth;
            uint32_t now;
            memcpy(&now, wanted.data() + first, sizeof(now));
            auto& previous = frame.MaterialActiveSlots[word];
            const uint32_t pending = previous | now;
            if (!frame.MaterialTableInitialized || pending != 0)
            {
                // 追跡先の確保に失敗しても、変更しかけたスロットを次回取りこぼさない。
                previous = pending;
                const UINT end = (std::min)(first + kMaterialSlotGroupWidth, kMaterialTextureCount);
                for (UINT index = first; index < end; ++index)
                {
                    updateSlot(index);
                }
                previous = now;
            }
        }
        frame.MaterialTableInitialized = true;
    }

    void BufferSrv(ID3D12Resource* resource, D3D12_CPU_DESCRIPTOR_HANDLE handle)
    {
        D3D12_SHADER_RESOURCE_VIEW_DESC desc{};
        desc.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
        desc.Format = DXGI_FORMAT_R32_TYPELESS;
        desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        desc.Buffer.NumElements = resource ? static_cast<UINT>(resource->GetDesc().Width / 4) : 1;
        desc.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
        g_Device->CreateShaderResourceView(resource, &desc, handle);
    }

    // 放射輝度信号はダイレクトキューの1つのコマンドリスト内で生成して利用する。
    // GBuffer と同じ前提により、従来のフレームスロットごとの複製を1組にまとめる。
    // 全解像度 RGBA16F テクスチャ4枚を、3スロット分から1組へ削減する。
    // 各スロットは記録時に使った組への参照を保持し、実行中のフレームが読むテクスチャを
    // リサイズで解放しないようにする。
    struct SharedSignals
    {
        ComPtr<ID3D12Resource> Noisy, Result, GiNoisy, GiResult;
        UINT Width = 0, Height = 0;
    };

    SharedSignals g_Shared;

    bool EnsureFrame(FrameResources& frame, UINT slot, UINT width, UINT height)
    {
        if (!frame.Heap)
        {
            D3D12_DESCRIPTOR_HEAP_DESC desc{};
            desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
            desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
            desc.NumDescriptors = kMaterialTextureDescriptors + kMaterialTextureCount;
            if (FAILED(g_Device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&frame.Heap))))
            {
                return false;
            }
            frame.Descriptors.clear(); // 新しいヒープは中身が空
            frame.MaterialTextures.clear();
            frame.MaterialActiveSlots = {};
            frame.MaterialTableInitialized = false;
            frame.LumenDescriptorsInitialized = false;
            frame.LumenDescriptorsActive = false;
        }
        if (!EnsureMappedUpload(frame.Constants, 512))
        {
            return false;
        }
        if (g_Shared.Width != width || g_Shared.Height != height)
        {
            // 共有参照だけを外す。古いテクスチャを保持するスロットがある間は解放されない。
            g_Shared = {};
            g_Shared.Width = width;
            g_Shared.Height = height;
            g_GiHistoryValid = false;
        }
        frame.Width = width;
        frame.Height = height;
        const auto heap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_DEFAULT);
        const auto desc = CD3DX12_RESOURCE_DESC::Tex2D(DXGI_FORMAT_R16G16B16A16_FLOAT, width, height, 1, 1, 1, 0,
                                                       D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        const auto ensureSignal = [&](ComPtr<ID3D12Resource>& sharedNoisy, ComPtr<ID3D12Resource>& sharedResult,
                                      ComPtr<ID3D12Resource>& noisy, ComPtr<ID3D12Resource>& result, UINT firstUav,
                                      UINT resultSrv, const wchar_t* name) {
            for (auto* resource : {addressof(sharedNoisy), addressof(sharedResult)})
            {
                if (*resource)
                {
                    continue;
                }
                if (FAILED(g_Device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                                                             D3D12FixBufferState(&heap, &desc, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE), nullptr,
                                                             IID_PPV_ARGS(resource->ReleaseAndGetAddressOf()))))
                {
                    return false;
                }
                (*resource)->SetName(name);
            }
            if (noisy == sharedNoisy && result == sharedResult)
            {
                return true;
            }
            noisy = sharedNoisy;
            result = sharedResult;
            TextureSrv(result.Get(), Cpu(g_EngineHeap.Get(), resultSrv + slot));
            D3D12_UNORDERED_ACCESS_VIEW_DESC uav{};
            uav.Format = desc.Format;
            uav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
            g_Device->CreateUnorderedAccessView(noisy.Get(), nullptr, &uav, Cpu(frame.Heap.Get(), firstUav));
            g_Device->CreateUnorderedAccessView(result.Get(), nullptr, &uav, Cpu(frame.Heap.Get(), firstUav + 1));
            return true;
        };
        if (Raytracing::ReflectionsRequested() &&
            !ensureSignal(g_Shared.Noisy, g_Shared.Result, frame.Noisy, frame.Result, 4, kResultSrv,
                          L"Ray Reflection Radiance"))
        {
            return false;
        }
        if (RendererSettings::GetRealtimeGiEnabled() &&
            !ensureSignal(g_Shared.GiNoisy, g_Shared.GiResult, frame.GiNoisy, frame.GiResult, 6, kGiSrv,
                          L"Realtime GI Irradiance"))
        {
            return false;
        }
        return true;
    }

    bool EnsureReservoirs(UINT width, UINT height)
    {
        if (g_Reservoirs[0] && g_ReservoirWidth == width && g_ReservoirHeight == height)
        {
            return true;
        }
        // 先行フレームが前のリザーバーを読んでいる可能性がある。
        if (g_Reservoirs[0] && !GraphicsDevice::WaitForGpuIdle())
        {
            return false;
        }
        const auto heap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_DEFAULT);
        const auto desc =
            CD3DX12_RESOURCE_DESC::Buffer(UINT64(width) * height * 32ull, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        for (auto& buffer : g_Reservoirs)
        {
            if (FAILED(g_Device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                                                         D3D12FixBufferState(&heap, &desc, D3D12_RESOURCE_STATE_UNORDERED_ACCESS), nullptr,
                                                         IID_PPV_ARGS(buffer.ReleaseAndGetAddressOf()))))
            {
                g_Reservoirs[0].Reset();
                g_Reservoirs[1].Reset();
                g_ReservoirWidth = g_ReservoirHeight = 0;
                return false;
            }
            buffer->SetName(L"ReSTIR GI Reservoirs");
        }
        g_ReservoirWidth = width;
        g_ReservoirHeight = height;
        g_ReservoirCurrent = 0;
        g_ReSTIRHistoryValid = false;
        return true;
    }

    bool CreateRadianceCache(bool sharc = false)
    {
        const auto heap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_DEFAULT);
        const auto create = [&](ComPtr<ID3D12Resource>& buffer, UINT64 bytes, const wchar_t* name) {
            const auto desc = CD3DX12_RESOURCE_DESC::Buffer(bytes, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
            if (FAILED(g_Device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                                                         D3D12FixBufferState(&heap, &desc, D3D12_RESOURCE_STATE_UNORDERED_ACCESS), nullptr,
                                                         IID_PPV_ARGS(buffer.ReleaseAndGetAddressOf()))))
            {
                return false;
            }
            buffer->SetName(name);
            return true;
        };
        g_Cache.NeedsClear = true;
        g_Cache.Sharc = sharc;
        UINT64 keyStride = 4;
        UINT64 signalStride = 32;
        if (sharc)
        {
            keyStride = 8;
            signalStride = 16;
        }
        const bool created =
            create(g_Cache.Keys, kCacheCapacity * keyStride, L"GI Radiance Cache Keys") &&
            create(g_Cache.Accumulation, kCacheCapacity * signalStride, L"GI Radiance Cache Accumulation") &&
            create(g_Cache.Resolved, kCacheCapacity * signalStride, L"GI Radiance Cache Resolved") &&
            create(g_Cache.Ages, kCacheCapacity * 4ull, L"GI Radiance Cache Ages / SHaRC Locks");
        if (!created)
        {
            g_Cache = {};
        }
        return created;
    }

    void WriteCacheDescriptors(ID3D12DescriptorHeap* heap)
    {
        if (g_Cache.Sharc)
        {
            ID3D12Resource* buffers[] = {g_Cache.Keys.Get(), g_Cache.Accumulation.Get(), g_Cache.Resolved.Get(),
                                         g_Cache.Ages.Get()};
            const UINT strides[] = {8, 16, 16, 4};
            for (UINT index = 0; index < 4; ++index)
            {
                D3D12_UNORDERED_ACCESS_VIEW_DESC desc{};
                desc.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
                desc.Buffer.NumElements = kCacheCapacity;
                desc.Buffer.StructureByteStride = strides[index];
                g_Device->CreateUnorderedAccessView(buffers[index], nullptr, &desc,
                                                    Cpu(heap, kCacheDescriptors + index));
            }
            return;
        }
        const auto raw = [&](ID3D12Resource* buffer, UINT index) {
            D3D12_UNORDERED_ACCESS_VIEW_DESC desc{};
            desc.Format = DXGI_FORMAT_R32_TYPELESS;
            desc.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
            desc.Buffer.NumElements = buffer ? static_cast<UINT>(buffer->GetDesc().Width / 4) : 1;
            desc.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
            g_Device->CreateUnorderedAccessView(buffer, nullptr, &desc, Cpu(heap, kCacheDescriptors + index));
        };
        raw(g_Cache.Keys.Get(), 0);
        raw(g_Cache.Accumulation.Get(), 1);
        D3D12_UNORDERED_ACCESS_VIEW_DESC structured{};
        structured.Format = DXGI_FORMAT_UNKNOWN;
        structured.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
        structured.Buffer.NumElements = kCacheCapacity;
        structured.Buffer.StructureByteStride = 32;
        g_Device->CreateUnorderedAccessView(g_Cache.Resolved.Get(), nullptr, &structured,
                                            Cpu(heap, kCacheDescriptors + 2));
        raw(g_Cache.Ages.Get(), 3);
    }

    void CacheBarrier(ID3D12GraphicsCommandList* commands)
    {
        const D3D12_RESOURCE_BARRIER barriers[] = {CD3DX12_RESOURCE_BARRIER::UAV(g_Cache.Keys.Get()),
                                                   CD3DX12_RESOURCE_BARRIER::UAV(g_Cache.Accumulation.Get()),
                                                   CD3DX12_RESOURCE_BARRIER::UAV(g_Cache.Resolved.Get()),
                                                   CD3DX12_RESOURCE_BARRIER::UAV(g_Cache.Ages.Get())};
        commands->ResourceBarrier(4, barriers);
    }

    bool CompileRadiancePipeline(const char* entry, ComPtr<ID3D12PipelineState>& pipeline, bool telemetry = false,
                                 bool sharc = false, bool neuralGi = false)
    {
        WriteGraphicsLog("Step: radiance shader %s (telemetry=%u sharc=%u)\n", entry,
                         static_cast<UINT>(telemetry), static_cast<UINT>(sharc));
        auto tryCompile = [&](bool sm610) -> bool {
            const D3D_SHADER_MACRO defines[] = {{"USE_NRD", NrdDenoiser::IsCompiled() ? "1" : "0"},
                                                {"ENABLE_RAY_TELEMETRY", telemetry ? "1" : "0"},
                                                {"RTXGI_SHARC", sharc ? "1" : "0"},
                                                {"NEURAL_GI_VISIBILITY", neuralGi ? "1" : "0"},
                                                {"USE_SM610_RT_POSITIONS", sm610 ? "1" : "0"},
                                                {}};
            const char* target = sm610 ? "cs_6_10" : "cs_6_5";
            ComPtr<ID3DBlob> blob, errors;
            HRESULT compiled = E_FAIL;
            if (sharc)
            {
                compiled = Shader16Bit::CompileNative(L"shader/hlsl/RayReflectionsCS.hlsl", defines, entry, target,
                                                      D3DCOMPILE_OPTIMIZATION_LEVEL3, &blob, &errors);
            }
            else
            {
                compiled =
                    D3DCompileFromFile(L"shader/hlsl/RayReflectionsCS.hlsl", defines, D3D_COMPILE_STANDARD_FILE_INCLUDE,
                                       entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &blob, &errors);
            }
            if (FAILED(compiled) || !blob)
            {
                if (!sm610)
                {
                    g_LastShaderError = string(entry) + ": " +
                                        (errors ? static_cast<const char*>(errors->GetBufferPointer()) : "compile failed");
                    WriteGraphicsLog("DXR reflection shader failed (telemetry=%u): %s\n", static_cast<UINT>(telemetry),
                                     g_LastShaderError.c_str());
                }
                return false;
            }
            D3D12_COMPUTE_PIPELINE_STATE_DESC desc{};
            desc.pRootSignature = g_Root.Get();
            desc.CS = CD3DX12_SHADER_BYTECODE(blob.Get());
            if (SUCCEEDED(PersistentPsoCache::Compute(g_Device.Get(), desc, pipeline)))
            {
                return true;
            }
            if (!sm610)
            {
                g_LastShaderError = string(entry) + ": CreateComputePipelineState failed";
            }
            return false;
        };
        if (GraphicsDevice::GetFeatureCapabilities().ShaderModel610 && tryCompile(true))
        {
            return true;
        }
        return tryCompile(false);
    }

    // 反射トレース（TraceReflectionPixel）を lib_6_9 / lib_6_10 の raygeneration シェーダーとしてコンパイルし、
    // グローバルルートシグネチャ = g_Root の DXR パイプラインを作る。ヒットグループとミスシェーダーは持たない
    // （トレースは RayQuery、SER は MaybeReorderThread による並べ替えだけに使う）。
    bool CreateSerTracePipeline()
    {
        g_SerTrace.Reset();
        g_SerRayGenTable.Reset();
        const auto& caps = GraphicsDevice::GetFeatureCapabilities();
        static const bool disabled = ReadEnvironmentFlagOnce("DX12_DISABLE_SER");
        if (!caps.ShaderExecutionReordering || disabled)
        {
            WriteGraphicsLog("DXR reflections SER: off (supported=%u disabled=%u)\n",
                             static_cast<unsigned>(caps.ShaderExecutionReordering), static_cast<unsigned>(disabled));
            return false;
        }
        ComPtr<ID3D12Device5> device5;
        if (FAILED(g_Device.As(&device5)))
        {
            return false;
        }
        static constexpr wchar_t kRayGen[] = L"ReflectionRayGen";
        static constexpr wchar_t kGiRayGen[] = L"GiRayGen";
        auto tryCreate = [&](bool sm610) -> bool {
            const D3D_SHADER_MACRO defines[] = {{"USE_NRD", NrdDenoiser::IsCompiled() ? "1" : "0"},
                                                {"ENABLE_RAY_TELEMETRY", "0"},
                                                {"RTXGI_SHARC", "0"},
                                                {"NEURAL_GI_VISIBILITY", "0"},
                                                {"USE_SM610_RT_POSITIONS", sm610 ? "1" : "0"},
                                                {"REFLECTION_SER", "1"},
                                                {}};
            ComPtr<ID3DBlob> blob, errors;
            if (FAILED(D3DCompileFromFile(L"shader/hlsl/RayReflectionsCS.hlsl", defines,
                                          D3D_COMPILE_STANDARD_FILE_INCLUDE, "ReflectionRayGen",
                                          sm610 ? "lib_6_10" : "lib_6_9", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &blob,
                                          &errors)) ||
                !blob)
            {
                WriteGraphicsLog("DXR reflections SER: library compile failed (sm610=%u): %s\n",
                                 static_cast<unsigned>(sm610),
                                 errors ? static_cast<const char*>(errors->GetBufferPointer()) : "unknown");
                return false;
            }
            const D3D12_EXPORT_DESC exports[] = {
                {kRayGen, nullptr, D3D12_EXPORT_FLAG_NONE},
                {kGiRayGen, nullptr, D3D12_EXPORT_FLAG_NONE},
            };

            D3D12_DXIL_LIBRARY_DESC libraryDesc{};
            libraryDesc.DXILLibrary = CD3DX12_SHADER_BYTECODE(blob.Get());
            libraryDesc.NumExports = static_cast<UINT>(std::size(exports));
            libraryDesc.pExports = exports;

            // TraceRay を呼ばないので、ペイロードと再帰は最小値でよい。
            D3D12_RAYTRACING_SHADER_CONFIG shaderConfig{};
            shaderConfig.MaxPayloadSizeInBytes = 4;
            shaderConfig.MaxAttributeSizeInBytes = D3D12_RAYTRACING_MAX_ATTRIBUTE_SIZE_IN_BYTES;

            D3D12_GLOBAL_ROOT_SIGNATURE globalRoot{};
            globalRoot.pGlobalRootSignature = g_Root.Get();

            D3D12_RAYTRACING_PIPELINE_CONFIG pipelineConfig{};
            pipelineConfig.MaxTraceRecursionDepth = 1;

            const D3D12_STATE_SUBOBJECT subobjects[] = {
                {D3D12_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY, &libraryDesc},
                {D3D12_STATE_SUBOBJECT_TYPE_RAYTRACING_SHADER_CONFIG, &shaderConfig},
                {D3D12_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE, &globalRoot},
                {D3D12_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG, &pipelineConfig},
            };

            D3D12_STATE_OBJECT_DESC desc{};
            desc.Type = D3D12_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE;
            desc.NumSubobjects = static_cast<UINT>(std::size(subobjects));
            desc.pSubobjects = subobjects;

            ComPtr<ID3D12StateObject> state;
            if (FAILED(device5->CreateStateObject(&desc, IID_PPV_ARGS(&state))))
            {
                WriteGraphicsLog("DXR reflections SER: CreateStateObject failed (sm610=%u)\n",
                                 static_cast<unsigned>(sm610));
                return false;
            }
            ComPtr<ID3D12StateObjectProperties> properties;
            const bool hasProperties = SUCCEEDED(state.As(&properties));
            const void* identifier = hasProperties ? properties->GetShaderIdentifier(kRayGen) : nullptr;
            const void* giIdentifier = hasProperties ? properties->GetShaderIdentifier(kGiRayGen) : nullptr;
            // レコード表：[0] 反射（ReflectionRayGen）、[kSerGiRecordOffset] GI（GiRayGen）
            BYTE records[2 * D3D12_RAYTRACING_SHADER_TABLE_BYTE_ALIGNMENT]{};
            if (identifier)
            {
                memcpy(records, identifier, D3D12_SHADER_IDENTIFIER_SIZE_IN_BYTES);
            }
            if (giIdentifier)
            {
                memcpy(records + kSerGiRecordOffset, giIdentifier, D3D12_SHADER_IDENTIFIER_SIZE_IN_BYTES);
            }
            if (!identifier || !giIdentifier || !EnsureUpload(g_SerRayGenTable, sizeof(records)) ||
                !Upload(g_SerRayGenTable.Get(), records, sizeof(records)))
            {
                g_SerRayGenTable.Reset();
                return false;
            }
            g_SerTrace = state;
            WriteGraphicsLog("DXR reflections/GI SER: enabled (%s)\n", sm610 ? "lib_6_10" : "lib_6_9");
            return true;
        };
        return (caps.ShaderModel610 && tryCreate(true)) || tryCreate(false);
    }

    bool EnsureNeuralGiVisibility(bool telemetry)
    {
        const size_t variant = telemetry ? 1 : 0;
        if (!g_NeuralGiTried[variant])
        {
            g_NeuralGiTried[variant] = true;
            if ((!g_NeuralGiClear && !CompileRadiancePipeline("ClearNeuralGiVisibility", g_NeuralGiClear,
                                                              false, false, true)) ||
                !CompileRadiancePipeline("TraceDiffuse", g_NeuralGiTrace[variant], telemetry, false, true))
            {
                WriteGraphicsLog("DXR GI: neural visibility pipelines unavailable\n");
                return false;
            }
            if (!g_NeuralGiCells)
            {
                const auto heap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_DEFAULT);
                const auto desc = CD3DX12_RESOURCE_DESC::Buffer(NEURAL_GI_CELL_COUNT * NEURAL_GI_CELL_BYTES,
                                                               D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
                const auto state = D3D12FixBufferState(&heap, &desc, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                if (FAILED(g_Device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, state, nullptr,
                                                              IID_PPV_ARGS(&g_NeuralGiCells))))
                {
                    WriteGraphicsLog("DXR GI: neural visibility buffer allocation failed\n");
                    return false;
                }
                g_NeuralGiCells->SetName(L"Neural GI Visibility Cells");
            }
        }
        return g_NeuralGiTrace[variant] && g_NeuralGiClear && g_NeuralGiCells;
    }

    bool EnsureSharcPipelines()
    {
        if (!g_SharcPipelinesTried)
        {
            g_SharcPipelinesTried = true;
            if (Shader16Bit::IsAvailable())
            {
                CompileRadiancePipeline("TraceDiffuse", g_SharcTrace, false, true);
                CompileRadiancePipeline("ResolveRadianceCache", g_SharcResolve, false, true);
                CompileRadiancePipeline("ClearRadianceCache", g_SharcClear, false, true);
            }
            WriteGraphicsLog("RTXGI SHaRC: ready=%u native16=%u capacity=%u cacheBytes=%llu\n",
                             static_cast<UINT>(g_SharcTrace && g_SharcResolve && g_SharcClear),
                             static_cast<UINT>(Shader16Bit::IsAvailable()), kCacheCapacity,
                             static_cast<unsigned long long>(kCacheCapacity) * 44);
        }
        return g_SharcTrace && g_SharcResolve && g_SharcClear;
    }

    bool EnsureTelemetryPipelines()
    {
        if (!g_TelemetryPipelinesTried)
        {
            g_TelemetryPipelinesTried = true;
            if (!CompileRadiancePipeline("main", g_TraceTelemetry, true) ||
                !CompileRadiancePipeline("TraceDiffuse", g_GiTraceTelemetry, true) ||
                (g_ReSTIRSpatial && !CompileRadiancePipeline("ReSTIRSpatial", g_ReSTIRSpatialTelemetry, true)) ||
                (g_LumenBounds && (!CompileRadiancePipeline("LumenCapture", g_LumenCaptureTelemetry, true) ||
                                   !CompileRadiancePipeline("LumenUpdateLighting", g_LumenLightingTelemetry, true) ||
                                   !CompileRadiancePipeline("LumenTraceProbes", g_LumenGatherTelemetry, true))))
            {
                g_TraceTelemetry.Reset();
                g_GiTraceTelemetry.Reset();
                g_ReSTIRSpatialTelemetry.Reset();
                WriteGraphicsLog("Ray telemetry: radiance counter variant unavailable; keeping normal shaders\n");
            }
        }
        return g_TraceTelemetry && g_GiTraceTelemetry;
    }

    void Transition(ID3D12GraphicsCommandList* commands, ID3D12Resource* resource, D3D12_RESOURCE_STATES before,
                    D3D12_RESOURCE_STATES after)
    {
        if (!resource || before == after)
        {
            return;
        }
        const auto barrier = CD3DX12_RESOURCE_BARRIER::Transition(resource, before, after);
        commands->ResourceBarrier(1, &barrier);
    }

    void TransitionPair(ID3D12GraphicsCommandList* commands, ID3D12Resource* first, D3D12_RESOURCE_STATES firstBefore,
                        D3D12_RESOURCE_STATES firstAfter, ID3D12Resource* second, D3D12_RESOURCE_STATES secondBefore,
                        D3D12_RESOURCE_STATES secondAfter)
    {
        D3D12_RESOURCE_BARRIER barriers[2];
        UINT count = 0;
        if (first && firstBefore != firstAfter)
        {
            barriers[count] = CD3DX12_RESOURCE_BARRIER::Transition(first, firstBefore, firstAfter);
            ++count;
        }
        if (second && secondBefore != secondAfter)
        {
            barriers[count] = CD3DX12_RESOURCE_BARRIER::Transition(second, secondBefore, secondAfter);
            ++count;
        }
        if (count != 0)
        {
            commands->ResourceBarrier(count, barriers);
        }
    }
} // 名前空間

bool RayReflections::Initialize(ID3D12Device* device, ID3D12DescriptorHeap* engineHeap, UINT increment)
{
    g_Device = device;
    g_EngineHeap = engineHeap;
    g_Increment = increment;
    CD3DX12_DESCRIPTOR_RANGE ranges[19];
    ranges[0].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 4, 1);
    ranges[1].Init(D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 2, 0);
    for (UINT i = 2; i < 6; ++i)
    {
        ranges[i].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, kMaximumMeshes, 0, i - 1);
    }
    ranges[6].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 2, 0, 6);    // スカイビュー LUT
    ranges[7].Init(D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 4, 0, 7);    // 放射輝度キャッシュ
    ranges[8].Init(D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 2, 0, 8, 0); // ReSTIR リザーバー
    ranges[9].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 8, 2); // 速度
    ranges[10].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 2, 0, 10);
    ranges[11].Init(D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0, 10);
    ranges[12].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 3, 0, 11, 0);
    ranges[13].Init(D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 11, 0, 11, 3);
    ranges[14].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, kMaximumMeshes, 0, 12); // POM の高さマップ
    ranges[15].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 2, 6);                // 雲のパノラマ
    ranges[16].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 2, 31); // CloudBaseNoise / CloudDetailNoise
    ranges[17].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 37); // CloudSunVolume
    ranges[18].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, kMaterialTextureCount, 0, 13); // マテリアルグラフのテクスチャ表
    static_assert(kCloudPanoramaRootParameter == kNeuralGiRootParameter + 1);
    static_assert(kMaterialTextureRootParameter == kCloudPanoramaRootParameter + 1);
    CD3DX12_ROOT_PARAMETER parameters[kCloudConstantsRootParameter + 1];
    parameters[0].InitAsShaderResourceView(25);
    parameters[1].InitAsShaderResourceView(0);
    parameters[2].InitAsConstantBufferView(6);
    parameters[3].InitAsConstantBufferView(1);
    parameters[4].InitAsConstantBufferView(5);
    for (UINT i = 0; i < 5; ++i)
    {
        parameters[5 + i].InitAsDescriptorTable(1, &ranges[i]);
    }
    parameters[10].InitAsShaderResourceView(5);
    parameters[11].InitAsDescriptorTable(1, &ranges[5]);
    parameters[12].InitAsShaderResourceView(6);
    parameters[13].InitAsDescriptorTable(1, &ranges[6]);
    parameters[14].InitAsDescriptorTable(1, &ranges[7]);
    parameters[15].InitAsDescriptorTable(2, &ranges[8]);
    parameters[16].InitAsUnorderedAccessView(0, 9);
    parameters[17].InitAsDescriptorTable(1, &ranges[10]);
    parameters[18].InitAsDescriptorTable(1, &ranges[11]);
    parameters[19].InitAsDescriptorTable(2, &ranges[12]);
    parameters[20].InitAsConstantBufferView(7);
    parameters[21].InitAsDescriptorTable(1, &ranges[14]);
    parameters[22].InitAsShaderResourceView(0, 15);
    parameters[23].InitAsUnorderedAccessView(0, 15);
    parameters[24].InitAsShaderResourceView(0, 16);
    parameters[kNeuralGiRootParameter].InitAsUnorderedAccessView(0, 17);
    parameters[kCloudPanoramaRootParameter].InitAsDescriptorTable(3, &ranges[15]);
    parameters[kMaterialTextureRootParameter].InitAsDescriptorTable(1, &ranges[18]);
    parameters[kCloudConstantsRootParameter].InitAsConstantBufferView(9);
    const CD3DX12_STATIC_SAMPLER_DESC samplers[] = {
        CD3DX12_STATIC_SAMPLER_DESC(3, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_WRAP,
                                    D3D12_TEXTURE_ADDRESS_MODE_WRAP, D3D12_TEXTURE_ADDRESS_MODE_WRAP),
        CD3DX12_STATIC_SAMPLER_DESC(0, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_WRAP,
                                    D3D12_TEXTURE_ADDRESS_MODE_WRAP, D3D12_TEXTURE_ADDRESS_MODE_WRAP),
        CD3DX12_STATIC_SAMPLER_DESC(1, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
                                    D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_TEXTURE_ADDRESS_MODE_CLAMP)};
    const CD3DX12_ROOT_SIGNATURE_DESC root(_countof(parameters), parameters, _countof(samplers), samplers);
    ComPtr<ID3DBlob> blob, errors;
    if (FAILED(D3D12SerializeRootSignature(&root, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &errors)) ||
        FAILED(PersistentPsoCache::CreateRootSignature(device, 0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&g_Root))))
    {
        g_Status = "ルートシグネチャ作成失敗（反射 / Realtime GI 無効）";
        if (errors)
        {
            g_LastShaderError = static_cast<const char*>(errors->GetBufferPointer());
        }
        WriteGraphicsLog("DXR reflection root signature failed: %s\n", g_LastShaderError.c_str());
        return false;
    }
    if (!g_AsyncPipelineCreation)
    {
        return CreateRadiancePipelines();
    }
    // 前回の作成がまだ続いていれば終わるのを待つ（実行中の std::thread への代入は std::terminate になる）。
    if (g_PipelineBuilder.joinable())
    {
        g_PipelineBuilder.join();
    }
    g_Status = kPipelinesPreparingStatus;
    g_PipelinesReady.store(false, std::memory_order_release);
    g_PipelineBuilder = std::thread([] {
        const auto startTime = std::chrono::steady_clock::now();
        const bool created = CreateRadiancePipelines();
        const double seconds =
            std::chrono::duration<double>(std::chrono::steady_clock::now() - startTime).count();
        if (created)
        {
            WriteGraphicsLog("DXR reflections/GI: background pipeline creation finished (%.1f s)\n", seconds);
        }
        else
        {
            WriteGraphicsLog("DXR reflections/GI: background pipeline creation failed (%.1f s)\n", seconds);
        }
        g_PipelinesReady.store(true, std::memory_order_release);
    });
    return true;
}

namespace
{
    // RayReflectionsCS の全パイプラインを作る（Initialize から直接、またはバックグラウンドのスレッドで呼ぶ）。
    // 必須のパイプラインが作れなければ false。
    bool CreateRadiancePipelines()
    {
        auto compile = [&](const char* entry, ComPtr<ID3D12PipelineState>& pipeline) {
            return CompileRadiancePipeline(entry, pipeline);
        };
        // 必須パイプラインを先に解決する。任意の放射輝度キャッシュと ReSTIR は失敗時に自身だけを無効化する。
        // 以前はその失敗で Compose / ComposeDiffuse も省略され、TraceDiffuse が動いているのに
        // NRD 経路に null パイプラインがバインドされたままになっていた。
        compile("CaptureAdaptiveGuide", g_AdaptiveCapture);
        const bool required =
            compile("main", g_Trace) && compile("TraceDiffuse", g_GiTrace) && compile("FilterDiffuse", g_GiFilter) &&
            (!NrdDenoiser::IsCompiled() || (compile("Compose", g_Compose) && compile("ComposeDiffuse", g_GiCompose)));
        if (!required)
        {
            g_Trace.Reset();
            g_GiTrace.Reset();
            g_GiFilter.Reset();
            g_Compose.Reset();
            g_GiCompose.Reset();
            g_Status = "RayReflectionsCS のコンパイル失敗（反射 / Realtime GI 無効）。ログを確認してください";
            return false;
        }
        // 任意：失敗してもコンピュート版の g_Trace で続行する。
        CreateSerTracePipeline();
        if (!compile("ResolveRadianceCache", g_CacheResolve) || !compile("ClearRadianceCache", g_CacheClear))
        {
            g_CacheResolve.Reset();
            g_CacheClear.Reset();
            g_Cache = {};
            WriteGraphicsLog("Realtime GI radiance cache unavailable; continuing without it\n");
        }
        if (!compile("ReSTIRTemporal", g_ReSTIRTemporal) || !compile("ReSTIRSpatial", g_ReSTIRSpatial))
        {
            g_ReSTIRTemporal.Reset();
            g_ReSTIRSpatial.Reset();
            WriteGraphicsLog("ReSTIR GI unavailable; continuing without it\n");
        }
        if (!compile("LumenBuildBounds", g_LumenBounds) || !compile("LumenCapture", g_LumenCapture) ||
            !compile("LumenClear", g_LumenClear) || !compile("LumenUpdateLighting", g_LumenLighting) ||
            !compile("LumenTraceProbes", g_LumenGather))
        {
            g_LumenBounds.Reset();
            WriteGraphicsLog("Lumen GI unavailable: %s\n", g_LastShaderError.c_str());
        }
        g_Status = "準備完了";
        return true;
    }
} // namespace

void RayReflections::SetAsyncPipelineCreation(bool enabled)
{
    g_AsyncPipelineCreation = enabled;
}

bool RayReflections::ArePipelinesPending()
{
    return !g_PipelinesReady.load(std::memory_order_acquire);
}

const char* RayReflections::GetStatus()
{
    if (ArePipelinesPending())
    {
        return kPipelinesPreparingStatus;
    }
    return g_Status;
}

const char* RayReflections::GetLastShaderError()
{
    if (ArePipelinesPending())
    {
        return "";
    }
    return g_LastShaderError.c_str();
}

UINT RayReflections::GetLumenResidentMeshes()
{
    return g_Lumen.ResidentMeshes();
}

UINT64 RayReflections::GetLumenMemoryBytes()
{
    return g_Lumen.MemoryBytes();
}

ID3D12Resource* RayReflections::GetLumenLightingResource()
{
    return g_Lumen.LightingResource();
}

void RayReflections::Shutdown()
{
    // バックグラウンドでのパイプライン作成中なら、終わるのを待ってから解放する（作成中の変数を解放しない）。
    if (g_PipelineBuilder.joinable())
    {
        g_PipelineBuilder.join();
    }
    g_Lumen.Reset();
    g_LumenBounds.Reset();
    g_LumenCapture.Reset();
    g_LumenClear.Reset();
    g_LumenLighting.Reset();
    g_LumenGather.Reset();
    g_LumenCaptureTelemetry.Reset();
    g_LumenLightingTelemetry.Reset();
    g_LumenGatherTelemetry.Reset();
    g_LumenWasEnabled = false;
    g_AdaptiveRadiance.Reset();
    g_AdaptiveGuide.Reset();
    g_AdaptiveCapture.Reset();
    g_AdaptiveValid = g_BudgetValid = false;

    g_TraceTelemetry.Reset();
    g_GiTraceTelemetry.Reset();
    g_ReSTIRSpatialTelemetry.Reset();
    g_TelemetryPipelinesTried = false;
    g_NeuralGiTrace[0].Reset();
    g_NeuralGiTrace[1].Reset();
    g_NeuralGiClear.Reset();
    g_NeuralGiCells.Reset();
    g_NeuralGiTried[0] = g_NeuralGiTried[1] = false;
    g_NeuralGiActive = false;
    g_OptixGi.reset();
    g_OptixReflections.reset();
    g_OptixGiActive = g_OptixReflectionActive = false;
    g_GiDenoiser.reset();
    g_GiTrace.Reset();
    g_GiCompose.Reset();
    g_GiFilter.Reset();
    g_CacheResolve.Reset();
    g_Status = "未初期化";
    g_ReSTIRTemporal.Reset();
    g_ReSTIRSpatial.Reset();
    g_Reservoirs[0].Reset();
    g_Reservoirs[1].Reset();
    g_ReservoirWidth = g_ReservoirHeight = 0;
    g_ReSTIRHistoryValid = false;
    g_CacheClear.Reset();
    g_Cache = {};
    g_CacheWasEnabled = false;
    g_SharcTrace.Reset();
    g_SharcTraceTelemetry.Reset();
    g_SharcResolve.Reset();
    g_SharcClear.Reset();
    g_SharcPipelinesTried = false;
    g_SharcPreviousCamera = {};
    g_GiActive = g_GiHistoryValid = false;
    g_GiEmissionSignature = 0;
    g_GiEmissionStableFrames = kGiEmissionRestartQuietFrames;
    g_GiWidth = g_GiHeight = 0;
    g_Denoiser.reset();
    g_Frames = {};
    g_Shared = {};
    g_SerTrace.Reset();
    g_SerRayGenTable.Reset();
    g_Root.Reset();
    g_Trace.Reset();
    g_Compose.Reset();
    g_Device.Reset();
    g_EngineHeap.Reset();
    g_Width = g_Height = g_Dispatches = 0;
    g_ReflectionSampling = {};
    g_HistoryValid = false;
}

void RayReflections::ReleaseInactiveResources()
{
    if (!g_Device || !GpuMemoryBudget::Options.Enabled || !GpuMemoryBudget::Options.ReleaseInactive)
    {
        return;
    }
    const auto& settings = Raytracing::GetSettings();
    const bool reflection = Raytracing::ReflectionsRequested();
    const bool gi = RendererSettings::GetRealtimeGiEnabled(); // RT の ON/OFF とは独立
    const bool lumen = gi && RendererSettings::GetLumenEnabled();
    const bool reservoir = gi && !lumen && RenderQuality::GetGiResamplingMode() != 0;
    const bool cache =
        gi && (lumen || RendererSettings::GetRtxgiEnabled() || RendererSettings::GetGiRadianceCacheEnabled());
    const bool optix = settings.Denoise && settings.RadianceDenoiser == Raytracing::DenoiserType::Optix &&
                       OptixDenoiser::IsAvailable();
    const bool nrd = settings.Denoise && !optix;
    const bool releaseReflection = !reflection && (g_Shared.Noisy || g_Shared.Result);
    const bool releaseGi = !gi && (g_Shared.GiNoisy || g_Shared.GiResult);
    const bool releaseReservoir = !reservoir && g_Reservoirs[0];
    const bool releaseCache = !cache && g_Cache.Keys;
    const bool releaseLumen = !lumen && g_Lumen.MemoryBytes() != 0;
    const bool releaseDenoisers = ((!reflection || !nrd) && g_Denoiser) || ((!gi || !nrd) && g_GiDenoiser) ||
                                  ((!reflection || !optix) && g_OptixReflections) || ((!gi || !optix) && g_OptixGi);
    const bool releaseAdaptive = (!reflection || lumen) && g_AdaptiveRadiance;
    if (!(releaseReflection || releaseGi || releaseReservoir || releaseCache || releaseLumen || releaseDenoisers ||
          releaseAdaptive) ||
        !GraphicsDevice::WaitForGpuIdle())
    {
        return;
    }
    if (releaseReflection)
    {
        g_Shared.Noisy.Reset();
        g_Shared.Result.Reset();
        g_ReflectionSampling = {};
        g_HistoryValid = false;
    }
    if (releaseGi)
    {
        g_Shared.GiNoisy.Reset();
        g_Shared.GiResult.Reset();
        g_GiActive = g_GiHistoryValid = false;
    }
    for (auto& frame : g_Frames)
    {
        if (!reflection)
        {
            frame.Noisy.Reset();
            frame.Result.Reset();
        }
        if (!gi)
        {
            frame.GiNoisy.Reset();
            frame.GiResult.Reset();
        }
        if (!reflection && !gi)
        {
            frame = {};
        }
    }
    if (releaseReservoir)
    {
        g_Reservoirs[0].Reset();
        g_Reservoirs[1].Reset();
        g_ReservoirWidth = g_ReservoirHeight = 0;
        g_ReSTIRHistoryValid = false;
    }
    if (releaseCache)
    {
        g_Cache = {};
        g_CacheWasEnabled = false;
    }
    if (releaseLumen)
    {
        g_Lumen.Reset();
        g_LumenWasEnabled = false;
    }
    if (releaseAdaptive)
    {
        g_AdaptiveRadiance.Reset();
        g_AdaptiveGuide.Reset();
        g_AdaptiveValid = false;
    }
    if (!reflection || !nrd)
    {
        g_Denoiser.reset();
        g_Width = g_Height = 0;
        g_HistoryValid = false;
    }
    if (!gi || !nrd)
    {
        g_GiDenoiser.reset();
        g_GiWidth = g_GiHeight = 0;
        g_GiHistoryValid = false;
    }
    if (!reflection || !optix)
    {
        g_OptixReflections.reset();
    }
    if (!gi || !optix)
    {
        g_OptixGi.reset();
    }
}

bool RayReflections::Execute(ID3D12GraphicsCommandList* commands, ID3D12Resource* scene,
                             const vector<RaytracingGeometry>& geometry, const NrdFrame& nrdFrame,
                             const array<ComPtr<ID3D12Resource>, 4>& guides, bool denoise)
{
    RenderProfiler::ScopedEvent preparationProfile("DXR Radiance Setup", commands);
    g_Dispatches = 0;
    g_ReflectionSampling = {};
    g_OptixGiActive = g_OptixReflectionActive = false;
    g_GiActive = false;
    if (ArePipelinesPending())
    {
        return false; // バックグラウンドで作成中。g_Status もパイプラインもまだ読まない。
    }
    if (g_PipelineBuilder.joinable())
    {
        g_PipelineBuilder.join(); // 作成は終わっているので、すぐ戻る
    }
    if (!g_Trace || !g_GiTrace || !g_GiFilter)
    {
        g_Status = "パイプライン未作成（反射 / Realtime GI 無効）";
        return false;
    }
    if (!commands || !scene)
    {
        g_Status = "TLAS がありません";
        return false;
    }
    if (geometry.empty())
    {
        g_Status = "レイトレース対象のメッシュがありません";
        return false;
    }
    const UINT slot = nrdFrame.FrameIndex % kFrames;
    g_LastFrame = slot;
    auto* depth = RenderTargets::GetGBufferResource(GBufferType::DEPTH);
    auto* normal = RenderTargets::GetGBufferResource(GBufferType::NORMAL);
    auto* material = RenderTargets::GetGBufferResource(GBufferType::MATERIAL);
    if (!depth || !normal || !material)
    {
        return false;
    }
    const auto extent = depth->GetDesc();
    auto& frame = g_Frames[slot];
    if (!EnsureFrame(frame, slot, static_cast<UINT>(extent.Width), extent.Height))
    {
        g_Status = "GI / 反射のテクスチャ確保に失敗";
        return false;
    }
    g_Status = RendererSettings::GetRealtimeGiEnabled() ? "Realtime GI 準備中" : "反射のみ動作中";
    const bool instrumented = RayTelemetry::IsCollecting() && EnsureTelemetryPipelines();
    RayTelemetry::Data().RecordProvider(RayTelemetry::Radiance, instrumented);
    frame.Geometry = geometry;
    const UINT count = static_cast<UINT>((min)(geometry.size(), static_cast<size_t>(kMaximumMeshes)));
    static vector<MeshConstants> meshes;
    static vector<UINT> emitters;
    static unordered_map<ID3D12Resource*, D3D12_RESOURCE_STATES> sampledResources;
    static vector<D3D12_RESOURCE_BARRIER> enterBarriers;
    static vector<D3D12_RESOURCE_BARRIER> exitBarriers;
    meshes.resize(count);
    emitters.clear();
    sampledResources.clear();
    if (sampledResources.bucket_count() < count / 2 + 16)
    {
        sampledResources.reserve(count / 2 + 16);
    }
    const auto trackSampledResource = [&](ID3D12Resource* resource, D3D12_RESOURCE_STATES state) {
        if (resource && (state & D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) == 0)
        {
            sampledResources.emplace(resource, state);
        }
    };
    if (frame.Descriptors.size() < count)
    {
        frame.Descriptors.resize(count);
    }
    trackSampledResource(depth, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    trackSampledResource(normal, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    trackSampledResource(material, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    ID3D12Resource* velocity = RenderTargets::GetGBufferResource(GBufferType::VELOCITY);
    trackSampledResource(velocity, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    for (UINT i = 0; i < count; ++i)
    {
        const auto& geometry = frame.Geometry[i];
        auto& mesh = meshes[i];
        const XMMATRIX world = XMLoadFloat4x4(&geometry.World);
        XMStoreFloat4x4(&mesh.World, XMMatrixTranspose(world));
        XMStoreFloat4x4(&mesh.NormalToWorld, XMMatrixInverse(nullptr, world));
        UINT indexBitWidth = 0;
        if (geometry.Indices)
        {
            indexBitWidth = 32;
            if (geometry.IndexView.Format == DXGI_FORMAT_R16_UINT)
            {
                indexBitWidth = 16;
            }
        }
        mesh.Layout = {
            geometry.VertexView.StrideInBytes, indexBitWidth,
            static_cast<UINT>(geometry.VertexView.BufferLocation - geometry.Vertices->GetGPUVirtualAddress()),
            geometry.Indices
                ? static_cast<UINT>(geometry.IndexView.BufferLocation - geometry.Indices->GetGPUVirtualAddress())
                : 0u};
        // w = POM の深さ（UV 単位、0 で無効）。
        mesh.Material = {geometry.Roughness, geometry.Metallic, static_cast<float>(geometry.Texture != nullptr),
                         geometry.ParallaxDepth};
        mesh.Noise = geometry.Noise;
        mesh.NoiseSurface = {geometry.NoiseNormalScale, geometry.Fresnel, 0.0f, 0.0f};
        mesh.BaseColor = geometry.BaseColor;
        mesh.Emission = geometry.Emission;
        mesh.Graph = {};
        const int graphProgram =
            geometry.GraphProgramID - static_cast<int>(RendererState::g_kTEXTURE_SRV_START_INDEX);
        if (geometry.GraphProgramID >= 0 && graphProgram >= 0 && graphProgram < static_cast<int>(kMaterialTextureCount))
        {
            mesh.Graph = {static_cast<UINT>(graphProgram) + 1u, geometry.GraphSeed, geometry.GraphHasSeed ? 1u : 0u, 0u};
        }
        mesh.GraphBoundsCenter = {geometry.GraphBoundsCenter.x, geometry.GraphBoundsCenter.y,
                                  geometry.GraphBoundsCenter.z, 0.0f};
        mesh.GraphBoundsExtents = {geometry.GraphBoundsExtents.x, geometry.GraphBoundsExtents.y,
                                   geometry.GraphBoundsExtents.z, geometry.GraphHasBounds ? 1.0f : 0.0f};
        UINT triangleCount = geometry.IndexCount / 3;
        if (!geometry.Indices)
        {
            triangleCount = geometry.VertexView.SizeInBytes / geometry.VertexView.StrideInBytes / 3;
        }
        mesh.Surface = {triangleCount, static_cast<UINT>(geometry.EmissionTexture != nullptr),
                        static_cast<UINT>(geometry.HeightTexture != nullptr || geometry.Noise[2].Width != 0),
                        static_cast<UINT>(geometry.UsesAssetMaterial)};
        if (geometry.Emission.w > 0 && (geometry.Emission.x > 0 || geometry.Emission.y > 0 || geometry.Emission.z > 0))
        {
            emitters.push_back(i);
        }
        auto& record = frame.Descriptors[i];
        const UINT emissionMip = static_cast<UINT>(geometry.EmissionResidentMip);
        const UINT textureMip = static_cast<UINT>(geometry.TextureResidentMip);
        if (!record.Valid || record.Emission.Get() != geometry.EmissionTexture.Get() ||
            record.EmissionMip != emissionMip)
        {
            TextureSrv(geometry.EmissionTexture.Get(), Cpu(frame.Heap.Get(), kEmissionDescriptors + i),
                       geometry.EmissionResidentMip);
        }
        trackSampledResource(geometry.EmissionTexture.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        const UINT heightMip = static_cast<UINT>(geometry.HeightResidentMip);
        if (!record.Valid || record.Height.Get() != geometry.HeightTexture.Get() || record.HeightMip != heightMip)
        {
            TextureSrv(geometry.HeightTexture.Get(), Cpu(frame.Heap.Get(), kHeightDescriptors + i),
                       geometry.HeightResidentMip);
        }
        trackSampledResource(geometry.HeightTexture.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        if (!record.Valid || record.Vertices.Get() != geometry.Vertices.Get())
        {
            BufferSrv(geometry.Vertices.Get(), Cpu(frame.Heap.Get(), kVertexDescriptors + i));
        }
        if (!record.Valid || record.Indices.Get() != geometry.Indices.Get())
        {
            BufferSrv(geometry.Indices.Get(), Cpu(frame.Heap.Get(), kIndexDescriptors + i));
        }
        if (!record.Valid || record.Texture.Get() != geometry.Texture.Get() || record.TextureMip != textureMip)
        {
            if (geometry.Texture)
            {
                TextureSrv(geometry.Texture.Get(), Cpu(frame.Heap.Get(), kTextureDescriptors + i),
                           geometry.TextureResidentMip);
            }
            else
            {
                TextureSrv(nullptr, Cpu(frame.Heap.Get(), kTextureDescriptors + i));
            }
        }
        trackSampledResource(geometry.Texture.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        record.Vertices = geometry.Vertices;
        record.Indices = geometry.Indices;
        record.Texture = geometry.Texture;
        record.Emission = geometry.EmissionTexture;
        record.Height = geometry.HeightTexture;
        record.HeightMip = heightMip;
        record.TextureMip = textureMip;
        record.EmissionMip = emissionMip;
        record.Valid = true;
        trackSampledResource(geometry.Vertices.Get(), geometry.VertexState);
        trackSampledResource(geometry.Indices.Get(), geometry.IndexState);
    }
    WriteMaterialTextureTable(frame, frame.Geometry, trackSampledResource);
    if (!EnsureMappedUpload(frame.Meshes, meshes.size() * sizeof(MeshConstants)))
    {
        return false;
    }
    WriteMappedUpload(frame.Meshes, meshes.data(), meshes.size() * sizeof(MeshConstants));
    if (!EnsureMappedUpload(frame.Emitters, (max)(size_t(4), emitters.size() * sizeof(UINT))))
    {
        return false;
    }
    WriteMappedUpload(frame.Emitters, emitters.data(), emitters.size() * sizeof(UINT));
    FrameConstants constants;
    static vector<ReflectionLight> lights;
    lights.clear();
    if (lights.capacity() < RendererState::g_kMAX_SHADER_LIGHTS)
    {
        lights.reserve(RendererState::g_kMAX_SHADER_LIGHTS);
    }
    // 負荷削減：反射・GI のヒット点で評価するライトは上限 160 灯。以前は ECS の並び順で先頭から取っていたので、
    // ライトが多いシーンでは遠いライトが枠を使い切っていた。カメラから近い（影響範囲の表面までの距離が短い）順に選ぶ
    static vector<pair<float, EntityID>> reflectionCandidates;
    reflectionCandidates.clear();
    {
        const EntityID shotCamera = Camera::GetCameraEntity();
        const XMVECTOR cameraPosition = XMMatrixInverse(nullptr, XMLoadFloat4x4(&nrdFrame.View)).r[3];
        for (EntityID entity : World::GetView<LightComponent, TransformComponent>())
        {
            const auto& light = ComponentManager::GetComponentUnchecked<LightComponent>(entity);
            if (!light.IsActiveForCamera(shotCamera) || !light.AffectsOpaque ||
                light.RenderMode != LightRenderMode::Physical ||
                light.Intensity <= 0)
            {
                continue;
            }
            float key = -1.0f;
            if (light.Type != LightType::Directional)
            {
                const auto& position = ComponentManager::GetComponentUnchecked<TransformComponent>(entity).Position;
                key = (std::max)(XMVectorGetX(
                                     XMVector3Length(XMVectorSubtract(XMLoadFloat3(&position), cameraPosition))) -
                                     LightInfluenceRadius(light),
                                 0.0f);
            }
            reflectionCandidates.emplace_back(key, entity);
        }
        // 負荷削減：ヒット点ではライトをループで全評価するので、灯数がそのまま反射 / GI のコストになる
        const size_t hitLights = static_cast<size_t>(std::clamp(RenderCulling::GetSettings().RayHitLights, 1,
                                                                static_cast<int>(RendererState::g_kMAX_SHADER_LIGHTS)));
        if (reflectionCandidates.size() > hitLights)
        {
            nth_element(reflectionCandidates.begin(), reflectionCandidates.begin() + hitLights,
                        reflectionCandidates.end());
            reflectionCandidates.resize(hitLights);
        }
    }
    // Match LightingResources: the hit list has its own order and may be truncated.
    const auto suns = World::GetView<SunComponent, LightComponent>();
    for (const auto& [distanceKey, entity] : reflectionCandidates)
    {
        const auto& light = ComponentManager::GetComponentUnchecked<LightComponent>(entity);
        const auto& transform = ComponentManager::GetComponentUnchecked<TransformComponent>(entity);
        XMFLOAT3 direction;
        XMStoreFloat3(&direction, XMVector3Normalize(XMLoadFloat3(&light.Direction)));
        ReflectionLight entry;
        entry.Direction = {direction.x, direction.y, direction.z, light.Range};
        entry.Color = {light.Color.x, light.Color.y, light.Color.z, light.Intensity * 1.35f};
        entry.PositionType = {transform.Position.x, transform.Position.y, transform.Position.z,
                              static_cast<float>(light.Type)};
        entry.Extras = PackLightExtra(light);
        entry.Flags.x = static_cast<UINT>(light.CastShadow && light.Type != LightType::Capsule);
        entry.Flags.y = static_cast<UINT>(light.Type == LightType::Directional && !suns.empty() && entity == *suns.begin());
        entry.Flags.z = std::bit_cast<UINT>(PackLightChannelsAndSpecular(light));
        lights.push_back(entry);
    }
    if (!EnsureMappedUpload(frame.Lights, (max)(sizeof(ReflectionLight), lights.size() * sizeof(ReflectionLight))))
    {
        return false;
    }
    WriteMappedUpload(frame.Lights, lights.data(), lights.size() * sizeof(ReflectionLight));
    const XMMATRIX view = XMLoadFloat4x4(&nrdFrame.View);
    XMMATRIX projection = XMLoadFloat4x4(&nrdFrame.Projection);
    // このフレームの GBuffer が使ったジッターを復元する。
    XMFLOAT4X4 jittered;
    XMStoreFloat4x4(&jittered, projection);
    SceneDepth::SetProjectionJitter(jittered,
        {-nrdFrame.Jitter.x * 2 / frame.Width, nrdFrame.Jitter.y * 2 / frame.Height});
    projection = XMLoadFloat4x4(&jittered);
    XMStoreFloat4x4(&constants.InvViewProjection, XMMatrixTranspose(XMMatrixInverse(nullptr, view * projection)));
    XMStoreFloat4x4(&constants.View, XMMatrixTranspose(view));
    XMStoreFloat4x4(&constants.ViewProjection, XMMatrixTranspose(view * projection));
    XMStoreFloat4(&constants.Camera, XMMatrixInverse(nullptr, view).r[3]);
    constants.Camera.w = nrdFrame.Range;
    constants.Extent = {frame.Width, frame.Height, nrdFrame.Sequence, static_cast<UINT>(lights.size())};
    const float inputScale = float(frame.Width) / float((std::max)(1u, GraphicsDevice::GetWidth()));
    constants.Stability = {Raytracing::GetSettings().StableSampling ? 1.f : 0.f, inputScale, 0, 0};
    // 動きのガイドでは、静止メッシュの発光輝度の変化を検出できない。
    // 発光マテリアルや発光体の変換が変わったら、この信号だけを再開する。
    uint64_t emissionSignature = 14695981039346656037ull;
    for (UINT emitter : emitters)
    {
        const auto& source = frame.Geometry[emitter];
        HashEmission(emissionSignature, &emitter, sizeof(emitter));
        HashEmission(emissionSignature, &source.Emission, sizeof(source.Emission));
        HashEmission(emissionSignature, &source.World, sizeof(source.World));
        const auto texture = reinterpret_cast<uintptr_t>(source.EmissionTexture.Get());
        HashEmission(emissionSignature, &texture, sizeof(texture));
        HashEmission(emissionSignature, &source.EmissionRevision, sizeof(source.EmissionRevision));
    }
    const float giDistance = RendererSettings::GetGiDistance();
    HashEmission(emissionSignature, &giDistance, sizeof(giDistance));
    if (emissionSignature != g_GiEmissionSignature)
    {
        // 切り替え、新規マテリアル、瞬間移動など離散的な変更では履歴を1回リセットする。
        // 連続アニメーションでは毎フレームシグネチャが変わる。毎回リセットすると REBLUR が常に
        // 0.5 rpp のままでちらつくため、その場合は NRD のアンチラグに任せる。
        if (g_GiEmissionStableFrames >= kGiEmissionRestartQuietFrames)
        {
            g_GiHistoryValid = false;
        }
        g_GiEmissionSignature = emissionSignature;
        g_GiEmissionStableFrames = 0;
    }
    else if (g_GiEmissionStableFrames < kGiEmissionRestartQuietFrames)
    {
        ++g_GiEmissionStableFrames;
    }
    const bool useOptix = denoise && Raytracing::GetSettings().RadianceDenoiser == Raytracing::DenoiserType::Optix &&
                          OptixDenoiser::IsAvailable();
    const bool useNrdRadiance = denoise && !useOptix && NrdDenoiser::IsCompiled() && guides[0] && guides[1] && guides[2];
    constants.GiParameters = {giDistance, RendererSettings::GetRealtimeGiIntensity(),
                              static_cast<float>(useNrdRadiance), static_cast<float>(emitters.size())};
    const bool lumenRequested = RendererSettings::GetLumenEnabled();
    bool sharc = RendererSettings::GetRtxgiEnabled() && EnsureSharcPipelines();
    if (sharc && RayTelemetry::Requested() && !g_SharcTraceTelemetry)
    {
        sharc = CompileRadiancePipeline("TraceDiffuse", g_SharcTraceTelemetry, true, true);
    }
    const bool cacheBackendChanged = g_Cache.Sharc != sharc;
    if (cacheBackendChanged)
    {
        // Descriptors in older frame slots still refer to these buffers.
        if (!GraphicsDevice::WaitForGpuIdle())
        {
            return false;
        }
        g_Cache = {};
        g_CacheWasEnabled = false;
        g_GiHistoryValid = false;
        g_ReSTIRHistoryValid = false;
        g_BudgetValid = false;
    }
    constants.SharcPreviousCamera = g_SharcPreviousCamera;
    if (cacheBackendChanged || nrdFrame.ResetHistory)
    {
        constants.SharcPreviousCamera = constants.Camera;
    }
    g_SharcPreviousCamera = constants.Camera;
    {
        float cloudHeight = 0.0f;
        const bool cloudParallax = CloudRenderer::GetReflectionCloudHeight(cloudHeight);
        constants.CloudParallax = {cloudHeight, cloudParallax ? 1.0f : 0.0f, 0.0f, 0.0f};
    }
    // Lumen のワールド空間放射輝度キャッシュは常にハッシュグリッドを使う（キー空間をソルトで分離）。
    const bool cacheEnabled = RendererSettings::GetRealtimeGiEnabled() &&
                              (sharc || lumenRequested || RendererSettings::GetGiRadianceCacheEnabled()) &&
                              (g_Cache.Keys || CreateRadianceCache(sharc)) && g_CacheResolve && g_CacheClear;
    if (sharc && !cacheEnabled)
    {
        g_Status = "RTXGI SHaRC キャッシュ確保失敗";
        return false;
    }
    if (sharc && nrdFrame.ResetHistory)
    {
        g_Cache.NeedsClear = true;
    }
    if (cacheEnabled && !g_CacheWasEnabled)
    {
        g_Cache.NeedsClear = true;
    }
    g_CacheWasEnabled = cacheEnabled;
    const auto& quality = RenderQuality::Get();
    const UINT reservoirWidth = useNrdRadiance ? (frame.Width + 1) / 2 : frame.Width;
    const bool restir = RendererSettings::GetRealtimeGiEnabled() && !lumenRequested && RenderQuality::GetGiResamplingMode() != 0 && velocity &&
                        g_ReSTIRTemporal && g_ReSTIRSpatial && EnsureReservoirs(reservoirWidth, frame.Height);
    // カメラ履歴が進んでも GI の記録が失敗したフレームは再利用できない。
    // 追跡距離が変わると、同じ方向でもヒットと空が入れ替わる。
    if (!restir || nrdFrame.ResetHistory || nrdFrame.Sequence != g_ReSTIRSequence + 1u ||
        giDistance != g_ReSTIRTraceDistance)
    {
        g_ReSTIRHistoryValid = false;
    }
    float resamplingMode = 0.0f;
    if (restir)
    {
        resamplingMode = static_cast<float>(RenderQuality::GetGiResamplingMode());
    }
    constants.ReSTIRParameters = {resamplingMode,
                                  static_cast<float>(std::clamp(quality.ReSTIRTemporalMaxM, 1, 64)),
                                  static_cast<float>(std::clamp(quality.ReSTIRSpatialSamples, 0, 16)),
                                  std::clamp(quality.ReSTIRSpatialRadius, 1.0f, 64.0f)};
    // 反射の半解像度（チェッカーボード）：NRD で復元できるときだけ
    const bool reflectionCheckerboard = RenderCulling::GetSettings().ReflectionCheckerboard && useNrdRadiance;
    g_ReflectionCheckerboard = reflectionCheckerboard;
    g_ReflectionSampling = {frame.Width, frame.Height, nrdFrame.Sequence, reflectionCheckerboard};
    constants.ReSTIRState = {
        g_ReSTIRHistoryValid ? 1u : 0u, reservoirWidth, quality.ReSTIRSpatialVisibility ? 1u : 0u,
        static_cast<UINT>(std::clamp(RenderCulling::GetSettings().ReflectionRoughnessCutoff, 0.0f, 1.0f) * 1000.0f +
                          0.5f) |
            (reflectionCheckerboard ? 0x10000u : 0u)};
    constants.CacheParameters = {cacheEnabled ? 1.0f : 0.0f, RendererSettings::GetGiRadianceCacheCellSize(),
                                 static_cast<float>(kCacheCapacity),
                                 static_cast<float>(RendererSettings::GetGiRadianceCacheHistory())};
    static const bool adaptiveRequested = ReadEnvironmentFlagOnce("DX12_ADAPTIVE_REFLECTIONS");
    // 以前は環境変数でしか有効にできなかった。設定（既定 ON）から有効化する。環境変数でも強制できる
    static const bool budgetForced = ReadEnvironmentFlagOnce("DX12_GI_UPDATE_BUDGET");
    const bool budgetRequested = budgetForced || RendererSettings::GetGiUpdateBudgetEnabled();
    const bool neuralReflection = Raytracing::NeuralRaySamplingEnabled();
    // チェッカーボードでは直前フレームと追跡列が交互になり、静止面で1フレーム履歴を再利用できない。
    // NRD の復元はそのままにし、適応サンプリング用の履歴確保・コピー・ガイド生成を省く。
    const bool adaptive = (adaptiveRequested || neuralReflection) && !reflectionCheckerboard && !lumenRequested &&
                          velocity && g_AdaptiveCapture && Raytracing::ReflectionsRequested() &&
                          EnsureAdaptiveHistory(frame.Width, frame.Height);
    uint64_t signature = 1469598103934665603ull;
    for (const auto& entry : geometry)
    {
        HashEmission(signature, &entry.World, sizeof(entry.World));
        HashEmission(signature, &entry.BaseColor, sizeof(entry.BaseColor));
        HashEmission(signature, &entry.Emission, sizeof(entry.Emission));
        HashEmission(signature, &entry.Roughness, sizeof(entry.Roughness));
        HashEmission(signature, &entry.Metallic, sizeof(entry.Metallic));
        HashEmission(signature, &entry.Fresnel, sizeof(entry.Fresnel));
        HashEmission(signature, &entry.VertexView, sizeof(entry.VertexView));
        HashEmission(signature, &entry.IndexView, sizeof(entry.IndexView));
        const auto texture = entry.Texture.Get();
        const auto emission = entry.EmissionTexture.Get();
        HashEmission(signature, &texture, sizeof(texture));
        HashEmission(signature, &emission, sizeof(emission));
        HashEmission(signature, &entry.EmissionRevision, sizeof(entry.EmissionRevision));
        HashEmission(signature, &entry.TextureResidentMip, sizeof(entry.TextureResidentMip));
        const auto height = entry.HeightTexture.Get();
        HashEmission(signature, &height, sizeof(height));
        HashEmission(signature, &entry.ParallaxDepth, sizeof(entry.ParallaxDepth));
        HashEmission(signature, entry.Noise.data(), sizeof(entry.Noise));
        HashEmission(signature, &entry.NoiseNormalScale, sizeof(entry.NoiseNormalScale));
        if (entry.Deforming)
        {
            HashEmission(signature, &nrdFrame.Sequence, sizeof(nrdFrame.Sequence));
        }
    }
    if (!lights.empty())
    {
        // nth_element may reorder the same nearest lights as the camera moves.
        // Canonicalize only the scene signature, not the upload: neural visibility
        // keys and its separate signature below depend on the actual light slots.
        std::array<UINT, RendererState::g_kMAX_SHADER_LIGHTS> order;
        const auto end = order.begin() + lights.size();
        std::iota(order.begin(), end, 0u);
        std::sort(order.begin(), end, [](UINT a, UINT b) {
            return reflectionCandidates[a].second < reflectionCandidates[b].second;
        });
        for (auto it = order.begin(); it != end; ++it)
        {
            // A zero-extended ID goes through the same 8-byte mixer as the payload.
            const uint64_t entity = reflectionCandidates[*it].second;
            HashEmission(signature, &entity, sizeof(entity));
            HashEmission(signature, &lights[*it], sizeof(ReflectionLight));
        }
    }
    HashEmission(signature, &nrdFrame.LightDirection, sizeof(nrdFrame.LightDirection));
    HashEmission(signature, &giDistance, sizeof(giDistance));
    const auto& atmosphere = Atmosphere::GetParameters();
    HashEmission(signature, &atmosphere, sizeof(atmosphere));
    const auto& skySettings = AtmosphereLut::GetSettings();
    HashEmission(signature, &skySettings, sizeof(skySettings));
    const bool lumenChanged = signature != g_LumenSignature;
    // Only recent changes to the reflected scene need miss recovery. A cold
    // start, a cut, or a frame gap has no useful reflection history to correct.
    if (!g_HistoryValid || nrdFrame.ResetHistory || nrdFrame.Sequence != g_LumenSequence + 1u)
    {
        g_ReflectionRecoveryFrames = 0;
    }
    else if (lumenChanged)
    {
        g_ReflectionRecoveryFrames = 8;
    }
    else if (g_ReflectionRecoveryFrames > 0)
    {
        --g_ReflectionRecoveryFrames;
    }
    constants.Stability.z = (std::min)(1.f, .25f * g_ReflectionRecoveryFrames);
    const bool lumenDiscreteChange = Lumen::LightingChangeRequiresReset(lumenChanged, g_LumenQuietFrames);
    g_LumenQuietFrames = lumenChanged ? 0 : (std::min)(g_LumenQuietFrames + 1, 8u);
    const UINT hardResetReasons = TemporalHistory::FirstFrame | TemporalHistory::FrameGap |
                                  TemporalHistory::CameraChanged | TemporalHistory::ResolutionChanged |
                                  TemporalHistory::ConfigurationChanged;
    const bool lumenReset = !g_LumenWasEnabled || lumenDiscreteChange ||
                            (nrdFrame.HistoryResetReasons & hardResetReasons) != 0 ||
                            nrdFrame.Sequence != g_LumenSequence + 1;
    const XMFLOAT3 lumenCamera{constants.Camera.x, constants.Camera.y, constants.Camera.z};
    if (lumenRequested && (lumenChanged || !g_LumenWasEnabled))
    {
        g_Lumen.NotifySceneChanged(nrdFrame.Sequence);
    }
    const bool lumen =
        lumenRequested && g_LumenBounds &&
        g_Lumen.Prepare(g_Device.Get(), slot, frame.Geometry, lumenCamera, frame.Width, frame.Height,
                        RendererSettings::GetLumenProbeSpacing(), RendererSettings::GetLumenCaptureBudget(),
                        RendererSettings::GetLumenLightingBudget(), RendererSettings::GetLumenDebugView(), lumenReset,
                        nrdFrame.Sequence, g_LumenQuietFrames < 8);
    if (lumenRequested && !lumen)
    {
        g_Status = "Lumen GI の初期化失敗。既存 DXR GI を使用中";
    }
    if (g_LumenWasEnabled != lumen || (lumen && lumenReset))
    {
        // キャッシュ済みのヒット放射輝度は、以前の照明とモードに対応する。
        g_Cache.NeedsClear = true;
        g_GiHistoryValid = false;
        g_HistoryValid = false;
    }
    if (lumen)
    {
        // ワールド放射輝度キャッシュ：物体やライトが動く間は短い履歴、静止時は長い履歴を使う。
        const float limit = g_LumenQuietFrames < 8 ? 4.0f : 16.0f;
        constants.CacheParameters.w = (std::min)(constants.CacheParameters.w, limit);
    }
    g_LumenWasEnabled = lumen;
    g_LumenSignature = signature;
    g_LumenSequence = nrdFrame.Sequence;
    if (!frame.DisabledConstants)
    {
        // Both optional subsystems use zero to disable work. Even a disabled b9
        // needs room for the entire cloud parameter block, not just one CBV page.
        const std::array<UINT8, CloudRenderer::kParameterStride> disabled{};
        static_assert(sizeof(LumenSurfaceCache::Constants) <= sizeof(disabled));
        if (!EnsureUpload(frame.DisabledConstants, sizeof(disabled)) ||
            !Upload(frame.DisabledConstants.Get(), disabled.data(), sizeof(disabled)))
        {
            return false;
        }
    }
    if (lumen || !frame.LumenDescriptorsInitialized || frame.LumenDescriptorsActive)
    {
        g_Lumen.WriteDescriptors(g_Device.Get(), slot, Cpu(frame.Heap.Get(), kLumenDescriptors), g_Increment);
        frame.LumenDescriptorsInitialized = true;
        frame.LumenDescriptorsActive = lumen;
    }
    const auto& raySettings = Raytracing::GetSettings();
    const bool neuralGiRequested = RendererSettings::GetGiMode() == GlobalIlluminationMode::Realtime &&
                                   Raytracing::NeuralGiVisibilityEnabled();
    uint64_t neuralSignature = 0;
    if (neuralGiRequested)
    {
        neuralSignature = 14695981039346656037ull;
        HashEmission(neuralSignature, &raySettings.NormalBias, sizeof(raySettings.NormalBias));
        HashEmission(neuralSignature, &raySettings.ShadowDistance, sizeof(raySettings.ShadowDistance));
        HashEmission(neuralSignature, &nrdFrame.LightDirection, sizeof(nrdFrame.LightDirection));
        for (const auto& light : lights)
        {
            HashEmission(neuralSignature, &light.Direction, sizeof(light.Direction));
            HashEmission(neuralSignature, &light.PositionType, sizeof(light.PositionType));
            HashEmission(neuralSignature, &light.Extras, sizeof(light.Extras));
            HashEmission(neuralSignature, &light.Flags, sizeof(light.Flags));
        }
        for (const auto& entry : geometry)
        {
            HashEmission(neuralSignature, &entry.SurfaceOwner, sizeof(entry.SurfaceOwner));
            HashEmission(neuralSignature, &entry.World, sizeof(entry.World));
            HashEmission(neuralSignature, &entry.VertexView, sizeof(entry.VertexView));
            HashEmission(neuralSignature, &entry.IndexView, sizeof(entry.IndexView));
            HashEmission(neuralSignature, &entry.IndexCount, sizeof(entry.IndexCount));
            HashEmission(neuralSignature, &entry.CastShadow, sizeof(entry.CastShadow));
            HashEmission(neuralSignature, &entry.SharedGeometryGeneration, sizeof(entry.SharedGeometryGeneration));
            if (entry.Deforming)
            {
                HashEmission(neuralSignature, &nrdFrame.Sequence, sizeof(nrdFrame.Sequence));
            }
        }
    }
    const bool neuralGiStable = neuralGiRequested && neuralSignature == g_NeuralGiSignature &&
                                nrdFrame.Sequence == g_NeuralGiSequence + 1u && !nrdFrame.ResetHistory;
    const bool neuralGi = neuralGiStable && EnsureNeuralGiVisibility(instrumented);
    const bool clearNeuralGi = neuralGi && !g_NeuralGiActive;
    if (neuralGi != g_NeuralGiActive)
    {
        if (cacheEnabled)
        {
            g_Cache.NeedsClear = true;
        }
        g_GiHistoryValid = false;
        g_ReSTIRHistoryValid = false;
        constants.ReSTIRState.x = 0;
    }
    const bool reuse = adaptive && g_AdaptiveValid && !nrdFrame.ResetHistory && g_AdaptiveSignature == signature &&
                       nrdFrame.Sequence == g_AdaptiveSequence + 1u;
    const bool budget = budgetRequested && !neuralGi && !sharc && cacheEnabled && !restir && velocity && g_BudgetValid &&
                        !nrdFrame.ResetHistory && g_BudgetSignature == signature &&
                        nrdFrame.Sequence == g_BudgetSequence + 1u;
    if (budgetRequested && cacheEnabled && (!g_BudgetValid || g_BudgetSignature != signature || nrdFrame.ResetHistory))
    {
        g_Cache.NeedsClear = true;
    }
    constants.AdaptiveSampling = {adaptive ? (neuralReflection ? 2.f : 1.f) : 0.f,
                                  reuse ? 1.f : 0.f, neuralReflection ? .38f : .2f, budget ? 4.f : 1.f};
    // Adaptive history stores the same raw RGBA for an inward sample and a black sky miss.
    // Keep that path consistent with replay, even on frames that refresh the sample.
    constants.Stability.w = useNrdRadiance && !adaptive ? 1.f : 0.f;
    g_BudgetSignature = signature;
    g_BudgetSequence = nrdFrame.Sequence;
    g_BudgetValid = budgetRequested && cacheEnabled && !restir;
    XMFLOAT4X4 previousProjection = nrdFrame.PreviousProjection;
    SceneDepth::SetProjectionJitter(previousProjection,
        {-nrdFrame.PreviousJitter.x * 2 / frame.Width, nrdFrame.PreviousJitter.y * 2 / frame.Height});
    XMStoreFloat4x4(&constants.AdaptivePreviousViewProjection,
                    XMMatrixTranspose(XMLoadFloat4x4(&nrdFrame.PreviousView) * XMLoadFloat4x4(&previousProjection)));
    TextureSrv(adaptive ? g_AdaptiveRadiance.Get() : nullptr, Cpu(frame.Heap.Get(), 14));
    TextureSrv(adaptive ? g_AdaptiveGuide.Get() : nullptr, Cpu(frame.Heap.Get(), 15));
    D3D12_UNORDERED_ACCESS_VIEW_DESC guide{};
    guide.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
    guide.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    g_Device->CreateUnorderedAccessView(adaptive ? g_AdaptiveGuide.Get() : nullptr, nullptr, &guide,
                                        Cpu(frame.Heap.Get(), 23));
    WriteMappedUpload(frame.Constants, &constants, sizeof(constants));
    enterBarriers.clear();
    exitBarriers.clear();
    if (enterBarriers.capacity() < sampledResources.size())
    {
        enterBarriers.reserve(sampledResources.size());
        exitBarriers.reserve(sampledResources.size());
    }
    for (auto [resource, state] : sampledResources)
    {
        enterBarriers.push_back(
            CD3DX12_RESOURCE_BARRIER::Transition(resource, state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE));
        exitBarriers.push_back(
            CD3DX12_RESOURCE_BARRIER::Transition(resource, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, state));
    }
    if (!enterBarriers.empty())
    {
        commands->ResourceBarrier(static_cast<UINT>(enterBarriers.size()), enterBarriers.data());
    }
    for (UINT i = 0; i < 3; ++i)
    {
        constexpr GBufferType guideTypes[] = {GBufferType::DEPTH, GBufferType::NORMAL, GBufferType::MATERIAL};
        const auto type = guideTypes[i];
        TextureSrv(RenderTargets::GetGBufferResource(type), Cpu(frame.Heap.Get(), i));
        TextureSrv(RenderTargets::GetGBufferResource(type), Cpu(frame.Heap.Get(), 8 + i));
    }
    TextureSrv(nullptr, Cpu(frame.Heap.Get(), 3));
    AtmosphereLut::WriteSrvs(g_Device.Get(), Cpu(frame.Heap.Get(), kSkyLutDescriptors),
                             Cpu(frame.Heap.Get(), kSkyLutDescriptors + 1));
    CloudRenderer::WriteReflectionPanoramaSrv(g_Device.Get(), Cpu(frame.Heap.Get(), kCloudPanoramaDescriptor));
    const auto cloudConstants =
        CloudRenderer::CopyFogResources(g_Device.Get(), Cpu(frame.Heap.Get(), kCloudNoiseDescriptors), slot);
    // The shared sun grid is already readable by both pixel and compute shaders.
    // A missing grid gets a typed null SRV; CloudSunSampling disables grid lookup in that case.
    D3D12_SHADER_RESOURCE_VIEW_DESC sunView{};
    sunView.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    sunView.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
    sunView.Format = DXGI_FORMAT_R16_FLOAT;
    sunView.Texture3D.MipLevels = 1;
    g_Device->CreateShaderResourceView(CloudRenderer::GetSunOpticalDepth(), &sunView,
                                       Cpu(frame.Heap.Get(), kCloudSunDescriptor));
    WriteCacheDescriptors(frame.Heap.Get());
    if (restir)
    {
        const auto rawUav = [&](ID3D12Resource* buffer, UINT index) {
            D3D12_UNORDERED_ACCESS_VIEW_DESC desc{};
            desc.Format = DXGI_FORMAT_R32_TYPELESS;
            desc.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
            desc.Buffer.NumElements = static_cast<UINT>(buffer->GetDesc().Width / 4);
            desc.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
            g_Device->CreateUnorderedAccessView(buffer, nullptr, &desc, Cpu(frame.Heap.Get(), index));
        };
        rawUav(g_Reservoirs[g_ReservoirCurrent].Get(), kReSTIRDescriptors);
        rawUav(g_Reservoirs[g_ReservoirCurrent ^ 1u].Get(), kReSTIRDescriptors + 1);
        TextureSrv(velocity, Cpu(frame.Heap.Get(), kReSTIRDescriptors + 2));
    }
    else
    {
        // 毎回バインドするテーブルなので、有効な null 記述子を用意する。
        for (UINT index = 0; index < 2; ++index)
        {
            D3D12_UNORDERED_ACCESS_VIEW_DESC desc{};
            desc.Format = DXGI_FORMAT_R32_TYPELESS;
            desc.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
            desc.Buffer.NumElements = 1;
            desc.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
            g_Device->CreateUnorderedAccessView(nullptr, nullptr, &desc,
                                                Cpu(frame.Heap.Get(), kReSTIRDescriptors + index));
        }
        TextureSrv(nullptr, Cpu(frame.Heap.Get(), kReSTIRDescriptors + 2));
    }
    TextureSrv(velocity, Cpu(frame.Heap.Get(), 22));
    // g_AdaptiveRadiance / g_AdaptiveGuide はコンピュート専用のため常時 NON_PIXEL_SHADER_RESOURCE を維持する。
    // 連続するコンピュートパス間で同一のルートシグネチャ・記述子テーブルを再設定しないよう追跡する。
    bool commonBound = false;
    bool giTablesBound = false;
    auto bindCommon = [&](ID3D12PipelineState* pipeline, bool useGiTables) {
        if (!commonBound)
        {
            ID3D12DescriptorHeap* heaps[] = {frame.Heap.Get()};
            commands->SetDescriptorHeaps(1, heaps);
            commands->SetComputeRootSignature(g_Root.Get());
            Stbn::Bind(commands, 24);
            NoiseCacheBindings::BindCompute(commands, NoiseCacheBindings::ReflectionRoot);
            commands->SetComputeRootShaderResourceView(0, scene->GetGPUVirtualAddress());
            commands->SetComputeRootShaderResourceView(1, frame.Meshes.Resource->GetGPUVirtualAddress());
            commands->SetComputeRootConstantBufferView(2, frame.Constants.Resource->GetGPUVirtualAddress());
            commands->SetComputeRootConstantBufferView(3, LightingResources::GetCurrentLightConstantBufferAddress());
            commands->SetComputeRootConstantBufferView(4, Raytracing::GetLightingConstantsAddress(slot));
            commands->SetComputeRootDescriptorTable(5, Gpu(frame.Heap.Get(), useGiTables ? 8 : 0));
            commands->SetComputeRootDescriptorTable(6, Gpu(frame.Heap.Get(), useGiTables ? 6 : 4));
            commands->SetComputeRootDescriptorTable(7, Gpu(frame.Heap.Get(), kVertexDescriptors));
            commands->SetComputeRootDescriptorTable(8, Gpu(frame.Heap.Get(), kIndexDescriptors));
            commands->SetComputeRootDescriptorTable(9, Gpu(frame.Heap.Get(), kTextureDescriptors));
            commands->SetComputeRootShaderResourceView(10, frame.Lights.Resource->GetGPUVirtualAddress());
            commands->SetComputeRootDescriptorTable(11, Gpu(frame.Heap.Get(), kEmissionDescriptors));
            commands->SetComputeRootDescriptorTable(21, Gpu(frame.Heap.Get(), kHeightDescriptors));
            commands->SetComputeRootShaderResourceView(12, frame.Emitters.Resource->GetGPUVirtualAddress());
            commands->SetComputeRootDescriptorTable(13, Gpu(frame.Heap.Get(), kSkyLutDescriptors));
            commands->SetComputeRootDescriptorTable(kCloudPanoramaRootParameter,
                                                    Gpu(frame.Heap.Get(), kCloudPanoramaDescriptor));
            commands->SetComputeRootConstantBufferView(
                kCloudConstantsRootParameter,
                cloudConstants && CloudRenderer::IsAvailable() ? cloudConstants : frame.DisabledConstants->GetGPUVirtualAddress());
            commands->SetComputeRootDescriptorTable(kMaterialTextureRootParameter,
                                                    Gpu(frame.Heap.Get(), kMaterialTextureDescriptors));
            commands->SetComputeRootDescriptorTable(14, Gpu(frame.Heap.Get(), kCacheDescriptors));
            commands->SetComputeRootDescriptorTable(15, Gpu(frame.Heap.Get(), kReSTIRDescriptors));
            commands->SetComputeRootDescriptorTable(17, Gpu(frame.Heap.Get(), 14));
            commands->SetComputeRootDescriptorTable(18, Gpu(frame.Heap.Get(), 23));
            commands->SetComputeRootDescriptorTable(19, Gpu(frame.Heap.Get(), kLumenDescriptors));
            commands->SetComputeRootConstantBufferView(20, lumen ? g_Lumen.ConstantsAddress(slot)
                                                                 : frame.DisabledConstants->GetGPUVirtualAddress());
            if (instrumented)
            {
                commands->SetComputeRootUnorderedAccessView(16, RayTelemetry::Data().Address());
            }
            commonBound = true;
            giTablesBound = useGiTables;
        }
        else if (giTablesBound != useGiTables)
        {
            commands->SetComputeRootDescriptorTable(5, Gpu(frame.Heap.Get(), useGiTables ? 8 : 0));
            commands->SetComputeRootDescriptorTable(6, Gpu(frame.Heap.Get(), useGiTables ? 6 : 4));
            giTablesBound = useGiTables;
        }
        commands->SetPipelineState(pipeline);
    };
    auto bind = [&](ID3D12PipelineState* pipeline) {
        bindCommon(pipeline, false);
    };
    preparationProfile.Finish();
    if (lumen)
    {
        RenderProfiler::ScopedEvent surfaceProfile("Lumen Surface Cache", commands);
        if (cacheEnabled && g_Cache.NeedsClear)
        {
            // サーフェスキャッシュやプローブレイがワールド放射輝度キャッシュへ書く前にクリアする。
            bind(g_CacheClear.Get());
            commands->Dispatch(kCacheCapacity / 64, 1, 1);
            CacheBarrier(commands);
            g_Cache.NeedsClear = false;
        }
        if (g_Lumen.NeedsLightingClear())
        {
            bind(g_LumenClear.Get());
            commands->Dispatch(LumenSurfaceCache::AtlasWidth / 8, LumenSurfaceCache::AtlasHeight / 8, 1);
            g_Lumen.ClearBarrier(commands);
        }
        const auto& parameters = g_Lumen.GetConstants();
        if (parameters.Counts.y != 0)
        {
            RenderProfiler::ScopedEvent captureProfile("Lumen Material Capture", commands);
            bind(g_LumenBounds.Get());
            commands->Dispatch(parameters.Counts.y, 1, 1);
            g_Lumen.BoundsBarrier(commands);
            bind(instrumented ? g_LumenCaptureTelemetry.Get() : g_LumenCapture.Get());
            commands->Dispatch(2, 2, parameters.Counts.y * 6);
            g_Lumen.CaptureBarrier(commands);
        }
        g_Lumen.BeginLighting(commands);
        if (parameters.Counts.z != 0)
        {
            RenderProfiler::ScopedEvent lightingProfile("Lumen Lighting Update", commands);
            bind(instrumented ? g_LumenLightingTelemetry.Get() : g_LumenLighting.Get());
            commands->Dispatch(2, 2, parameters.Counts.z * 6);
        }
        g_Lumen.EndLighting(commands);
        if (cacheEnabled && parameters.Counts.z != 0)
        {
            const auto cacheKeyBarrier = CD3DX12_RESOURCE_BARRIER::UAV(g_Cache.Keys.Get());
            commands->ResourceBarrier(1, &cacheKeyBarrier);
        }
        surfaceProfile.Finish();
        RenderProfiler::ScopedEvent probeProfile("Lumen Screen Probes", commands);
        bind(instrumented ? g_LumenGatherTelemetry.Get() : g_LumenGather.Get());
        // 64レーンのグループごとに8プローブ（LumenTraceProbes を参照）。
        commands->Dispatch((parameters.Grid.x * parameters.Grid.y + 7) / 8, 1, 1);
        g_Lumen.ProbeBarrier(commands);
    }
    if (Raytracing::ReflectionsRequested())
    {
        RenderProfiler::ScopedEvent reflectionProfile("DXR Reflections", commands);
        RenderProfiler::ScopedEvent traceProfile("DXR Reflections Trace", commands);
        TransitionPair(commands, frame.Noisy.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                       D3D12_RESOURCE_STATE_UNORDERED_ACCESS, frame.Result.Get(),
                       D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        bind(instrumented ? g_TraceTelemetry.Get() : g_Trace.Get());
        const UINT traceWidth = g_ReflectionCheckerboard ? (frame.Width + 1) / 2 : frame.Width;
        ComPtr<ID3D12GraphicsCommandList4> rayCommands;
        if (!instrumented && g_SerTrace && SUCCEEDED(commands->QueryInterface(IID_PPV_ARGS(&rayCommands))))
        {
            // SER 版：ルート引数は bind() で設定済み（DXR のグローバルルートシグネチャ = g_Root）。
            D3D12_DISPATCH_RAYS_DESC rays{};
            rays.RayGenerationShaderRecord.StartAddress = g_SerRayGenTable->GetGPUVirtualAddress();
            rays.RayGenerationShaderRecord.SizeInBytes = D3D12_SHADER_IDENTIFIER_SIZE_IN_BYTES;
            rays.Width = traceWidth;
            rays.Height = frame.Height;
            rays.Depth = 1;
            rayCommands->SetPipelineState1(g_SerTrace.Get());
            rayCommands->DispatchRays(&rays);
            commonBound = false;
        }
        else
        {
            commands->Dispatch((traceWidth + 7) / 8, (frame.Height + 7) / 8, 1);
        }
        const D3D12_RESOURCE_STATES noisyPostTraceState =
            useNrdRadiance ? D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE : D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        TransitionPair(commands, frame.Noisy.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, noisyPostTraceState,
                       frame.Result.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                       adaptive ? D3D12_RESOURCE_STATE_COPY_SOURCE : D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        traceProfile.Finish();
        if (adaptive)
        {
            // NRD / OptiX の出力を次のノイズ除去に再入力しない。生の RGB と符号付きヒット距離を一緒に保存。
            Transition(commands, g_AdaptiveRadiance.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                       D3D12_RESOURCE_STATE_COPY_DEST);
            commands->CopyResource(g_AdaptiveRadiance.Get(), frame.Result.Get());
            TransitionPair(commands, frame.Result.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE,
                           D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, g_AdaptiveRadiance.Get(),
                           D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        }
        // A full trace is displayable even without denoising. A checkerboard
        // trace leaves the other columns untouched in the shared result.
        g_ReflectionSampling.ResultReady = !g_ReflectionCheckerboard;
        // NRD は独自ヒープを所有し、これら4入力の状態を復元する。
        if (useOptix)
        {
            if (!g_OptixReflections)
            {
                g_OptixReflections = make_unique<OptixDenoiser>();
            }
            g_OptixReflectionActive =
                g_OptixReflections->Execute(commands, frame.Noisy.Get(), depth, normal, frame.Result.Get(), nrdFrame,
                                            NrdDenoiser::IsCompiled(), true, 1.0f);
            commonBound = false;
            g_HistoryValid = false;
        }
        else if (useNrdRadiance)
        {
            // Allocation can fail while the old denoiser is still live. Its
            // extent alone cannot distinguish packed from full-width input.
            const auto matchesLayout = [&frame] {
                return g_Denoiser && g_Width == frame.Width && g_Height == frame.Height &&
                       g_DenoiserCheckerboard == g_ReflectionCheckerboard;
            };
            if (!matchesLayout())
            {
                if (GraphicsDevice::WaitForGpuIdle())
                {
                    auto created = make_unique<NrdDenoiser>();
                    if (created->Initialize(g_Device.Get(),
                                            g_ReflectionCheckerboard ? NrdSignal::SpecularCheckerboard
                                                                     : NrdSignal::Specular,
                                            frame.Width, frame.Height))
                    {
                        g_Denoiser = move(created);
                        g_Width = frame.Width;
                        g_Height = frame.Height;
                        g_HistoryValid = false;
                        g_DenoiserCheckerboard = g_ReflectionCheckerboard;
                    }
                }
            }
            constexpr auto kComputeRead = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
            NrdFrame temporalFrame = nrdFrame;
            temporalFrame.ResetHistory = temporalFrame.ResetHistory || !g_HistoryValid;
            NrdInputs inputs{{guides[0].Get(), kComputeRead},
                             {guides[1].Get(), kComputeRead},
                             {guides[2].Get(), kComputeRead},
                             {frame.Noisy.Get(), kComputeRead}};
            bool filtered = false;
            {
                RenderProfiler::ScopedEvent denoiseProfile("DXR Reflections Denoise", commands);
                filtered = matchesLayout() && g_Denoiser->Execute(commands, inputs, temporalFrame, kComputeRead) &&
                           g_Denoiser->GetDispatchCount() != 0;
                commonBound = false;
            }
            if (filtered)
            {
                RenderProfiler::ScopedEvent composeProfile("DXR Reflections Compose", commands);
                TextureSrv(g_Denoiser->GetOutput(), Cpu(frame.Heap.Get(), 3));
                Transition(commands, frame.Result.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                           D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                bind(g_Compose.Get());
                commands->Dispatch((frame.Width + 7) / 8, (frame.Height + 7) / 8, 1);
                TransitionPair(commands, frame.Result.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                               D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, frame.Noisy.Get(), kComputeRead,
                               D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
                g_Dispatches = g_Denoiser->GetDispatchCount();
                g_ReflectionSampling.ResultReady = true;
                g_HistoryValid = true;
            }
            else
            {
                Transition(commands, frame.Noisy.Get(), kComputeRead, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
                g_HistoryValid = false;
            }
        }
        else
        {
            g_HistoryValid = false;
        }
    }
    if (RendererSettings::GetRealtimeGiEnabled())
    {
        RenderProfiler::ScopedEvent profile(sharc ? "RTXGI SHaRC" : "Realtime GI", commands);
        RenderProfiler::ScopedEvent traceProfile("Realtime GI Trace", commands);
        TransitionPair(commands, frame.GiNoisy.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                       D3D12_RESOURCE_STATE_UNORDERED_ACCESS, frame.GiResult.Get(),
                       D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        if (cacheEnabled && g_Cache.NeedsClear)
        {
            bindCommon(sharc ? g_SharcClear.Get() : g_CacheClear.Get(), true);
            commands->Dispatch(kCacheCapacity / 64, 1, 1);
            CacheBarrier(commands);
            g_Cache.NeedsClear = false;
        }
        ID3D12PipelineState* giTrace = g_GiTrace.Get();
        if (neuralGi)
        {
            giTrace = g_NeuralGiTrace[instrumented ? 1 : 0].Get();
            if (clearNeuralGi)
            {
                bindCommon(g_NeuralGiClear.Get(), true);
                commands->SetComputeRootUnorderedAccessView(kNeuralGiRootParameter, g_NeuralGiCells->GetGPUVirtualAddress());
                commands->Dispatch(NEURAL_GI_CELL_COUNT / 64, 1, 1);
                const auto barrier = CD3DX12_RESOURCE_BARRIER::UAV(g_NeuralGiCells.Get());
                commands->ResourceBarrier(1, &barrier);
            }
        }
        else if (sharc)
        {
            giTrace = instrumented ? g_SharcTraceTelemetry.Get() : g_SharcTrace.Get();
        }
        else if (instrumented)
        {
            giTrace = g_GiTraceTelemetry.Get();
        }
        bindCommon(giTrace, true);
        if (neuralGi)
        {
            commands->SetComputeRootUnorderedAccessView(kNeuralGiRootParameter, g_NeuralGiCells->GetGPUVirtualAddress());
        }
        UINT traceWidth = frame.Width;
        if (useNrdRadiance)
        {
            traceWidth = (traceWidth + 1) / 2;
        }
        ComPtr<ID3D12GraphicsCommandList4> giRayCommands;
        if (giTrace == g_GiTrace.Get() && g_SerTrace &&
            SUCCEEDED(commands->QueryInterface(IID_PPV_ARGS(&giRayCommands))))
        {
            // SER 版（通常の GI トレースと同じ定義でコンパイル。SHaRC / ニューラル GI / 計測版はコンピュートのまま）。
            // ルート引数は bindCommon() で設定済み（DXR のグローバルルートシグネチャ = g_Root）。
            D3D12_DISPATCH_RAYS_DESC rays{};
            rays.RayGenerationShaderRecord.StartAddress = g_SerRayGenTable->GetGPUVirtualAddress() + kSerGiRecordOffset;
            rays.RayGenerationShaderRecord.SizeInBytes = D3D12_SHADER_IDENTIFIER_SIZE_IN_BYTES;
            rays.Width = traceWidth;
            rays.Height = frame.Height;
            rays.Depth = 1;
            giRayCommands->SetPipelineState1(g_SerTrace.Get());
            giRayCommands->DispatchRays(&rays);
        }
        else
        {
            commands->Dispatch((traceWidth + 7) / 8, (frame.Height + 7) / 8, 1);
        }
        if (neuralGi)
        {
            const auto barrier = CD3DX12_RESOURCE_BARRIER::UAV(g_NeuralGiCells.Get());
            commands->ResourceBarrier(1, &barrier);
        }
        g_NeuralGiActive = neuralGi;
        g_NeuralGiSignature = neuralSignature;
        g_NeuralGiSequence = nrdFrame.Sequence;
        if (restir)
        {
            // バウンスのサンプルを時間方向、次に空間方向へ再サンプリングする（ReSTIR GI）。
            const D3D12_RESOURCE_BARRIER reservoirBarrier =
                CD3DX12_RESOURCE_BARRIER::UAV(g_Reservoirs[g_ReservoirCurrent].Get());
            const D3D12_RESOURCE_BARRIER initialBarriers[] = {
                reservoirBarrier,
                CD3DX12_RESOURCE_BARRIER::UAV(frame.GiNoisy.Get()),
            };
            commands->ResourceBarrier(2, initialBarriers);
            // 履歴がなければ Trace 直後の同期だけで Spatial を開始できる。
            if (constants.ReSTIRState.x != 0u)
            {
                RenderProfiler::ScopedEvent temporalProfile(resamplingMode > 1.5f ? "RTXDI GI Temporal" : "ReSTIR GI Temporal", commands);
                commands->SetPipelineState(g_ReSTIRTemporal.Get());
                commands->Dispatch((reservoirWidth + 7) / 8, (frame.Height + 7) / 8, 1);
                temporalProfile.Finish();
                // 時間パスが書き換えるのは現在のリザーバーのみ。
                commands->ResourceBarrier(1, &reservoirBarrier);
            }
            {
                RenderProfiler::ScopedEvent spatialProfile(resamplingMode > 1.5f ? "RTXDI GI Spatial" : "ReSTIR GI Spatial", commands);
                commands->SetPipelineState(instrumented ? g_ReSTIRSpatialTelemetry.Get() : g_ReSTIRSpatial.Get());
                commands->Dispatch((reservoirWidth + 7) / 8, (frame.Height + 7) / 8, 1);
            }
            // GiNoisy は直後の UAV->PSR 遷移で同期されるため、追加の UAV バリアは不要。
            // このフレームの時間リザーバーを次のフレームの履歴にする。
            g_ReservoirCurrent ^= 1u;
            g_ReSTIRSequence = nrdFrame.Sequence;
            g_ReSTIRTraceDistance = giDistance;
            g_ReSTIRHistoryValid = true;
        }
        if (cacheEnabled)
        {
            // このフレームのサンプルをセルへ平均化し、長く未使用のセルを失効させる。
            CacheBarrier(commands);
            commands->SetPipelineState(sharc ? g_SharcResolve.Get() : g_CacheResolve.Get());
            commands->Dispatch(kCacheCapacity / 64, 1, 1);
            CacheBarrier(commands);
        }
        const D3D12_RESOURCE_STATES giNoisyPostTraceState =
            useNrdRadiance ? D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE : D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        TransitionPair(commands, frame.GiNoisy.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, giNoisyPostTraceState,
                       frame.GiResult.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                       D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        traceProfile.Finish();
        bool filtered = false;
        bool temporalFiltered = false;
        if (useOptix)
        {
            if (!g_OptixGi)
            {
                g_OptixGi = make_unique<OptixDenoiser>();
            }
            g_OptixGiActive =
                g_OptixGi->Execute(commands, frame.GiNoisy.Get(), depth, normal, frame.GiResult.Get(), nrdFrame,
                                   NrdDenoiser::IsCompiled(), false, RendererSettings::GetRealtimeGiIntensity());
            commonBound = false;
            filtered = g_OptixGiActive;
        }
        if (useNrdRadiance)
        {
            if (!g_GiDenoiser || g_GiWidth != frame.Width || g_GiHeight != frame.Height)
            {
                // 先行フレームが参照するリソースは、そのフェンス完了後だけリサイズで破棄する。
                if (!GraphicsDevice::WaitForGpuIdle())
                {
                    return false;
                }
                auto created = make_unique<NrdDenoiser>();
                if (created->Initialize(g_Device.Get(), NrdSignal::Diffuse, frame.Width, frame.Height))
                {
                    g_GiDenoiser = move(created);
                    g_GiWidth = frame.Width;
                    g_GiHeight = frame.Height;
                    g_GiHistoryValid = false;
                }
            }
            constexpr auto kComputeRead = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
            NrdFrame temporalFrame = nrdFrame;
            temporalFrame.ResetHistory |= !g_GiHistoryValid;
            NrdInputs inputs{{guides[0].Get(), kComputeRead},
                             {guides[1].Get(), kComputeRead},
                             {guides[2].Get(), kComputeRead},
                             {frame.GiNoisy.Get(), kComputeRead}};
            bool nrdFiltered = false;
            {
                RenderProfiler::ScopedEvent denoiseProfile("Realtime GI Denoise", commands);
                nrdFiltered = g_GiDenoiser && g_GiWidth == frame.Width && g_GiHeight == frame.Height &&
                              g_GiDenoiser->Execute(commands, inputs, temporalFrame, kComputeRead);
                commonBound = false;
            }
            if (nrdFiltered)
            {
                RenderProfiler::ScopedEvent composeProfile("Realtime GI Compose", commands);
                TextureSrv(g_GiDenoiser->GetOutput(), Cpu(frame.Heap.Get(), 11));
                Transition(commands, frame.GiResult.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                           D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                bindCommon(g_GiCompose.Get(), true);
                commands->Dispatch((frame.Width + 7) / 8, (frame.Height + 7) / 8, 1);
                TransitionPair(commands, frame.GiResult.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                               D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, frame.GiNoisy.Get(), kComputeRead,
                               D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
                g_Dispatches += g_GiDenoiser->GetDispatchCount();
                filtered = true;
                temporalFiltered = true;
            }
            else
            {
                Transition(commands, frame.GiNoisy.Get(), kComputeRead, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            }
        }
        if (!filtered)
        {
            // 空間フォールバックはフィルターと合成を1回のディスパッチで行う。
            RenderProfiler::ScopedEvent spatialProfile("Realtime GI Spatial Denoise / Compose", commands);
            TextureSrv(frame.GiNoisy.Get(), Cpu(frame.Heap.Get(), 11));
            TransitionPair(commands, frame.GiNoisy.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                           D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, frame.GiResult.Get(),
                           D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            bindCommon(g_GiFilter.Get(), true);
            commands->Dispatch((frame.Width + 7) / 8, (frame.Height + 7) / 8, 1);
            TransitionPair(commands, frame.GiResult.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                           D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, frame.GiNoisy.Get(),
                           D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        }
        g_GiHistoryValid = temporalFiltered;
        g_GiActive = true;
        g_Status = lumen            ? "Lumen GI 動作中（Surface Cache / Screen Probes）"
                   : lumenRequested ? "Lumen 初期化失敗。既存 DXR GI を使用中"
                   : restir         ? "Realtime GI 動作中（ReSTIR）"
                                    : "Realtime GI 動作中";
        if (sharc)
        {
            g_Status = "RTXGI SHaRC 動作中（拡散放射照度キャッシュ）";
        }
        else if (RendererSettings::GetRtxgiEnabled())
        {
            g_Status = "RTXGI SHaRC 利用不可。既存 DXR GI を使用中（ログを確認）";
        }
        else if (neuralGiRequested)
        {
            g_Status = neuralGi         ? "Realtime GI 動作中（学習済みの遮蔽を推論）"
                       : neuralGiStable ? "ニューラル遮蔽を利用できないため既存 DXR GI を使用中"
                                        : "ニューラル遮蔽はシーンの安定待ち。既存 DXR GI を使用中";
        }
    }
    else
    {
        g_GiHistoryValid = false;
        g_NeuralGiActive = false;
    }
    if (adaptive)
    {
        Transition(commands, g_AdaptiveGuide.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                   D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        bind(g_AdaptiveCapture.Get());
        commands->Dispatch((frame.Width + 7) / 8, (frame.Height + 7) / 8, 1);
        Transition(commands, g_AdaptiveGuide.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                   D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        g_AdaptiveSignature = signature;
        g_AdaptiveSequence = nrdFrame.Sequence;
        g_AdaptiveValid = true;
    }
    else
    {
        g_AdaptiveValid = false;
    }
    if (!exitBarriers.empty())
    {
        commands->ResourceBarrier(static_cast<UINT>(exitBarriers.size()), exitBarriers.data());
    }
    ID3D12DescriptorHeap* engine[] = {g_EngineHeap.Get()};
    commands->SetDescriptorHeaps(1, engine);
    return true;
}

D3D12_GPU_DESCRIPTOR_HANDLE RayReflections::GetResultSrv(UINT frameIndex)
{
    return Gpu(g_EngineHeap.Get(), kResultSrv + frameIndex % kFrames);
}

RayReflections::SamplingLayout RayReflections::GetReflectionSamplingLayout()
{
    return g_ReflectionSampling;
}

UINT RayReflections::GetDenoiserDispatchCount()
{
    return g_Dispatches;
}

bool RayReflections::DidRestartHistory()
{
    return g_Denoiser && g_Denoiser->DidRestartHistory();
}

ID3D12Resource* RayReflections::GetResultResource()
{
    return g_ReflectionSampling.ResultReady ? g_Frames[g_LastFrame].Result.Get() : nullptr;
}

ID3D12Resource* RayReflections::GetNoisyResource()
{
    return g_Frames[g_LastFrame].Noisy.Get();
}

bool RayReflections::IsGiActive()
{
    return g_GiActive;
}

bool RayReflections::IsOptixGiActive()
{
    return g_OptixGiActive;
}

bool RayReflections::IsOptixReflectionActive()
{
    return g_OptixReflectionActive;
}

D3D12_GPU_DESCRIPTOR_HANDLE RayReflections::GetGiSrv(UINT frameIndex)
{
    return Gpu(g_EngineHeap.Get(), kGiSrv + frameIndex % kFrames);
}

ID3D12Resource* RayReflections::GetGiResource()
{
    return g_Frames[g_LastFrame].GiResult.Get();
}

ID3D12Resource* RayReflections::GetGiNoisyResource()
{
    return g_Frames[g_LastFrame].GiNoisy.Get();
}


