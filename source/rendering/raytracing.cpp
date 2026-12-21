#include "pch.h"
#include "dxccompiler.h"
#include "gpumemorybudget.h"
#include "raytracing.h"
#include "dxrshadowmask.h"
#include "editorvisibility.h"
#include "raytracingscene.h"
#include "rendererstate.h"
#include "graphicslog.h"
#include "persistentpsocache.h"
#include "camera.h"
#include "staticmodel.h"
#include "virtualgeometry/virtualgeometryresources.h"
#include "virtualgeometry/virtualgeometrystreaming.h"
#include "virtualgeometry/virtualgeometrytraversal.h"
#include <numeric>
#include "../../External/NVAPI/rtxmg/nvapi.h"
#include "world.h"
#include "nrddenoiser.h"
#include "scenedepth.h"
#include "rayreflections.h"
#include "optixdenoiser.h"
#include "renderersettings.h"
#include "rendertargets.h"
#include "graphicsdevice.h"
#include "stbn.h"
#include "materialmanager.h"
#include "materialsystem.h"
#include "temporalhistorycontext.h"
#include "raytelemetry.h"
#include "renderquality.h"
#include "transmittanceshadows.h"
#include "frameconstants.h"
#include "envflags.h"
#include "virtualgeometry/virtualgeometrycompression.h"
#include "virtualgeometry/virtualgeometryresidency.h"
#include "renderconfiguration.h"
#include <map>
#include <tuple>
#include <unordered_set>

namespace
{
    constexpr UINT kFrameCount = RendererState::g_kFRAME_COUNT;
    constexpr UINT kSrvStart = RendererState::g_kRAY_SHADOW_SRV_START_INDEX;
    constexpr UINT kUavStart = kSrvStart + kFrameCount;
    constexpr UINT kFallbackSrv = kUavStart + kFrameCount;
    constexpr UINT kGuideUavStart = kSrvStart + 16; // 既存の DXR と DLSS の記述子領域の後に配置する
    constexpr UINT kNrdShadowSrvStart = kGuideUavStart + 5 * kFrameCount;
    constexpr UINT kNrdAmbientSrvStart = kNrdShadowSrvStart + kFrameCount;
    constexpr UINT kComposeViewZSrvStart = kNrdAmbientSrvStart + kFrameCount;
    static_assert(kComposeViewZSrvStart + kFrameCount <= kSrvStart + 40); // Reflection output starts at +40.
    static_assert(kComposeViewZSrvStart + kFrameCount <= RendererState::g_kENGINE_DESCRIPTOR_END);
    static_assert(kFallbackSrv < RendererState::g_kENGINE_DESCRIPTOR_END, "DXR descriptor range exceeds engine heap");
    constexpr UINT kConstantStride = 256;
    constexpr UINT kMaximumInstances = RendererState::g_kGLASS_MAX_MESHES;

    // 最後の要素は VG のレイ用メッシュの版（差分更新でバッファのアドレスが変わらなくても BLAS を作り直す）。
    using GeometryKey = tuple<UINT64, UINT64, UINT, UINT, UINT, UINT, bool, UINT64, UINT64>;

    bool UsesClusteredGeometry(const GeometryKey& key) { return std::get<6>(key); }

    // 要素範囲の割り当て（先頭から最初に入る空きを使い、解放時に隣の空きと結合する）。
    struct RangeAllocator
    {
        UINT Capacity = 0;
        map<UINT, UINT> Free; // 先頭 → 長さ

        void Reset(UINT capacity)
        {
            Capacity = capacity;
            Free.clear();
            if (capacity)
            {
                Free[0] = capacity;
            }
        }

        bool Allocate(UINT size, UINT& start)
        {
            for (auto it = Free.begin(); it != Free.end(); ++it)
            {
                if (it->second >= size)
                {
                    start = it->first;
                    const UINT rest = it->second - size;
                    Free.erase(it);
                    if (rest)
                    {
                        Free[start + size] = rest;
                    }
                    return true;
                }
            }
            return false;
        }

        void Release(UINT start, UINT size)
        {
            if (size == 0)
            {
                return;
            }
            auto next = Free.lower_bound(start);
            if (next != Free.end() && start + size == next->first)
            {
                size += next->second;
                next = Free.erase(next);
            }
            if (next != Free.begin())
            {
                auto previous = std::prev(next);
                if (previous->first + previous->second == start)
                {
                    previous->second += size;
                    return;
                }
            }
            Free[start] = size;
        }

        // 使用中の範囲の末尾（これより後ろは全部空き）
        UINT HighWater() const
        {
            if (Free.empty())
            {
                return Capacity;
            }
            const auto last = std::prev(Free.end());
            return last->first + last->second == Capacity ? last->first : Capacity;
        }
    };

    // VG のレイ用メッシュを置くアリーナ（差分更新）。カットが変わったら、外れたクラスターの範囲を解放して三角形を
    // 縮退させ、新しく入ったクラスターだけを GPU で組み立てる。入りきらない / 断片化したときは全体を作り直す。
    //   Indices のリソース：[CLAS スロット → 先頭三角形番号の表（TableBytes）][索引（三角形 × 3）]
    //   Positions：三角形順に展開した位置（クラスター BLAS を使う設定のときだけ）
    struct StreamedRayArena
    {
        struct Placement
        {
            UINT VertexStart = 0, VertexCount = 0, TriangleStart = 0, TriangleCount = 0;
        };
        ComPtr<ID3D12Resource> Vertices, Indices, Positions;
        RangeAllocator VertexRanges, TriangleRanges;
        map<uint32_t, Placement> Clusters; // VG クラスター番号 → 配置
        UINT TableEntries = 0;              // 0 = 表なし（CLAS キャッシュを使わない）
        UINT TableBytes = 0;                // 索引部分の開始位置（256 バイト境界）
        bool ClusterInputs = false;
        uint64_t Version = 0; // 内容を変えるたびに増やす（BLAS のキーに入れて作り直させる）
    };

    struct StreamedRayGeometry
    {
        StaticMeshData Mesh;
        StreamedRayArena Arena;
        vector<uint32_t> Clusters;
        uint64_t Revision = 0;
        uint64_t LastSeen = 0;
        bool Active = false; // false = ルートだけのカット（元のメッシュを使う）
    };

    struct BottomLevel
    {
        ComPtr<ID3D12Resource> Result;
        ComPtr<ID3D12Resource> Scratch;
        ComPtr<ID3D12Resource> Vertices;
        ComPtr<ID3D12Resource> Indices;
        ComPtr<ID3D12Resource> Clusters;
        UINT64 LastSeen = 0;
        UINT64 LastBuilt = 0;
        // Last GPU build/refit/compact affecting this BLAS, including in-place updates.
        UINT64 Revision = 0;
        UINT64 SkinVertexWriteVersion = 0;
        // コンパクション前の結果サイズ（統計用）。
        UINT64 UncompactedBytes = 0;
        // 最後のフルビルドからのリフィット回数（変形 BLAS の定期再構築判定）。
        UINT UpdatesSinceBuild = 0;
        // CompactionSizes 内の照会スロット。UINT_MAX は照会なし。
        UINT CompactionQuery = UINT_MAX;
        bool AllowsCompaction = false;
        bool Compacted = false;
        // R16G16B16A16_SNORM + Transform3x4 で構築したか。リフィットは同じ形式でのみ可能。
        bool Quantized = false;
        // CLAS キャッシュの参照（RT Clusters）。破棄されると参照数を戻す（ClasCache::Release）。
        std::shared_ptr<void> ClasReferences;
    };

    // NVAPI interface IDs from NVIDIA's nvapi_interface.h (SDK revision 51e5aae4).
    struct ClusterApi
    {
        HMODULE Module = nullptr;
        decltype(&NvAPI_Unload) Unload = nullptr;
        decltype(&NvAPI_D3D12_GetRaytracingMultiIndirectClusterOperationRequirementsInfo) Requirements = nullptr;
        decltype(&NvAPI_D3D12_RaytracingExecuteMultiIndirectClusterOperation) Execute = nullptr;

        void Shutdown()
        {
            if (Unload)
            {
                Unload();
            }
            if (Module)
            {
                FreeLibrary(Module);
            }
            *this = {};
        }

        bool Initialize(ID3D12Device* device)
        {
            Module = LoadLibraryExW(L"nvapi64.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
            using QueryInterface = void* (__cdecl*)(unsigned int);
            const auto query = Module
                ? reinterpret_cast<QueryInterface>(GetProcAddress(Module, "nvapi_QueryInterface")) : nullptr;
            if (!query)
            {
                Shutdown();
                return false;
            }
            const auto initialize = reinterpret_cast<decltype(&NvAPI_Initialize)>(query(0x0150e828));
            const auto unload = reinterpret_cast<decltype(Unload)>(query(0xd22bdd7e));
            if (!initialize || !unload || initialize() != NVAPI_OK)
            {
                Shutdown();
                return false;
            }
            Unload = unload;
            const auto caps = reinterpret_cast<decltype(&NvAPI_D3D12_GetRaytracingCaps)>(query(0x85a6c2a0));
            Requirements = reinterpret_cast<decltype(Requirements)>(query(0x5c9163f4));
            Execute = reinterpret_cast<decltype(Execute)>(query(0x67c798af));
            NvU32 supported = 0;
            if (!caps || !Requirements || !Execute ||
                caps(device, NVAPI_D3D12_RAYTRACING_CAPS_TYPE_CLUSTER_OPERATIONS, &supported, sizeof(supported)) !=
                    NVAPI_OK ||
                !(supported & NVAPI_D3D12_RAYTRACING_CLUSTER_OPERATIONS_CAP_STANDARD))
            {
                Shutdown();
                return false;
            }
            return true;
        }
    };

    ClusterApi g_ClusterApi;

    // 量子化頂点は頂点ソース単位で共有する（PMX の材質別サブメッシュが同じ頂点バッファを参照するため）。
    using VertexSourceKey = tuple<UINT64, UINT, UINT>;

    struct PackedVertices
    {
        ComPtr<ID3D12Resource> Buffer;
        D3D12_RESOURCE_STATES State = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        UINT64 LastUsed = 0;
        UINT64 LastWritten = 0;
    };

    constexpr UINT64 kPackedPositionOffset = 64;
    constexpr UINT kPackedStride = 8;

    struct GlassMesh
    {
        XMFLOAT4X4 World{}, NormalToWorld{};
        XMUINT4 Layout{};
        XMFLOAT4 BaseColor{}, Emission{}, Optical{}, Absorption{}, OpticalExtra{};
        XMUINT4 Flags{}; // 媒質 ID、テクスチャ有無、三角形数、予約領域
        ProcStudio::TextureGpuParams NoiseBase{};
    };

    static_assert(sizeof(GlassMesh) == 448);

    struct GlassDescriptorRecord
    {
        ComPtr<ID3D12Resource> Vertices, Indices, Texture;
        UINT ResidentMip = UINT_MAX;
        bool Valid = false;
    };

    struct FrameResources
    {
        array<ComPtr<ID3D12Resource>, 4> Guides;
        ComPtr<ID3D12Resource> AmbientGuide;
        map<GeometryKey, BottomLevel> Geometry;
        // std::map nodes stay stable until the retirement pass after the builds.
        vector<map<GeometryKey, BottomLevel>::value_type*> PendingBlas;
        // BLAS をこのフレームで量子化する TLAS スロットだけを記録する。
        vector<uint64_t> PendingQuantizedBits;
        map<VertexSourceKey, PackedVertices> PackedSources;
        // BLAS コンパクションのサイズ照会（GPU 書き込み先とリードバック）。
        ComPtr<ID3D12Resource> CompactionSizes;
        ComPtr<ID3D12Resource> CompactionReadback;
        vector<GeometryKey> CompactionPending;
        bool CompactionReadbackValid = false;
        ComPtr<ID3D12Resource> TopLevel;
        vector<D3D12_RAYTRACING_INSTANCE_DESC> PendingInstances;
        vector<D3D12_RAYTRACING_INSTANCE_DESC> BuiltInstances;
        UINT64 BuiltBlasRevision = 0;
        ComPtr<ID3D12Resource> Scratch;
        ComPtr<ID3D12Resource> Instances;
        ComPtr<ID3D12Resource> Result;
        UINT Width = 0;
        vector<RaytracingGeometry> SceneGeometry;
        ComPtr<ID3D12Resource> GlassMetadata;
        vector<GlassDescriptorRecord> GlassDescriptors;
        bool GlassReady = false;
        vector<pair<UINT, bool>> TransmissionShadowSlots;
        vector<pair<UINT, bool>> BinaryShadowAlphaSlots; // Accepted instance ID and possible cluster remap.
        bool BinaryShadowNeedsMaterial = false;
        bool HasTransmittanceShadowCasters = false; // このフレームの TLAS に透過率の影キャスターがある
        bool GlassReading = false;
        vector<D3D12_RESOURCE_BARRIER> GlassRestore;
        unordered_set<ID3D12Resource*> GlassSkinnedVertices;
        // 同じコマンドリスト内ですでにシーン SRV が以前の TLAS を参照している可能性がある。
        // 置き換えたリソースは、このフレームのフェンスが再利用されるまで保持する。
        vector<ComPtr<ID3D12Resource>> Retired;
        UINT Height = 0;
        // TLAS のプレビルド情報のキャッシュ。TLAS の必要サイズは「インスタンス数・ビルドフラグ」だけで
        // 決まる（インスタンスの変換や参照 BLAS には依存しない）ため、同じ条件なら再照会しない。
        // UINT_MAX は未照会。リソース解放時は g_Frames = {} で初期化される。
        UINT PrebuildCount = UINT_MAX;
        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAGS PrebuildFlags =
            D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_NONE;
        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO PrebuildSizes{};
    };

    struct Constants
    {
        XMFLOAT4X4 InvViewProjection;
        XMFLOAT4 SunDirection;
        XMUINT4 ExtentSamples;
        XMFLOAT4 Distances;
        XMUINT4 Features;
        XMFLOAT4X4 WorldToView;
        XMFLOAT4 Jitter;
        XMFLOAT4 Stability;
    };

    struct LightingConstants
    {
        XMFLOAT4 Flags{};
        XMFLOAT4 Parameters{};
        array<XMUINT4, 160> Lights{};
        // x = マテリアル対応の影レイが有効（表が準備済み）, y = 透過率のキャスターがある, zw = 予約
        XMFLOAT4 MaterialFlags{};
    };

    constexpr UINT kLightingStride = (sizeof(LightingConstants) + 255u) & ~255u;
    array<XMUINT4, 160> g_LightShadowFlags{};
    ComPtr<ID3D12Resource> g_LightingConstants;
    BYTE* g_MappedLightingConstants = nullptr;
    static_assert(sizeof(Constants) <= kConstantStride);

    ComPtr<ID3D12Device5> g_Device;
    ComPtr<ID3D12DescriptorHeap> g_Heap;
    ComPtr<ID3D12RootSignature> g_RootSignature;
    ComPtr<ID3D12PipelineState> g_Pipeline;
    ComPtr<ID3D12PipelineState> g_TelemetryPipeline;
    bool g_TelemetryPipelineTried = false;
    ComPtr<ID3D12PipelineState> g_ComposeShadow;
    ComPtr<ID3D12PipelineState> g_ComposeAmbient;
    ComPtr<ID3D12PipelineState> g_ComposeVisibility;
    unique_ptr<NrdDenoiser> g_NrdSun;
    unique_ptr<NrdDenoiser> g_NrdAmbient;
    UINT g_NrdWidth = 0, g_NrdHeight = 0, g_NrdDispatchCount = 0;
    UINT g_AmbientDispatchCount = 0;
    NrdFrame g_PreviousNrdFrame;
    TemporalHistory::State g_PreviousTemporalState;
    uint64_t g_GuideSerial = 0;
    bool g_NrdHistoryValid = false;
    bool g_ShadowHistoryValid = false;
XMFLOAT4 g_PreviousShadowDistances{};
    bool g_AmbientHistoryValid = false;
    EntityID g_NrdCamera = g_kINVALID_ENTITY;
    ComPtr<ID3D12Resource> g_Constants;
    BYTE* g_MappedConstants = nullptr;
    array<FrameResources, kFrameCount> g_Frames;
    map<GeometryKey, BottomLevel> g_SharedBlas;
    uint64_t g_SharedBlasBuilds = 0;
    uint64_t g_SharedBlasReuses = 0;
    map<uint32_t, StreamedRayGeometry> g_StreamedGeometry;
    Raytracing::Settings g_Settings;
    UINT g_Increment = 0;
    UINT g_FrameIndex = 0;
    UINT g_InstanceCount = 0;
    UINT64 g_Serial = 0;
    // Includes in-place updates where the BLAS address alone cannot identify a change.
    UINT64 g_BlasRevision = 1;
    bool g_Active = false;
    bool g_ReflectionsActive = false;
    bool g_GiActive = false;
    // VG のレイ用メッシュを GPU で組み立てる（VGRayAssembleCS.hlsl）。
    ComPtr<ID3D12RootSignature> g_AssembleRoot;
    ComPtr<ID3D12PipelineState> g_AssemblePipeline;
    bool g_AssembleTried = false;
    ComPtr<ID3D12RootSignature> g_QuantizeRoot;
    ComPtr<ID3D12PipelineState> g_QuantizePipeline;
    bool g_QuantizeTried = false;
    UINT g_RebuildStagger = 0;
    Raytracing::BlasStatistics g_BlasStats;
    XMFLOAT4 g_SunDirection{};
    const char* g_Status = "未初期化";

    map<GeometryKey, BottomLevel>& BlasCache(FrameResources& frame, const GeometryKey& key)
    {
        return std::get<7>(key) ? g_SharedBlas : frame.Geometry;
    }

    D3D12_CPU_DESCRIPTOR_HANDLE Cpu(UINT index)
    {
        return CD3DX12_CPU_DESCRIPTOR_HANDLE(g_Heap->GetCPUDescriptorHandleForHeapStart(), index, g_Increment);
    }

    D3D12_GPU_DESCRIPTOR_HANDLE Gpu(UINT index)
    {
        return CD3DX12_GPU_DESCRIPTOR_HANDLE(g_Heap->GetGPUDescriptorHandleForHeapStart(), index, g_Increment);
    }

    bool EnsureBuffer(ComPtr<ID3D12Resource>& resource, UINT64 bytes, D3D12_HEAP_TYPE heapType,
                      D3D12_RESOURCE_STATES state, const wchar_t* name)
    {
        bytes = (bytes + 255ull) & ~255ull;
        if (resource && resource->GetDesc().Width >= bytes)
        {
            return true;
        }
        const auto heap = CD3DX12_HEAP_PROPERTIES(heapType);
        D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_NONE;
        if (heapType == D3D12_HEAP_TYPE_DEFAULT)
        {
            flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        }
        const auto description = CD3DX12_RESOURCE_DESC::Buffer(bytes, flags);
        ComPtr<ID3D12Resource> created;
        const HRESULT result = g_Device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &description, D3D12FixBufferState(&heap, &description, state),
                                                                 nullptr, IID_PPV_ARGS(&created));
        if (FAILED(result))
        {
            Debug::Log("DXR: buffer allocation failed (0x%08X)\n", static_cast<unsigned int>(result));
            return false;
        }
        created->SetName(name);
        if (resource)
        {
            g_Frames[g_FrameIndex].Retired.push_back(resource);
        }
        resource = move(created);
        return true;
    }

    void Transition(ID3D12GraphicsCommandList* commandList, ID3D12Resource* resource, D3D12_RESOURCE_STATES before,
                    D3D12_RESOURCE_STATES after)
    {
        if (resource && before != after && before != D3D12_RESOURCE_STATE_GENERIC_READ &&
            after != D3D12_RESOURCE_STATE_GENERIC_READ)
        {
            const auto barrier = CD3DX12_RESOURCE_BARRIER::Transition(resource, before, after);
            commandList->ResourceBarrier(1, &barrier);
        }
    }

    bool EnsureOutput(FrameResources& frame, UINT width, UINT height)
    {
        if (frame.Result && frame.Width == width && frame.Height == height)
        {
            return true;
        }
        const auto heap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_DEFAULT);
        const auto description = CD3DX12_RESOURCE_DESC::Tex2D(DXGI_FORMAT_R16G16_FLOAT, width, height, 1, 1, 1, 0,
                                                              D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        ComPtr<ID3D12Resource> created;
        if (FAILED(g_Device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &description,
                                                     D3D12FixBufferState(&heap, &description, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE), nullptr,
                                                     IID_PPV_ARGS(&created))))
        {
            return false;
        }
        created->SetName(L"Raytraced Sun Shadow and AO");
        frame.Result = move(created);
        frame.Width = width;
        frame.Height = height;
        D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
        srv.Format = description.Format;
        srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srv.Texture2D.MipLevels = 1;
        g_Device->CreateShaderResourceView(frame.Result.Get(), &srv, Cpu(kSrvStart + g_FrameIndex));
        D3D12_UNORDERED_ACCESS_VIEW_DESC uav{};
        uav.Format = description.Format;
        uav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
        g_Device->CreateUnorderedAccessView(frame.Result.Get(), nullptr, &uav, Cpu(kUavStart + g_FrameIndex));
        return true;
    }

    // NRD ガイドは同じコマンドリスト内で生成・利用し、以前の法線と viewZ は NRD が保持する。
    // そのため、従来のフレームスロット別の複製を共有の1組へ置き換える。
    // 全解像度テクスチャ5枚を3スロット分から1組へ削減し、各スロットは記録時の組を参照する。
    // これによりリサイズ時も、実行中のフレームが使うテクスチャを解放しない。
    array<ComPtr<ID3D12Resource>, 5> g_SharedGuides;

    bool EnsureSharedGuide(UINT index, DXGI_FORMAT format, UINT width, UINT height)
    {
        auto& guide = g_SharedGuides[index];
        if (guide && guide->GetDesc().Width == width && guide->GetDesc().Height == height)
        {
            return true;
        }
        const auto heap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_DEFAULT);
        const auto description =
            CD3DX12_RESOURCE_DESC::Tex2D(format, width, height, 1, 1, 1, 0, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        ComPtr<ID3D12Resource> created;
        if (FAILED(g_Device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &description,
                                                     D3D12FixBufferState(&heap, &description, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE), nullptr,
                                                     IID_PPV_ARGS(&created))))
        {
            return false;
        }
        created->SetName(index < 4 ? L"NRD Primary Surface Guide (shared)" : L"NRD Ambient Guide (shared)");
        guide = move(created);
        return true;
    }

    bool EnsureDenoiser(FrameResources& frame)
    {
        if (!NrdDenoiser::IsCompiled() || !g_ComposeShadow)
        {
            return false;
        }
        constexpr DXGI_FORMAT formats[] = {DXGI_FORMAT_R16G16_FLOAT, DXGI_FORMAT_R10G10B10A2_UNORM,
                                           DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_R16_FLOAT, DXGI_FORMAT_R16_FLOAT};
        for (UINT index = 0; index < 5; ++index)
        {
            if (!EnsureSharedGuide(index, formats[index], frame.Width, frame.Height))
            {
                return false;
            }
            auto& slotGuide = index < 4 ? frame.Guides[index] : frame.AmbientGuide;
            if (slotGuide == g_SharedGuides[index])
            {
                continue;
            }
            slotGuide = g_SharedGuides[index];
            D3D12_UNORDERED_ACCESS_VIEW_DESC uav{};
            uav.Format = formats[index];
            uav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
            g_Device->CreateUnorderedAccessView(slotGuide.Get(), nullptr, &uav,
                                                Cpu(kGuideUavStart + g_FrameIndex * 5 + index));
            if (index == 2)
            {
                // Retain this slot's R32 guide and descriptor until its normal frame fence retires.
                D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
                srv.Format = formats[index];
                srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
                srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
                srv.Texture2D.MipLevels = 1;
                g_Device->CreateShaderResourceView(slotGuide.Get(), &srv, Cpu(kComposeViewZSrvStart + g_FrameIndex));
            }
        }
        const bool resize = g_NrdWidth != frame.Width || g_NrdHeight != frame.Height;
        const bool needSun = g_Settings.Denoise && Raytracing::UsesRaytracedShadows();
        const bool needAmbient = g_Settings.Denoise && Raytracing::UsesRaytracedAmbientOcclusion();
        if (resize)
        {
            if ((g_NrdSun || g_NrdAmbient) && !GraphicsDevice::WaitForGpuIdle())
            {
                return false;
            }
            g_NrdSun.reset();
            g_NrdAmbient.reset();
            g_NrdWidth = frame.Width;
            g_NrdHeight = frame.Height;
            g_NrdHistoryValid = g_ShadowHistoryValid = g_AmbientHistoryValid = false;
        }
        if (needSun && !g_NrdSun)
        {
            auto created = make_unique<NrdDenoiser>();
            if (!created->Initialize(g_Device.Get(), NrdSignal::Shadow, frame.Width, frame.Height))
            {
                return false;
            }
            g_NrdSun = move(created);
            g_ShadowHistoryValid = false;
        }
        if (needAmbient && !g_NrdAmbient)
        {
            auto created = make_unique<NrdDenoiser>();
            if (!created->Initialize(g_Device.Get(), NrdSignal::AmbientOcclusion, frame.Width, frame.Height))
            {
                return false;
            }
            g_NrdAmbient = move(created);
            g_AmbientHistoryValid = false;
        }
        return true;
    }

    // 各 BLAS がスクラッチ領域を所有し、独立した構築処理を重ねられるようにする。
    // 後続 BLAS の確保に失敗した場合も、ジオメトリの状態を復元する。
    class GeometryReadBatch
    {
      public:
        explicit GeometryReadBatch(ID3D12GraphicsCommandList* commandList) : m_CommandList(commandList) {}

        void Add(ID3D12Resource* resource, D3D12_RESOURCE_STATES state)
        {
            if (!resource || state == D3D12_RESOURCE_STATE_GENERIC_READ ||
                state == D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE || !m_Resources.emplace(resource, state).second)
            {
                return;
            }
            m_ReadBarriers.push_back(
                CD3DX12_RESOURCE_BARRIER::Transition(resource, state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE));
            m_FinishBarriers.push_back(
                CD3DX12_RESOURCE_BARRIER::Transition(resource, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, state));
        }

        void Begin()
        {
            if (!m_ReadBarriers.empty())
            {
                m_CommandList->ResourceBarrier(static_cast<UINT>(m_ReadBarriers.size()), m_ReadBarriers.data());
            }
        }

        void PrepareUpdate(ID3D12Resource* result)
        {
            // ラスタライティングが Execute による BLAS 更新前に、このスロットの前の TLAS を読む場合がある。
            // 再フィットの前にその読み取りを完了させる。
            if (result)
            {
                m_ReadBarriers.push_back(CD3DX12_RESOURCE_BARRIER::UAV(result));
            }
        }

        void CompleteBuild(BottomLevel& level)
        {
            level.Revision = ++g_BlasRevision;
            m_FinishBarriers.push_back(CD3DX12_RESOURCE_BARRIER::UAV(level.Result.Get()));
        }

        void Finish()
        {
            if (!m_FinishBarriers.empty())
            {
                m_CommandList->ResourceBarrier(static_cast<UINT>(m_FinishBarriers.size()), m_FinishBarriers.data());
                m_FinishBarriers.clear();
            }
        }

        ~GeometryReadBatch()
        {
            Finish();
        }

      private:
        ID3D12GraphicsCommandList* m_CommandList;
        map<ID3D12Resource*, D3D12_RESOURCE_STATES> m_Resources;
        vector<D3D12_RESOURCE_BARRIER> m_ReadBarriers;
        vector<D3D12_RESOURCE_BARRIER> m_FinishBarriers;
    };

    void PrepareBinaryShadowInputs(GeometryReadBatch& reads, const FrameResources& frame)
    {
        for (const auto& [slot, clustered] : frame.BinaryShadowAlphaSlots)
        {
            const auto& entry = frame.SceneGeometry[slot];
            const bool hasTexture = entry.ShadowTexture || entry.Texture;
            const bool readsUv = hasTexture && entry.VertexView.StrideInBytes >= 32;
            if (readsUv)
            {
                reads.Add(entry.Vertices.Get(), entry.VertexState);
            }
            if (readsUv || clustered)
            {
                // Cached CLAS may remap the primitive via this buffer even without any UV lookup.
                reads.Add(entry.Indices.Get(), entry.IndexState);
            }
            if (!entry.ShadowTexture && !entry.TextureAllowsComputeRead)
            {
                // A dynamic opacity bake is already shader-readable. A static base map usually isn't.
                reads.Add(entry.Texture.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            }
        }
    }

    bool EnsureQuantizePipeline()
    {
        if (g_QuantizeTried)
        {
            return g_QuantizePipeline != nullptr;
        }
        g_QuantizeTried = true;
        CD3DX12_ROOT_PARAMETER parameters[3];
        parameters[0].InitAsConstants(4, 0);
        parameters[1].InitAsShaderResourceView(0);
        parameters[2].InitAsUnorderedAccessView(0);
        CD3DX12_ROOT_SIGNATURE_DESC rootDescription(3, parameters, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE);
        ComPtr<ID3DBlob> serialized, errors;
        if (FAILED(D3D12SerializeRootSignature(&rootDescription, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, &errors)) ||
            FAILED(PersistentPsoCache::CreateRootSignature(g_Device, 0, serialized->GetBufferPointer(), serialized->GetBufferSize(),
                                                 IID_PPV_ARGS(&g_QuantizeRoot))))
        {
            WriteGraphicsLog("DXR: BLAS quantize root signature failed; 32bit BLAS vertices are used\n");
            return false;
        }
        auto compileQuantize = [&](bool sm610) -> bool {
            ComPtr<ID3DBlob> shader, compileErrors;
            const D3D_SHADER_MACRO defines610[] = {{"USE_SM610", "1"}, {nullptr, nullptr}};
            const HRESULT hr = D3DCompileFromFile(
                L"shader/hlsl/BlasQuantizeCS.hlsl", sm610 ? defines610 : nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
                "main", sm610 ? "cs_6_10" : "cs_6_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &shader, &compileErrors);
            if (FAILED(hr) || !shader)
            {
                if (!sm610)
                {
                    WriteGraphicsLog("DXR: BlasQuantizeCS compile failed: %s\n",
                                     compileErrors ? static_cast<const char*>(compileErrors->GetBufferPointer()) : "");
                }
                return false;
            }
            D3D12_COMPUTE_PIPELINE_STATE_DESC description{};
            description.pRootSignature = g_QuantizeRoot.Get();
            description.CS = CD3DX12_SHADER_BYTECODE(shader.Get());
            if (FAILED(PersistentPsoCache::Compute(g_Device.Get(), description, g_QuantizePipeline)))
            {
                if (!sm610)
                {
                    WriteGraphicsLog("DXR: BlasQuantizeCS pipeline creation failed\n");
                }
                g_QuantizePipeline.Reset();
                return false;
            }
            return true;
        };
        const bool useSm610 = GraphicsDevice::GetFeatureCapabilities().ShaderModel610;
        const bool sm610Ready = useSm610 && compileQuantize(true);
        if (sm610Ready)
        {
            WriteGraphicsLog("DXR: BlasQuantizeCS upgraded to SM 6.10 Group Wave Index reduction\n");
        }
        else if (!compileQuantize(false))
        {
            g_QuantizeRoot.Reset();
            return false;
        }
        g_QuantizePipeline->SetName(L"BLAS Vertex Quantize");
        return true;
    }

    VertexSourceKey MakeVertexSourceKey(const RaytracingGeometry& geometry)
    {
        return VertexSourceKey(geometry.VertexView.BufferLocation, geometry.VertexView.SizeInBytes,
                               geometry.VertexView.StrideInBytes);
    }

    // 16bit SNORM の量子化誤差（AABB 半幅 / 32767 の半分）がワールド空間の許容値以内なら量子化する。
    bool WantsQuantizedVertices(const RaytracingGeometry& geometry)
    {
        const UINT stride = geometry.VertexView.StrideInBytes;
        if (!g_Settings.QuantizeBlasVertices || stride < sizeof(XMFLOAT3) || (stride & 3u) != 0 ||
            (geometry.VertexView.BufferLocation & 3ull) != 0 || geometry.VertexView.SizeInBytes < stride * 3)
        {
            return false;
        }
        if (geometry.Skinned)
        {
            return EnsureQuantizePipeline();
        }
        if (!(geometry.ObjectRadius > 0.0f))
        {
            return false;
        }
        const XMMATRIX world = XMLoadFloat4x4(&geometry.World);
        const float scale =
            (std::max)({XMVectorGetX(XMVector3Length(world.r[0])), XMVectorGetX(XMVector3Length(world.r[1])),
                        XMVectorGetX(XMVector3Length(world.r[2]))});
        const float worldError = geometry.ObjectRadius * scale / 32767.0f * 0.5f;
        return worldError <= (std::max)(g_Settings.BlasQuantizationMaxError, 0.0f) && EnsureQuantizePipeline();
    }

    bool EnsureCompactionBuffers(FrameResources& frame)
    {
        const UINT64 bytes = static_cast<UINT64>(kMaximumInstances) * sizeof(UINT64);
        if (!frame.CompactionSizes)
        {
            if (!EnsureBuffer(frame.CompactionSizes, bytes, D3D12_HEAP_TYPE_DEFAULT,
                              D3D12_RESOURCE_STATE_UNORDERED_ACCESS, L"BLAS Compaction Sizes"))
            {
                return false;
            }
        }
        if (!frame.CompactionReadback)
        {
            if (!EnsureBuffer(frame.CompactionReadback, bytes, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST,
                              L"BLAS Compaction Readback"))
            {
                return false;
            }
        }
        return true;
    }

    // 同じフレームスロットの前回コマンドは完了済み（Retired と同じ前提）なので、前回照会したサイズを読める。
    void ApplyPendingCompaction(ID3D12GraphicsCommandList4* commandList, FrameResources& frame)
    {
        if (frame.CompactionPending.empty())
        {
            frame.CompactionReadbackValid = false;
            return;
        }
        const UINT count = static_cast<UINT>(frame.CompactionPending.size());
        const UINT64* sizes = nullptr;
        void* mapped = nullptr;
        const D3D12_RANGE readRange{0, static_cast<SIZE_T>(count) * sizeof(UINT64)};
        if (frame.CompactionReadbackValid && frame.CompactionReadback &&
            SUCCEEDED(frame.CompactionReadback->Map(0, &readRange, &mapped)))
        {
            sizes = static_cast<const UINT64*>(mapped);
        }
        vector<D3D12_RESOURCE_BARRIER> barriers;
        for (UINT index = 0; index < count; ++index)
        {
            const auto& key = frame.CompactionPending[index];
            auto& cache = BlasCache(frame, key);
            const auto found = cache.find(key);
            if (found == cache.end() || found->second.CompactionQuery != index)
            {
                continue;
            }
            BottomLevel& level = found->second;
            level.CompactionQuery = UINT_MAX;
            if (!sizes || level.Compacted || !level.Result || !g_Settings.CompactStaticBlas)
            {
                continue;
            }
            const UINT64 current = level.Result->GetDesc().Width;
            const UINT64 compactedSize = sizes[index];
            // 圧縮の効果がない（または無効値）なら再照会しない。
            if (compactedSize == 0 || compactedSize > current || current - compactedSize < 4096)
            {
                level.Compacted = true;
                continue;
            }
            ComPtr<ID3D12Resource> compacted;
            if (!EnsureBuffer(compacted, compactedSize, D3D12_HEAP_TYPE_DEFAULT,
                              D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE, L"Scene BLAS (compacted)"))
            {
                continue;
            }
            level.Revision = ++g_BlasRevision;
            commandList->CopyRaytracingAccelerationStructure(compacted->GetGPUVirtualAddress(),
                                                             level.Result->GetGPUVirtualAddress(),
                                                             D3D12_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE_COMPACT);
            // 旧 BLAS は、このコマンドリストの前段（前回 TLAS を読むラスタライティング）から参照され得る。
            // スロットのフェンス完了まで保持する。
            frame.Retired.push_back(level.Result);
            if (level.Scratch)
            {
                frame.Retired.push_back(level.Scratch);
                level.Scratch.Reset();
            }
            level.UncompactedBytes = current;
            level.Result = move(compacted);
            level.Compacted = true;
            barriers.push_back(CD3DX12_RESOURCE_BARRIER::UAV(level.Result.Get()));
        }
        if (mapped)
        {
            const D3D12_RANGE noWrite{0, 0};
            frame.CompactionReadback->Unmap(0, &noWrite);
        }
        frame.CompactionPending.clear();
        frame.CompactionReadbackValid = false;
        if (!barriers.empty())
        {
            // TLAS 構築とレイ判定の前にコピー結果を可視化する。
            commandList->ResourceBarrier(static_cast<UINT>(barriers.size()), barriers.data());
        }
    }

    // ビルド済み静的 BLAS のコンパクションサイズを照会する（ビルドと同時に照会できなかったもの）。
    void QueryCompaction(ID3D12GraphicsCommandList4* commandList, FrameResources& frame, const GeometryKey& key,
                         BottomLevel& level)
    {
        if (!g_Settings.CompactStaticBlas || !level.AllowsCompaction || level.Compacted ||
            level.CompactionQuery != UINT_MAX || !level.Result || level.LastBuilt == g_Serial ||
            frame.CompactionPending.size() >= kMaximumInstances || !EnsureCompactionBuffers(frame))
        {
            return;
        }
        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_DESC query{};
        query.InfoType = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_COMPACTED_SIZE;
        query.DestBuffer = frame.CompactionSizes->GetGPUVirtualAddress() +
                           static_cast<UINT64>(frame.CompactionPending.size()) * sizeof(UINT64);
        const D3D12_GPU_VIRTUAL_ADDRESS source = level.Result->GetGPUVirtualAddress();
        commandList->EmitRaytracingAccelerationStructurePostbuildInfo(&query, 1, &source);
        level.CompactionQuery = static_cast<UINT>(frame.CompactionPending.size());
        frame.CompactionPending.push_back(key);
    }

    // 量子化が必要な頂点ソースを 1 ソース 1 グループでまとめてディスパッチする。
    // 戻り値: 頂点ソース → BLAS 入力に使える量子化バッファ（NON_PIXEL_SHADER_RESOURCE 状態）。
    map<VertexSourceKey, ID3D12Resource*> QuantizeVertexSources(
        ID3D12GraphicsCommandList4* commandList, FrameResources& frame,
        const map<VertexSourceKey, const RaytracingGeometry*>& sources)
    {
        map<VertexSourceKey, ID3D12Resource*> ready;
        if (sources.empty() || !g_QuantizePipeline)
        {
            return ready;
        }
        vector<pair<PackedVertices*, const RaytracingGeometry*>> dispatches;
        vector<D3D12_RESOURCE_BARRIER> toWrite;
        for (const auto& [key, geometry] : sources)
        {
            PackedVertices& packed = frame.PackedSources[key];
            packed.LastUsed = g_Serial;
            if (packed.LastWritten == g_Serial && packed.Buffer)
            {
                ready[key] = packed.Buffer.Get();
                continue;
            }
            const UINT vertexCount = geometry->VertexView.SizeInBytes / geometry->VertexView.StrideInBytes;
            const UINT64 bytes = kPackedPositionOffset + static_cast<UINT64>(vertexCount) * kPackedStride;
            ID3D12Resource* previous = packed.Buffer.Get();
            if (!EnsureBuffer(packed.Buffer, bytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                              L"BLAS Quantized Vertices"))
            {
                frame.PackedSources.erase(key);
                continue;
            }
            if (packed.Buffer.Get() != previous)
            {
                packed.State = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
            }
            if (packed.State != D3D12_RESOURCE_STATE_UNORDERED_ACCESS)
            {
                toWrite.push_back(CD3DX12_RESOURCE_BARRIER::Transition(packed.Buffer.Get(), packed.State,
                                                                       D3D12_RESOURCE_STATE_UNORDERED_ACCESS));
                packed.State = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
            }
            dispatches.emplace_back(&packed, geometry);
            ready[key] = packed.Buffer.Get();
        }
        if (!toWrite.empty())
        {
            commandList->ResourceBarrier(static_cast<UINT>(toWrite.size()), toWrite.data());
        }
        if (dispatches.empty())
        {
            return ready;
        }
        RenderProfiler::ScopedEvent profile("BLAS Vertex Quantize", commandList);
        commandList->SetComputeRootSignature(g_QuantizeRoot.Get());
        commandList->SetPipelineState(g_QuantizePipeline.Get());
        vector<D3D12_RESOURCE_BARRIER> toRead;
        toRead.reserve(dispatches.size());
        for (auto& [packed, geometry] : dispatches)
        {
            const UINT constants[4] = {geometry->VertexView.SizeInBytes / geometry->VertexView.StrideInBytes,
                                       geometry->VertexView.StrideInBytes, 0u, 0u};
            commandList->SetComputeRoot32BitConstants(0, 4, constants, 0);
            commandList->SetComputeRootShaderResourceView(1, geometry->VertexView.BufferLocation);
            commandList->SetComputeRootUnorderedAccessView(2, packed->Buffer->GetGPUVirtualAddress());
            commandList->Dispatch(1, 1, 1);
            packed->LastWritten = g_Serial;
            packed->State = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
            toRead.push_back(CD3DX12_RESOURCE_BARRIER::Transition(packed->Buffer.Get(),
                                                                  D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                                                  D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE));
        }
        // 量子化結果（頂点と Transform3x4）を BLAS 構築入力として読める状態にする。
        commandList->ResourceBarrier(static_cast<UINT>(toRead.size()), toRead.data());
        return ready;
    }

    // D3D12 標準 RT Clusters の構築フラグ。SM 6.10 では反射 / GI が CommittedTriangleObjectPositions で
    // ヒット三角形の頂点を読むので ALLOW_DATA_ACCESS を付ける（CLAS スロットの大きさもこのフラグで決まる）。
    D3D12_RTAS_OPERATION_FLAGS StandardClusterFlags()
    {
        return GraphicsDevice::GetFeatureCapabilities().ShaderModel610
                   ? D3D12_RTAS_OPERATION_FLAG_FAST_TRACE | D3D12_RTAS_OPERATION_FLAG_ALLOW_DATA_ACCESS
                   : D3D12_RTAS_OPERATION_FLAG_FAST_TRACE;
    }

    // クラスター BLAS の PrimitiveIndex はクラスター内の番号になる。元の三角形番号に戻せるよう、クラスターの
    // GeometryIndex（24bit、どの SM の RayQuery でも CommittedGeometryIndex / CandidateGeometryIndex で読める）に
    // 戻し方を入れる。ClusterPrimitive.hlsli の ResolveClusterPrimitive と一致させる。
    //   0..0x7FFFFF          : クラスターの先頭三角形番号（通常 BLAS は GeometryIndex = 0 なのでそのまま一致）
    //   0x800000 | slot      : CLAS キャッシュ。slot = VG クラスター番号 × 2 + 分割番号（メッシュに依存しないので
    //                          使い回す CLAS に焼き込める）。slot → 先頭三角形番号の表は VG のレイ用メッシュの
    //                          アリーナ（StreamedRayArena）がインデックスバッファのリソース先頭に置く。
    constexpr UINT kClusterGeometryTableBit = 0x800000u;
    constexpr UINT kClusterGeometryValueMask = 0x7FFFFFu;
    constexpr UINT kClusterGeometryFlags =
        static_cast<UINT>(D3D12_RTAS_CLUSTERED_GEOMETRY_FLAG_OPAQUE) |
        static_cast<UINT>(D3D12_RTAS_CLUSTERED_GEOMETRY_FLAG_NO_DUPLICATE_ANYHIT_INVOCATION);
    UINT CachedClusterSlot(uint32_t cluster, uint32_t part)
    {
        return cluster * 2u + part;
    }

    // クラスター BLAS の分割：1 クラスター最大 64 三角形。VG のルートフォールバックはページ階層の
    // クラスター境界を保つ。NVAPI 版と D3D12 標準版で共通。
    // クラスター BLAS の入力の索引数。GPU で組み立てた VG のレイ用メッシュ（RayClusterPositions あり）は
    // CPU 側に頂点・索引を持たないので IndexCount を使う。
    UINT64 ClusterIndexCount(const StaticMeshData& mesh)
    {
        return mesh.RayClusterPositions ? UINT64(mesh.IndexCount) : UINT64(mesh.CpuIndices.size());
    }

    // 三角形順に展開した位置の GPU アドレス（GPU で組み立て済みのとき）。0 なら CPU で展開してアップロードする。
    D3D12_GPU_VIRTUAL_ADDRESS GpuClusterPositions(const StaticMeshData& mesh)
    {
        return mesh.RayClusterPositions ? mesh.RayClusterPositions->GetGPUVirtualAddress() : 0;
    }

    // clusterStarts：各クラスターの先頭三角形番号（インデックスバッファ内）。VG のレイ用メッシュは差分更新の
    // アリーナに置くので連続とは限らない（VirtualGeometryRayTriangleStarts。空き部分は縮退三角形）。
    bool PartitionClusterTriangles(const StaticMeshData& mesh, vector<UINT>& clusterTriangles,
                                   vector<UINT>& clusterStarts)
    {
        const UINT64 indexCount = ClusterIndexCount(mesh);
        if (indexCount == 0 || indexCount % 3 || indexCount > 3'000'000)
        {
            return false;
        }
        clusterTriangles.clear();
        clusterStarts.clear();
        const UINT64 triangleCount = indexCount / 3;
        const auto& counts = mesh.VirtualGeometryRootTriangleCounts;
        const auto& starts = mesh.VirtualGeometryRayTriangleStarts;
        if (mesh.VirtualGeometryRootFallback)
        {
            if (!starts.empty() && starts.size() != counts.size())
            {
                return false;
            }
            // Preserve the page hierarchy's root cluster boundaries. Expanded vertices
            // keep local indexing independent of the compressed page representation.
            UINT running = 0;
            for (size_t i = 0; i < counts.size(); ++i)
            {
                UINT start = starts.empty() ? running : starts[i];
                if (UINT64(start) + counts[i] > triangleCount)
                {
                    return false;
                }
                running += counts[i];
                for (UINT remaining = counts[i]; remaining > 0;)
                {
                    const UINT triangles = (min)(remaining, 64u);
                    clusterTriangles.push_back(triangles);
                    clusterStarts.push_back(start);
                    start += triangles;
                    remaining -= triangles;
                }
            }
            // 連続配置（starts なし）のときは索引をちょうど使い切ること
            if (starts.empty() && UINT64(running) != triangleCount)
            {
                return false;
            }
        }
        else
        {
            UINT start = 0;
            for (UINT remaining = static_cast<UINT>(triangleCount); remaining > 0;)
            {
                const UINT triangles = (min)(remaining, 64u);
                clusterTriangles.push_back(triangles);
                clusterStarts.push_back(start);
                start += triangles;
                remaining -= triangles;
            }
        }
        return !clusterTriangles.empty();
    }

    // 頂点を三角形順に展開した位置（クラスターごとに連続）と、0..191 のローカルインデックスを書く。
    bool WriteExpandedClusterInputs(const StaticMeshData& mesh, BYTE* bytes, UINT64 positionOffset,
                                    UINT64 indexOffset, UINT verticesPerCluster)
    {
        const auto& indices = mesh.CpuIndices;
        auto* positions = reinterpret_cast<XMFLOAT3*>(bytes + positionOffset);
        // GPU で組み立て済みなら位置は書かない（CpuIndices は空）
        for (size_t i = 0; !mesh.RayClusterPositions && i < indices.size(); ++i)
        {
            if (indices[i] >= mesh.CpuVertices.size())
            {
                return false;
            }
            positions[i] = mesh.CpuVertices[indices[i]].Position;
        }
        auto* localIndices = reinterpret_cast<uint16_t*>(bytes + indexOffset);
        for (UINT i = 0; i < verticesPerCluster; ++i)
        {
            localIndices[i] = static_cast<uint16_t>(i);
        }
        return true;
    }

    bool BuildClusteredBottomLevel(ID3D12GraphicsCommandList4* commands, const StaticMeshData& mesh,
                                   BottomLevel& level, FrameResources& frame)
    {
        using TriangleArgs = NVAPI_D3D12_RAYTRACING_ACCELERATION_STRUCTURE_MULTI_INDIRECT_TRIANGLE_CLUSTER_ARGS;
        using BlasArgs = NVAPI_D3D12_RAYTRACING_ACCELERATION_STRUCTURE_MULTI_INDIRECT_CLUSTER_ARGS;
        using Inputs = NVAPI_D3D12_RAYTRACING_MULTI_INDIRECT_CLUSTER_OPERATION_INPUTS;
        using Sizes = NVAPI_D3D12_RAYTRACING_MULTI_INDIRECT_CLUSTER_OPERATION_REQUIREMENTS_INFO;
        const UINT64 indexCount = ClusterIndexCount(mesh);
        const D3D12_GPU_VIRTUAL_ADDRESS gpuPositions = GpuClusterPositions(mesh);
        vector<UINT> clusterTriangles, clusterStarts;
        if (!PartitionClusterTriangles(mesh, clusterTriangles, clusterStarts))
        {
            return false;
        }
        constexpr UINT trianglesPerCluster = 64;
        constexpr UINT verticesPerCluster = trianglesPerCluster * 3;
        const UINT count = static_cast<UINT>(clusterTriangles.size());
        Inputs triangles{};
        triangles.maxArgCount = count;
        triangles.type = NVAPI_D3D12_RAYTRACING_MULTI_INDIRECT_CLUSTER_OPERATION_TYPE_BUILD_CLAS_FROM_TRIANGLES;
        triangles.flags = NVAPI_D3D12_RAYTRACING_MULTI_INDIRECT_CLUSTER_OPERATION_FLAG_FAST_TRACE;
        // maxGeometryIndexValue：GeometryIndex にクラスターの先頭三角形番号を入れる（kClusterGeometryTableBit 参照）
        triangles.trianglesDesc = {DXGI_FORMAT_R32G32B32_FLOAT, static_cast<UINT>(indexCount / 3), 1,
                                   trianglesPerCluster, verticesPerCluster,
                                   static_cast<UINT>(indexCount / 3), static_cast<UINT>(indexCount), 0};
        Inputs blas{};
        blas.maxArgCount = 1;
        blas.type = NVAPI_D3D12_RAYTRACING_MULTI_INDIRECT_CLUSTER_OPERATION_TYPE_BUILD_BLAS_FROM_CLAS;
        blas.mode = NVAPI_D3D12_RAYTRACING_MULTI_INDIRECT_CLUSTER_OPERATION_MODE_EXPLICIT_DESTINATIONS;
        blas.flags = triangles.flags;
        blas.clasDesc = {count, count};
        Sizes clusterSizes{}, blasSizes{};
        const auto requirements = [&](const Inputs& inputs, Sizes& sizes) {
            NVAPI_GET_RAYTRACING_MULTI_INDIRECT_CLUSTER_OPERATION_REQUIREMENTS_INFO_PARAMS params{
                NVAPI_GET_RAYTRACING_MULTI_INDIRECT_CLUSTER_OPERATION_REQUIREMENTS_INFO_PARAMS_VER, &inputs, &sizes};
            return g_ClusterApi.Requirements(g_Device.Get(), &params) == NVAPI_OK && sizes.resultDataMaxSizeInBytes > 0;
        };
        if (!requirements(triangles, clusterSizes) || !requirements(blas, blasSizes))
        {
            return false;
        }
        const UINT64 blasArgsOffset = sizeof(TriangleArgs) * count;
        const UINT64 positionOffset = blasArgsOffset + sizeof(BlasArgs);
        const UINT64 indexOffset = positionOffset + (gpuPositions ? 0 : sizeof(XMFLOAT3) * indexCount);
        const UINT64 blasAddressOffset = (indexOffset + verticesPerCluster * sizeof(uint16_t) + 7) & ~UINT64{7};
        ComPtr<ID3D12Resource> upload, addresses, blasAddress, blasSize, clusters, result, scratch;
        const auto allocate = [](auto& buffer, UINT64 bytes, D3D12_RESOURCE_STATES state, const wchar_t* name) {
            return EnsureBuffer(buffer, bytes, D3D12_HEAP_TYPE_DEFAULT, state, name);
        };
        if (!EnsureBuffer(upload, blasAddressOffset + sizeof(UINT64), D3D12_HEAP_TYPE_UPLOAD,
                          D3D12_RESOURCE_STATE_GENERIC_READ, L"Mega Geometry Build Inputs") ||
            !allocate(addresses, count * sizeof(UINT64), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, L"CLAS Addresses") ||
            !allocate(blasAddress, sizeof(UINT64), D3D12_RESOURCE_STATE_COPY_DEST, L"Cluster BLAS Address") ||
            !allocate(blasSize, sizeof(UINT), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, L"Cluster BLAS Size") ||
            !allocate(clusters, clusterSizes.resultDataMaxSizeInBytes,
                      D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE, L"Mega Geometry CLAS") ||
            !allocate(result, blasSizes.resultDataMaxSizeInBytes,
                      D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE, L"Mega Geometry BLAS") ||
            !allocate(scratch, (max)({clusterSizes.scratchDataSizeInBytes, blasSizes.scratchDataSizeInBytes, NvU64{256}}),
                      D3D12_RESOURCE_STATE_UNORDERED_ACCESS, L"Mega Geometry Scratch"))
        {
            return false;
        }
        void* mapped = nullptr;
        const CD3DX12_RANGE noRead(0, 0);
        if (FAILED(upload->Map(0, &noRead, &mapped)))
        {
            return false;
        }
        auto* bytes = static_cast<BYTE*>(mapped);
        if (!WriteExpandedClusterInputs(mesh, bytes, positionOffset, indexOffset, verticesPerCluster))
        {
            upload->Unmap(0, &noRead);
            return false;
        }
        const auto inputAddress = upload->GetGPUVirtualAddress();
        for (UINT i = 0; i < count; ++i)
        {
            const UINT start = clusterStarts[i] * 3; // 展開位置の先頭（頂点単位）
            TriangleArgs args{};
            args.clusterId = i;
            args.triangleCount = clusterTriangles[i];
            args.vertexCount = args.triangleCount * 3;
            args.indexFormat = NVAPI_D3D12_RAYTRACING_MULTI_INDIRECT_CLUSTER_OPERATION_INDEX_FORMAT_16BIT;
            // D3D12 標準版と同じ符号化：GeometryIndex = 先頭三角形番号（ClusterPrimitive.hlsli で元の番号に戻す）
            args.baseGeometryIndexAndFlags =
                static_cast<UINT>(NVAPI_D3D12_RAYTRACING_MULTI_INDIRECT_CLUSTER_OPERATION_GEOMETRY_FLAG_OPAQUE) |
                static_cast<UINT>(
                    NVAPI_D3D12_RAYTRACING_MULTI_INDIRECT_CLUSTER_OPERATION_GEOMETRY_FLAG_NO_DUPLICATE_ANYHIT_INVOCATION) |
                (start / 3);
            args.indexBuffer = inputAddress + indexOffset;
            args.vertexBuffer = (gpuPositions ? gpuPositions : inputAddress + positionOffset) + start * sizeof(XMFLOAT3);
            memcpy(bytes + sizeof(TriangleArgs) * i, &args, sizeof(args));
        }
        const BlasArgs blasArgs{count, 0, addresses->GetGPUVirtualAddress()};
        memcpy(bytes + blasArgsOffset, &blasArgs, sizeof(blasArgs));
        const UINT64 resultAddress = result->GetGPUVirtualAddress();
        memcpy(bytes + blasAddressOffset, &resultAddress, sizeof(resultAddress));
        upload->Unmap(0, nullptr);

        const auto execute = [&](const Inputs& inputs, UINT64 destination, UINT64 arguments, UINT64 stride,
                                 UINT64 outputAddresses) {
            NVAPI_D3D12_RAYTRACING_MULTI_INDIRECT_CLUSTER_OPERATION_DESC desc{};
            desc.inputs = inputs;
            desc.batchResultData = destination;
            desc.batchScratchData = scratch->GetGPUVirtualAddress();
            desc.indirectArgArray = {arguments, stride};
            desc.destinationAddressArray = {outputAddresses, outputAddresses ? sizeof(UINT64) : 0};
            if (inputs.mode == NVAPI_D3D12_RAYTRACING_MULTI_INDIRECT_CLUSTER_OPERATION_MODE_EXPLICIT_DESTINATIONS)
            {
                desc.resultSizeArray = {blasSize->GetGPUVirtualAddress(), sizeof(UINT)};
            }
            NVAPI_RAYTRACING_EXECUTE_MULTI_INDIRECT_CLUSTER_OPERATION_PARAMS params{
                NVAPI_RAYTRACING_EXECUTE_MULTI_INDIRECT_CLUSTER_OPERATION_PARAMS_VER, &desc};
            return g_ClusterApi.Execute(commands, &params) == NVAPI_OK;
        };
        frame.Retired.insert(frame.Retired.end(), {upload, addresses, blasAddress, blasSize, scratch, clusters, result});
        RenderProfiler::ScopedEvent profile("RTX Mega Geometry CLAS / BLAS", commands);
        commands->CopyBufferRegion(blasAddress.Get(), 0, upload.Get(), blasAddressOffset, sizeof(UINT64));
        if (!execute(triangles, clusters->GetGPUVirtualAddress(), inputAddress, sizeof(TriangleArgs),
                     addresses->GetGPUVirtualAddress()))
        {
            return false;
        }
        const D3D12_RESOURCE_BARRIER barriers[] = {
            CD3DX12_RESOURCE_BARRIER::UAV(clusters.Get()),
            CD3DX12_RESOURCE_BARRIER::UAV(scratch.Get()),
            CD3DX12_RESOURCE_BARRIER::Transition(blasAddress.Get(), D3D12_RESOURCE_STATE_COPY_DEST,
                                                 D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
            CD3DX12_RESOURCE_BARRIER::Transition(addresses.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                                 D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)};
        commands->ResourceBarrier(_countof(barriers), barriers);
        if (!execute(blas, result->GetGPUVirtualAddress(), inputAddress + blasArgsOffset, sizeof(BlasArgs),
                     blasAddress->GetGPUVirtualAddress()))
        {
            return false;
        }
        level.ClasReferences.reset();
        level.Clusters = clusters;
        level.Result = result;
        level.LastBuilt = g_Serial;
        return true;
    }

    // D3D12 標準の RT Clusters（Agility SDK 1.722+）版。NVAPI 版と同じ入力・同じ結果（CLAS → BLAS）を
    // ID3D12CommandListRaytracing2::ExecuteIndirectRTASOperations で作る。DX12_RT_CLUSTERS=1 のときだけ使う
    // （全 PSO に RAYQUERY_ALLOW_CLUSTERED_GEOMETRY_ON_PRE_SM69_SHADERS を付けてあるのが前提）。
    bool BuildStandardClusteredBottomLevel(ID3D12GraphicsCommandList4* commands, const StaticMeshData& mesh,
                                           BottomLevel& level, FrameResources& frame)
    {
        ComPtr<ID3D12DeviceRaytracing2> device;
        ComPtr<ID3D12CommandListRaytracing2> clusterCommands;
        if (FAILED(g_Device.As(&device)) || FAILED(commands->QueryInterface(IID_PPV_ARGS(&clusterCommands))))
        {
            return false;
        }
        using TriangleArgs = D3D12_RTAS_OPERATION_BUILD_CLAS_FROM_TRIANGLES_ARGS;
        using BlasArgs = D3D12_RTAS_OPERATION_BUILD_BLAS_FROM_CLAS_ARGS;
        const UINT64 indexCount = ClusterIndexCount(mesh);
        const D3D12_GPU_VIRTUAL_ADDRESS gpuPositions = GpuClusterPositions(mesh);
        vector<UINT> clusterTriangles, clusterStarts;
        if (!PartitionClusterTriangles(mesh, clusterTriangles, clusterStarts))
        {
            return false;
        }
        constexpr UINT trianglesPerCluster = 64;
        constexpr UINT verticesPerCluster = trianglesPerCluster * 3;
        const UINT count = static_cast<UINT>(clusterTriangles.size());
        const UINT totalTriangles = static_cast<UINT>(indexCount / 3);

        D3D12_RTAS_CLUSTER_TRIANGLES_INPUTS_DESC trianglesDesc{};
        trianglesDesc.ClusterLimits.MaxArgCount = count;
        trianglesDesc.ClusterLimits.MaxGeometryIndexValue = totalTriangles;
        trianglesDesc.ClusterLimits.MaxUniqueGeometryIndexAndFlagsCountPerCluster = 1;
        trianglesDesc.ClusterLimits.MaxTriangleCountPerCluster = trianglesPerCluster;
        trianglesDesc.ClusterLimits.MaxUniqueVertexIndexCountPerCluster = verticesPerCluster;
        trianglesDesc.ClusterLimits.MaxTotalTriangleCount = totalTriangles;
        trianglesDesc.ClusterLimits.MaxSumOfUniqueVertexIndexCounts = static_cast<UINT>(indexCount);
        trianglesDesc.ClusterLimits.MaxOpacityMicromapIndicesPerCluster = 0;
        trianglesDesc.Flags = StandardClusterFlags();
        trianglesDesc.Mode = D3D12_RTAS_OPERATION_MODE_IMPLICIT_DESTINATIONS;
        trianglesDesc.VertexFormat = D3D12_VERTEX_FORMAT_FLOAT32_3;
        trianglesDesc.IndexFormat = D3D12_INDEX_FORMAT_UINT16;
        trianglesDesc.GeometryIndexAndFlagsIndexFormat = D3D12_INDEX_FORMAT_NONE;
        trianglesDesc.OpacityMicromapIndexFormat = D3D12_INDEX_FORMAT_NONE;
        trianglesDesc.MinPositionTruncateBitCount = 0;
        D3D12_RTAS_OPERATION_INPUTS trianglesInputs{};
        trianglesInputs.Type = D3D12_RTAS_OPERATION_TYPE_BUILD_CLAS_FROM_TRIANGLES;
        trianglesInputs.pClusterTrianglesDesc = &trianglesDesc;

        D3D12_RTAS_CLAS_INPUTS_DESC blasDesc{};
        blasDesc.Flags = StandardClusterFlags();
        blasDesc.MaxArgCount = 1;
        blasDesc.Mode = D3D12_RTAS_OPERATION_MODE_EXPLICIT_DESTINATIONS;
        blasDesc.MaxTotalClasCount = count;
        blasDesc.MaxClasCountPerArg = count;
        D3D12_RTAS_OPERATION_INPUTS blasInputs{};
        blasInputs.Type = D3D12_RTAS_OPERATION_TYPE_BUILD_BLAS_FROM_CLAS;
        blasInputs.pClasDesc = &blasDesc;

        D3D12_RTAS_OPERATION_PREBUILD_INFO clusterSizes{}, blasSizes{};
        device->GetRTASOperationPrebuildInfo(&trianglesInputs, &clusterSizes);
        device->GetRTASOperationPrebuildInfo(&blasInputs, &blasSizes);
        if (clusterSizes.ResultDataMaxSizeInBytes == 0 || blasSizes.ResultDataMaxSizeInBytes == 0)
        {
            return false;
        }

        // アップロード領域：[CLAS 引数 × count][BLAS 引数][引数の個数 ×2][位置][ローカル索引][BLAS の書き込み先]
        const UINT64 blasArgsOffset = sizeof(TriangleArgs) * count;
        const UINT64 argCountOffset = (blasArgsOffset + sizeof(BlasArgs) + 7) & ~UINT64{7};
        const UINT64 positionOffset = argCountOffset + 2 * sizeof(UINT);
        const UINT64 indexOffset = positionOffset + (gpuPositions ? 0 : sizeof(XMFLOAT3) * indexCount);
        const UINT64 blasAddressOffset = (indexOffset + verticesPerCluster * sizeof(uint16_t) + 7) & ~UINT64{7};
        ComPtr<ID3D12Resource> upload, addresses, blasAddress, blasSize, clusters, result, scratch;
        const auto allocate = [](auto& buffer, UINT64 bytes, D3D12_RESOURCE_STATES state, const wchar_t* name) {
            return EnsureBuffer(buffer, bytes, D3D12_HEAP_TYPE_DEFAULT, state, name);
        };
        if (!EnsureBuffer(upload, blasAddressOffset + sizeof(UINT64), D3D12_HEAP_TYPE_UPLOAD,
                          D3D12_RESOURCE_STATE_GENERIC_READ, L"RT Clusters Build Inputs") ||
            !allocate(addresses, count * sizeof(UINT64), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, L"CLAS Addresses") ||
            !allocate(blasAddress, sizeof(UINT64), D3D12_RESOURCE_STATE_COPY_DEST, L"Cluster BLAS Address") ||
            !allocate(blasSize, sizeof(UINT), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, L"Cluster BLAS Size") ||
            !allocate(clusters, clusterSizes.ResultDataMaxSizeInBytes,
                      D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE, L"RT Clusters CLAS") ||
            !allocate(result, blasSizes.ResultDataMaxSizeInBytes,
                      D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE, L"RT Clusters BLAS") ||
            !allocate(scratch, (max)({clusterSizes.ScratchDataSizeInBytes, blasSizes.ScratchDataSizeInBytes, UINT64{256}}),
                      D3D12_RESOURCE_STATE_UNORDERED_ACCESS, L"RT Clusters Scratch"))
        {
            return false;
        }
        void* mapped = nullptr;
        const CD3DX12_RANGE noRead(0, 0);
        if (FAILED(upload->Map(0, &noRead, &mapped)))
        {
            return false;
        }
        auto* bytes = static_cast<BYTE*>(mapped);
        if (!WriteExpandedClusterInputs(mesh, bytes, positionOffset, indexOffset, verticesPerCluster))
        {
            upload->Unmap(0, &noRead);
            return false;
        }
        const auto inputAddress = upload->GetGPUVirtualAddress();
        for (UINT i = 0; i < count; ++i)
        {
            const UINT start = clusterStarts[i] * 3; // 展開位置の先頭（頂点単位）
            TriangleArgs args{};
            args.ClusterID = i;
            args.ClusterFlags = 0;
            args.TriangleCount = static_cast<UINT16>(clusterTriangles[i]);
            args.UniqueVertexIndexCount = static_cast<UINT16>(clusterTriangles[i] * 3);
            args.BaseGeometryIndexAndFlags = kClusterGeometryFlags | (start / 3); // 先頭三角形番号
            args.VertexBufferStride = sizeof(XMFLOAT3);
            args.IndexBufferStride = sizeof(uint16_t);
            args.VertexBuffer = (gpuPositions ? gpuPositions : inputAddress + positionOffset) + start * sizeof(XMFLOAT3);
            args.IndexBuffer = inputAddress + indexOffset;
            memcpy(bytes + sizeof(TriangleArgs) * i, &args, sizeof(args));
        }
        BlasArgs blasArgs{};
        blasArgs.ClasAddressCount = count;
        blasArgs.ClasAddressStride = sizeof(UINT64);
        blasArgs.ClasAddressArray = addresses->GetGPUVirtualAddress();
        memcpy(bytes + blasArgsOffset, &blasArgs, sizeof(blasArgs));
        const UINT argCounts[2] = {count, 1u};
        memcpy(bytes + argCountOffset, argCounts, sizeof(argCounts));
        const UINT64 resultAddress = result->GetGPUVirtualAddress();
        memcpy(bytes + blasAddressOffset, &resultAddress, sizeof(resultAddress));
        upload->Unmap(0, nullptr);

        const auto execute = [&](const D3D12_RTAS_OPERATION_INPUTS& inputs, bool explicitDestinations,
                                 UINT64 destination, UINT64 arguments, UINT64 stride, UINT64 argCount,
                                 UINT64 outputAddresses) {
            D3D12_RTAS_BATCHED_OPERATION_DATA data{};
            data.AddressResolutionFlags = D3D12_RTAS_OPERATION_ADDRESS_RESOLUTION_FLAG_NONE;
            data.BatchResultData = destination;
            data.BatchScratchData = scratch->GetGPUVirtualAddress();
            // 暗黙の書き込み先：各 CLAS のアドレスを出力する。明示の書き込み先：BLAS の配置先を読む。
            data.ResultAddressArray = {outputAddresses, sizeof(UINT64)};
            if (explicitDestinations)
            {
                data.ResultSizeArray = {blasSize->GetGPUVirtualAddress(), sizeof(UINT)};
            }
            data.IndirectArgumentArray = {arguments, stride};
            data.IndirectArgumentArraySize = argCount;
            D3D12_RTAS_OPERATION_DESC desc{};
            desc.Inputs = inputs;
            desc.pBatchedOperationData = &data;
            clusterCommands->ExecuteIndirectRTASOperations(1, &desc, D3D12_EXECUTE_INDIRECT_RTAS_OPERATIONS_FLAG_NONE);
        };
        frame.Retired.insert(frame.Retired.end(), {upload, addresses, blasAddress, blasSize, scratch, clusters, result});
        RenderProfiler::ScopedEvent profile("RT Clusters CLAS / BLAS", commands);
        commands->CopyBufferRegion(blasAddress.Get(), 0, upload.Get(), blasAddressOffset, sizeof(UINT64));
        execute(trianglesInputs, false, clusters->GetGPUVirtualAddress(), inputAddress, sizeof(TriangleArgs),
                inputAddress + argCountOffset, addresses->GetGPUVirtualAddress());
        const D3D12_RESOURCE_BARRIER barriers[] = {
            CD3DX12_RESOURCE_BARRIER::UAV(clusters.Get()),
            CD3DX12_RESOURCE_BARRIER::UAV(scratch.Get()),
            CD3DX12_RESOURCE_BARRIER::Transition(blasAddress.Get(), D3D12_RESOURCE_STATE_COPY_DEST,
                                                 D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
            CD3DX12_RESOURCE_BARRIER::Transition(addresses.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                                 D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)};
        commands->ResourceBarrier(_countof(barriers), barriers);
        execute(blasInputs, true, result->GetGPUVirtualAddress(), inputAddress + blasArgsOffset, sizeof(BlasArgs),
                inputAddress + argCountOffset + sizeof(UINT), blasAddress->GetGPUVirtualAddress());
        level.ClasReferences.reset();
        level.Clusters = clusters;
        level.Result = result;
        level.LastBuilt = g_Serial;
        return true;
    }

    bool UseStandardClusters()
    {
        return PersistentPsoCache::AllowsClusteredRayQuery();
    }

    // ----------------------------------------------------------------------------------------------
    // CLAS キャッシュ（RT Clusters）
    // VG のクラスターは（ページ世代, クラスター番号, 64 三角形ごとの分割番号）で内容が決まる。一度作った
    // CLAS を固定サイズのスロットに置いて使い回し、ストリーミングで組み合わせが変わったときは
    // 「新しく常駐したクラスターの CLAS」と「CLAS からの BLAS」だけを作る。
    // CLAS は BLAS から参照されるので、生きている BLAS（BottomLevel::ClasReferences）が参照する間は解放しない。
    // 参照が 0 になっても、GPU が使い終えるまで（kFrameCount + 1 フレーム）待ってから解放する。
    struct ClasCache
    {
        using Key = tuple<uint64_t, uint32_t, uint32_t>;
        struct Entry
        {
            UINT64 Address = 0;
            UINT Slot = 0;
            UINT References = 0;
            UINT64 LastUsed = 0;
        };
        static constexpr UINT kSlotsPerChunk = 1024;
        static constexpr UINT kMaximumChunks = 64;
        vector<ComPtr<ID3D12Resource>> Chunks;
        vector<UINT> FreeSlots;
        map<Key, Entry> Entries;
        UINT64 SlotSize = 0;
        UINT64 Builds = 0;
        UINT64 Hits = 0;

        void Reset()
        {
            Entries.clear();
            FreeSlots.clear();
            Chunks.clear();
            SlotSize = 0;
        }

        UINT64 SlotAddress(UINT slot) const
        {
            return Chunks[slot / kSlotsPerChunk]->GetGPUVirtualAddress() + UINT64(slot % kSlotsPerChunk) * SlotSize;
        }

        bool Allocate(UINT& slot)
        {
            if (FreeSlots.empty())
            {
                if (Chunks.size() >= kMaximumChunks)
                {
                    return false;
                }
                ComPtr<ID3D12Resource> chunk;
                if (!EnsureBuffer(chunk, SlotSize * kSlotsPerChunk, D3D12_HEAP_TYPE_DEFAULT,
                                  D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE, L"RT Clusters CLAS Pool"))
                {
                    return false;
                }
                const UINT base = static_cast<UINT>(Chunks.size()) * kSlotsPerChunk;
                Chunks.push_back(move(chunk));
                for (UINT i = kSlotsPerChunk; i-- > 0;)
                {
                    FreeSlots.push_back(base + i);
                }
            }
            slot = FreeSlots.back();
            FreeSlots.pop_back();
            return true;
        }

        void Collect()
        {
            for (auto it = Entries.begin(); it != Entries.end();)
            {
                if (it->second.References == 0 && it->second.LastUsed + kFrameCount + 1 < g_Serial)
                {
                    FreeSlots.push_back(it->second.Slot);
                    it = Entries.erase(it);
                }
                else
                {
                    ++it;
                }
            }
        }

        void Release(const vector<Key>& keys)
        {
            for (const auto& key : keys)
            {
                const auto it = Entries.find(key);
                if (it != Entries.end() && it->second.References > 0)
                {
                    --it->second.References;
                    it->second.LastUsed = g_Serial;
                }
            }
        }
    };

    // BottomLevel の参照解放は終了時の静的破棄順に関係なく安全にする（weak_ptr で生存を確認）。
    const std::shared_ptr<ClasCache> g_ClasCacheOwner = std::make_shared<ClasCache>();
    ClasCache& g_ClasCache = *g_ClasCacheOwner;

    // キャッシュ版：VG のストリーミングメッシュ（VirtualGeometryRayClusterKeys あり）専用。
    // 失敗したら false（呼び出し側がキャッシュなしの構築へ退避する）。
    bool BuildCachedClusteredBottomLevel(ID3D12GraphicsCommandList4* commands, const StaticMeshData& mesh,
                                         BottomLevel& level, FrameResources& frame)
    {
        const auto& clusterKeys = mesh.VirtualGeometryRayClusterKeys;
        const auto& triangleCounts = mesh.VirtualGeometryRootTriangleCounts;
        const auto& indices = mesh.CpuIndices;
        const UINT64 indexCount = ClusterIndexCount(mesh);
        const D3D12_GPU_VIRTUAL_ADDRESS gpuPositions = GpuClusterPositions(mesh);
        if (clusterKeys.empty() || clusterKeys.size() != triangleCounts.size() || indexCount == 0 ||
            indexCount % 3)
        {
            return false;
        }
        ComPtr<ID3D12DeviceRaytracing2> device;
        ComPtr<ID3D12CommandListRaytracing2> clusterCommands;
        if (FAILED(g_Device.As(&device)) || FAILED(commands->QueryInterface(IID_PPV_ARGS(&clusterCommands))))
        {
            return false;
        }
        using TriangleArgs = D3D12_RTAS_OPERATION_BUILD_CLAS_FROM_TRIANGLES_ARGS;
        using BlasArgs = D3D12_RTAS_OPERATION_BUILD_BLAS_FROM_CLAS_ARGS;
        constexpr UINT trianglesPerCluster = 64;
        constexpr UINT verticesPerCluster = trianglesPerCluster * 3;
        const auto trianglesInputsFor = [&](D3D12_RTAS_CLUSTER_TRIANGLES_INPUTS_DESC& desc, UINT args,
                                            UINT triangles, D3D12_RTAS_OPERATION_MODE mode) {
            desc = {};
            desc.ClusterLimits.MaxArgCount = args;
            desc.ClusterLimits.MaxGeometryIndexValue = kClusterGeometryTableBit | kClusterGeometryValueMask;
            desc.ClusterLimits.MaxUniqueGeometryIndexAndFlagsCountPerCluster = 1;
            desc.ClusterLimits.MaxTriangleCountPerCluster = trianglesPerCluster;
            desc.ClusterLimits.MaxUniqueVertexIndexCountPerCluster = verticesPerCluster;
            desc.ClusterLimits.MaxTotalTriangleCount = triangles;
            desc.ClusterLimits.MaxSumOfUniqueVertexIndexCounts = triangles * 3;
            desc.Flags = StandardClusterFlags();
            desc.Mode = mode;
            desc.VertexFormat = D3D12_VERTEX_FORMAT_FLOAT32_3;
            desc.IndexFormat = D3D12_INDEX_FORMAT_UINT16;
            desc.GeometryIndexAndFlagsIndexFormat = D3D12_INDEX_FORMAT_NONE;
            desc.OpacityMicromapIndexFormat = D3D12_INDEX_FORMAT_NONE;
            D3D12_RTAS_OPERATION_INPUTS inputs{};
            inputs.Type = D3D12_RTAS_OPERATION_TYPE_BUILD_CLAS_FROM_TRIANGLES;
            inputs.pClusterTrianglesDesc = &desc;
            return inputs;
        };
        if (g_ClasCache.SlotSize == 0)
        {
            // 1 クラスター（最大 64 三角形 / 192 頂点）の CLAS の最大サイズをスロットの大きさにする。
            D3D12_RTAS_CLUSTER_TRIANGLES_INPUTS_DESC single{};
            const auto inputs = trianglesInputsFor(single, 1, trianglesPerCluster, D3D12_RTAS_OPERATION_MODE_IMPLICIT_DESTINATIONS);
            D3D12_RTAS_OPERATION_PREBUILD_INFO info{};
            device->GetRTASOperationPrebuildInfo(&inputs, &info);
            if (info.ResultDataMaxSizeInBytes == 0)
            {
                return false;
            }
            constexpr UINT64 alignment = D3D12_RAYTRACING_CLAS_BYTE_ALIGNMENT;
            g_ClasCache.SlotSize = (info.ResultDataMaxSizeInBytes + alignment - 1) & ~(alignment - 1);
        }
        g_ClasCache.Collect();

        // 使うクラスターを列挙し、キャッシュにないものはスロットを確保して構築待ちに積む。
        struct Pending
        {
            ClasCache::Key Key;
            UINT64 Address = 0;
            UINT TriangleStart = 0;
            UINT Triangles = 0;
            UINT GeometryIndex = 0;
        };
        vector<ClasCache::Key> used;
        vector<UINT64> clasAddresses;
        vector<Pending> pending;
        const auto rollback = [&] {
            for (const auto& item : pending)
            {
                const auto it = g_ClasCache.Entries.find(item.Key);
                if (it != g_ClasCache.Entries.end())
                {
                    g_ClasCache.FreeSlots.push_back(it->second.Slot);
                    g_ClasCache.Entries.erase(it);
                }
            }
        };
        const auto& triangleStarts = mesh.VirtualGeometryRayTriangleStarts;
        if (!triangleStarts.empty() && triangleStarts.size() != triangleCounts.size())
        {
            return false;
        }
        UINT running = 0;
        for (size_t i = 0; i < clusterKeys.size(); ++i)
        {
            UINT triangleStart = triangleStarts.empty() ? running : triangleStarts[i];
            if (UINT64(triangleStart) + triangleCounts[i] > indexCount / 3)
            {
                rollback();
                return false;
            }
            running += triangleCounts[i];
            UINT remaining = triangleCounts[i];
            for (uint32_t part = 0; remaining > 0; ++part)
            {
                const UINT triangles = (min)(remaining, trianglesPerCluster);
                const ClasCache::Key key{clusterKeys[i].first, clusterKeys[i].second, part};
                auto [it, inserted] = g_ClasCache.Entries.try_emplace(key);
                if (inserted)
                {
                    UINT slot = 0;
                    if (!g_ClasCache.Allocate(slot))
                    {
                        g_ClasCache.Entries.erase(it);
                        rollback();
                        return false;
                    }
                    it->second.Slot = slot;
                    it->second.Address = g_ClasCache.SlotAddress(slot);
                    pending.push_back({key, it->second.Address, triangleStart, triangles,
                                       kClusterGeometryTableBit | CachedClusterSlot(clusterKeys[i].second, part)});
                }
                it->second.LastUsed = g_Serial;
                used.push_back(key);
                clasAddresses.push_back(it->second.Address);
                triangleStart += triangles;
                remaining -= triangles;
            }
        }
        if (triangleStarts.empty() && UINT64(running) * 3 != indexCount)
        {
            rollback();
            return false;
        }
        const UINT newCount = static_cast<UINT>(pending.size());
        const UINT totalCount = static_cast<UINT>(clasAddresses.size());
        UINT newTriangles = 0;
        for (const auto& item : pending)
        {
            newTriangles += item.Triangles;
        }

        D3D12_RTAS_CLUSTER_TRIANGLES_INPUTS_DESC trianglesDesc{};
        const auto trianglesInputs = trianglesInputsFor(trianglesDesc, (max)(newCount, 1u), (max)(newTriangles, 1u),
                                                        D3D12_RTAS_OPERATION_MODE_EXPLICIT_DESTINATIONS);
        D3D12_RTAS_CLAS_INPUTS_DESC blasDesc{};
        blasDesc.Flags = StandardClusterFlags();
        blasDesc.MaxArgCount = 1;
        blasDesc.Mode = D3D12_RTAS_OPERATION_MODE_EXPLICIT_DESTINATIONS;
        blasDesc.MaxTotalClasCount = totalCount;
        blasDesc.MaxClasCountPerArg = totalCount;
        D3D12_RTAS_OPERATION_INPUTS blasInputs{};
        blasInputs.Type = D3D12_RTAS_OPERATION_TYPE_BUILD_BLAS_FROM_CLAS;
        blasInputs.pClasDesc = &blasDesc;
        D3D12_RTAS_OPERATION_PREBUILD_INFO clusterSizes{}, blasSizes{};
        if (newCount)
        {
            device->GetRTASOperationPrebuildInfo(&trianglesInputs, &clusterSizes);
        }
        device->GetRTASOperationPrebuildInfo(&blasInputs, &blasSizes);
        if (blasSizes.ResultDataMaxSizeInBytes == 0)
        {
            rollback();
            return false;
        }

        // アップロード領域：[CLAS 引数 × new][BLAS 引数][引数の個数 ×2][CLAS 書き込み先 × new]
        //                   [BLAS が読む CLAS アドレス × total][位置][ローカル索引][BLAS の書き込み先]
        const UINT64 blasArgsOffset = sizeof(TriangleArgs) * newCount;
        const UINT64 argCountOffset = (blasArgsOffset + sizeof(BlasArgs) + 7) & ~UINT64{7};
        const UINT64 destinationOffset = argCountOffset + 2 * sizeof(UINT);
        const UINT64 clasAddressOffset = destinationOffset + sizeof(UINT64) * newCount;
        const UINT64 positionOffset = clasAddressOffset + sizeof(UINT64) * totalCount;
        const UINT64 indexOffset = positionOffset + (gpuPositions ? 0 : sizeof(XMFLOAT3) * newTriangles * 3);
        const UINT64 blasAddressOffset = (indexOffset + verticesPerCluster * sizeof(uint16_t) + 7) & ~UINT64{7};
        ComPtr<ID3D12Resource> upload, blasAddress, sizes, result, scratch;
        const auto allocate = [](auto& buffer, UINT64 bytes, D3D12_RESOURCE_STATES state, const wchar_t* name) {
            return EnsureBuffer(buffer, bytes, D3D12_HEAP_TYPE_DEFAULT, state, name);
        };
        if (!EnsureBuffer(upload, blasAddressOffset + sizeof(UINT64), D3D12_HEAP_TYPE_UPLOAD,
                          D3D12_RESOURCE_STATE_GENERIC_READ, L"RT Clusters Cached Build Inputs") ||
            !allocate(blasAddress, sizeof(UINT64), D3D12_RESOURCE_STATE_COPY_DEST, L"Cluster BLAS Address") ||
            !allocate(sizes, sizeof(UINT) * (max)(newCount, 1u), D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                      L"RT Clusters Result Sizes") ||
            !allocate(result, blasSizes.ResultDataMaxSizeInBytes,
                      D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE, L"RT Clusters BLAS") ||
            !allocate(scratch, (max)({clusterSizes.ScratchDataSizeInBytes, blasSizes.ScratchDataSizeInBytes, UINT64{256}}),
                      D3D12_RESOURCE_STATE_UNORDERED_ACCESS, L"RT Clusters Scratch"))
        {
            rollback();
            return false;
        }
        void* mapped = nullptr;
        const CD3DX12_RANGE noRead(0, 0);
        if (FAILED(upload->Map(0, &noRead, &mapped)))
        {
            rollback();
            return false;
        }
        auto* bytes = static_cast<BYTE*>(mapped);
        const auto inputAddress = upload->GetGPUVirtualAddress();
        auto* positions = reinterpret_cast<XMFLOAT3*>(bytes + positionOffset);
        UINT written = 0;
        for (UINT i = 0; i < newCount; ++i)
        {
            const auto& item = pending[i];
            for (UINT v = 0; !gpuPositions && v < item.Triangles * 3; ++v)
            {
                const UINT index = indices[size_t(item.TriangleStart) * 3 + v];
                if (index >= mesh.CpuVertices.size())
                {
                    upload->Unmap(0, &noRead);
                    rollback();
                    return false;
                }
                positions[written + v] = mesh.CpuVertices[index].Position;
            }
            TriangleArgs args{};
            args.ClusterID = i;
            args.TriangleCount = static_cast<UINT16>(item.Triangles);
            args.UniqueVertexIndexCount = static_cast<UINT16>(item.Triangles * 3);
            args.BaseGeometryIndexAndFlags = kClusterGeometryFlags | item.GeometryIndex;
            args.VertexBufferStride = sizeof(XMFLOAT3);
            args.IndexBufferStride = sizeof(uint16_t);
            // GPU で組み立て済みなら、展開済み位置のこのクラスター部分を直接読む
            args.VertexBuffer = gpuPositions ? gpuPositions + UINT64(item.TriangleStart) * 3 * sizeof(XMFLOAT3)
                                             : inputAddress + positionOffset + UINT64(written) * sizeof(XMFLOAT3);
            args.IndexBuffer = inputAddress + indexOffset;
            memcpy(bytes + sizeof(TriangleArgs) * i, &args, sizeof(args));
            memcpy(bytes + destinationOffset + sizeof(UINT64) * i, &item.Address, sizeof(UINT64));
            written += item.Triangles * 3;
        }
        auto* localIndices = reinterpret_cast<uint16_t*>(bytes + indexOffset);
        for (UINT i = 0; i < verticesPerCluster; ++i)
        {
            localIndices[i] = static_cast<uint16_t>(i);
        }
        memcpy(bytes + clasAddressOffset, clasAddresses.data(), sizeof(UINT64) * totalCount);
        BlasArgs blasArgs{};
        blasArgs.ClasAddressCount = totalCount;
        blasArgs.ClasAddressStride = sizeof(UINT64);
        blasArgs.ClasAddressArray = inputAddress + clasAddressOffset;
        memcpy(bytes + blasArgsOffset, &blasArgs, sizeof(blasArgs));
        const UINT argCounts[2] = {newCount, 1u};
        memcpy(bytes + argCountOffset, argCounts, sizeof(argCounts));
        const UINT64 resultAddress = result->GetGPUVirtualAddress();
        memcpy(bytes + blasAddressOffset, &resultAddress, sizeof(resultAddress));
        upload->Unmap(0, nullptr);

        const auto execute = [&](const D3D12_RTAS_OPERATION_INPUTS& inputs, UINT64 arguments, UINT64 stride,
                                 UINT64 argCount, UINT64 destinations, UINT64 resultSizes) {
            D3D12_RTAS_BATCHED_OPERATION_DATA data{};
            data.AddressResolutionFlags = D3D12_RTAS_OPERATION_ADDRESS_RESOLUTION_FLAG_NONE;
            data.BatchScratchData = scratch->GetGPUVirtualAddress();
            data.ResultAddressArray = {destinations, sizeof(UINT64)};
            data.ResultSizeArray = {resultSizes, sizeof(UINT)};
            data.IndirectArgumentArray = {arguments, stride};
            data.IndirectArgumentArraySize = argCount;
            D3D12_RTAS_OPERATION_DESC desc{};
            desc.Inputs = inputs;
            desc.pBatchedOperationData = &data;
            clusterCommands->ExecuteIndirectRTASOperations(1, &desc, D3D12_EXECUTE_INDIRECT_RTAS_OPERATIONS_FLAG_NONE);
        };
        frame.Retired.insert(frame.Retired.end(), {upload, blasAddress, sizes, scratch, result});
        RenderProfiler::ScopedEvent profile("RT Clusters CLAS (cached) / BLAS", commands);
        commands->CopyBufferRegion(blasAddress.Get(), 0, upload.Get(), blasAddressOffset, sizeof(UINT64));
        if (newCount)
        {
            execute(trianglesInputs, inputAddress, sizeof(TriangleArgs), inputAddress + argCountOffset,
                    inputAddress + destinationOffset, sizes->GetGPUVirtualAddress());
        }
        // CLAS プールは複数のバッファにまたがるので、全体の UAV バリアで書き込み完了を待つ。
        const D3D12_RESOURCE_BARRIER barriers[] = {
            CD3DX12_RESOURCE_BARRIER::UAV(nullptr),
            CD3DX12_RESOURCE_BARRIER::Transition(blasAddress.Get(), D3D12_RESOURCE_STATE_COPY_DEST,
                                                 D3D12_RESOURCE_STATE_UNORDERED_ACCESS)};
        commands->ResourceBarrier(_countof(barriers), barriers);
        execute(blasInputs, inputAddress + blasArgsOffset, sizeof(BlasArgs), inputAddress + argCountOffset + sizeof(UINT),
                blasAddress->GetGPUVirtualAddress(), sizes->GetGPUVirtualAddress());

        // 新しい参照を先に数え、古い BLAS の参照はこの後の代入で戻す。
        for (const auto& key : used)
        {
            ++g_ClasCache.Entries[key].References;
        }
        g_ClasCache.Builds += newCount;
        g_ClasCache.Hits += totalCount - newCount;
        auto references = make_shared<vector<ClasCache::Key>>(move(used));
        level.ClasReferences = std::shared_ptr<void>(
            nullptr, [references, cache = std::weak_ptr<ClasCache>(g_ClasCacheOwner)](void*) {
                if (const auto alive = cache.lock())
                {
                    alive->Release(*references);
                }
            });
        level.Clusters.Reset();
        level.Result = result;
        level.LastBuilt = g_Serial;
        return true;
    }

    bool HasUnchangedSkinnedBlas(const RaytracingGeometry& entry, const BottomLevel& level)
    {
        // The write token is set by the base mesh dispatch, never by a pose, transform,
        // outline-only dispatch or history copy. Unversioned/procedural writers use the old path.
        if (!entry.Deforming || !entry.Skinned || entry.ClusterSource || entry.SharedGeometryGeneration != 0 ||
            entry.SkinVertexWriteVersion == 0 || entry.SkinVertexWriteVersion == UINT64_MAX || !level.Result ||
            entry.SkinVertexWriteVersion != level.SkinVertexWriteVersion ||
            entry.Vertices.Get() != level.Vertices.Get() || entry.Indices.Get() != level.Indices.Get() ||
            level.Quantized != g_Settings.QuantizeBlasVertices)
        {
            return false;
        }
        // Preserve pending periodic BVH quality rebuilds and their established budget.
        const auto interval = g_Settings.DeformingBlasRebuildInterval;
        return interval <= 0 || level.UpdatesSinceBuild < static_cast<UINT>(interval);
    }

    void KeepPackedSkinInput(FrameResources& frame, const RaytracingGeometry& entry, const BottomLevel& level)
    {
        if (level.Quantized)
        {
            const auto packed = frame.PackedSources.find(MakeVertexSourceKey(entry));
            if (packed != frame.PackedSources.end())
            {
                // The next changed pose can reuse the same allocation; do not dispatch its quantizer now.
                packed->second.LastUsed = g_Serial;
            }
        }
    }

    bool BuildBottomLevel(ID3D12GraphicsCommandList4* commandList, const RaytracingGeometry& geometry,
                          BottomLevel& level, GeometryReadBatch& geometryReads, FrameResources& frame,
                          const GeometryKey& key, ID3D12Resource* packed, UINT& rebuildBudget)
    {
        if (geometry.SharedGeometryGeneration && level.LastSeen != g_Serial && level.Result)
        {
            ++g_SharedBlasReuses;
        }
        level.LastSeen = g_Serial;
        if ((level.Result && (!geometry.Deforming || level.LastBuilt == g_Serial)) ||
            HasUnchangedSkinnedBlas(geometry, level))
        {
            return true;
        }
        // A failed allocation can already have replaced the result resource. Never reuse
        // an older write token for a partially prepared or failed submission.
        level.SkinVertexWriteVersion = 0;
        if (UsesClusteredGeometry(key) &&
            (UseStandardClusters()
                 ? (BuildCachedClusteredBottomLevel(commandList, *geometry.ClusterSource, level, frame) ||
                    BuildStandardClusteredBottomLevel(commandList, *geometry.ClusterSource, level, frame))
                 : BuildClusteredBottomLevel(commandList, *geometry.ClusterSource, level, frame)))
        {
            geometryReads.CompleteBuild(level);
            level.SkinVertexWriteVersion = geometry.SkinVertexWriteVersion;
            level.Vertices = geometry.Vertices;
            level.Indices = geometry.Indices;
            ++g_BlasStats.RebuildsThisFrame;
            return true;
        }
        const bool firstBuild = !level.Result;
        const bool quantized = packed != nullptr;
        const UINT vertexCount = geometry.VertexView.SizeInBytes / geometry.VertexView.StrideInBytes;
        D3D12_RAYTRACING_GEOMETRY_DESC description{};
        description.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
        // OPAQUE のまま（通常のレイは不透明として高速に走査）。アルファテスト / 透過率の影キャスターは
        // インスタンス側で FORCE_NON_OPAQUE にし、影レイの候補として評価する。同じ三角形の候補が
        // 2 回報告されると透過率が二重に掛かるので、重複呼び出しを禁止する。
        description.Flags = D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE |
                            D3D12_RAYTRACING_GEOMETRY_FLAG_NO_DUPLICATE_ANYHIT_INVOCATION;
        description.Triangles.VertexBuffer.StartAddress = geometry.VertexView.BufferLocation;
        description.Triangles.VertexBuffer.StrideInBytes = geometry.VertexView.StrideInBytes;
        description.Triangles.VertexCount = vertexCount;
        description.Triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT;
        if (quantized)
        {
            // 16bit SNORM 頂点 + 復元行列。BLAS 空間は元のオブジェクト空間のまま。
            description.Triangles.Transform3x4 = packed->GetGPUVirtualAddress();
            description.Triangles.VertexBuffer.StartAddress = packed->GetGPUVirtualAddress() + kPackedPositionOffset;
            description.Triangles.VertexBuffer.StrideInBytes = kPackedStride;
            description.Triangles.VertexFormat = DXGI_FORMAT_R16G16B16A16_SNORM;
        }
        description.Triangles.IndexBuffer = geometry.IndexView.BufferLocation;
        description.Triangles.IndexCount = geometry.IndexCount;
        description.Triangles.IndexFormat = geometry.IndexView.Format;
        if (!geometry.Indices)
        {
            description.Triangles.IndexFormat = DXGI_FORMAT_UNKNOWN;
        }
        const bool compact = !geometry.Deforming && g_Settings.CompactStaticBlas && EnsureCompactionBuffers(frame) &&
                             frame.CompactionPending.size() < kMaximumInstances;
        D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS inputs{};
        inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
        inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
        inputs.NumDescs = 1;
        inputs.pGeometryDescs = &description;
        inputs.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
        if (compact)
        {
            inputs.Flags |= D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_COMPACTION;
        }
        if (geometry.Deforming)
        {
            inputs.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_UPDATE |
                           D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_BUILD;
        }
        // SM 6.10: シェーダーから CommittedTriangleObjectPositions() で直接頂点座標を取得できるよう許可する。
        if (GraphicsDevice::GetFeatureCapabilities().ShaderModel610)
        {
            inputs.Flags |= D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_DATA_ACCESS;
        }
        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO sizes{};
        g_Device->GetRaytracingAccelerationStructurePrebuildInfo(&inputs, &sizes);
        // リフィットは同じ頂点形式でのみ可能。リフィットを重ねると BVH が劣化するため、
        // 一定回数ごとにフルビルドへ切り替える（1 フレームの再構築数は予算で分散）。
        bool update = geometry.Deforming && level.Result && level.Quantized == quantized;
        const UINT interval = static_cast<UINT>((std::max)(g_Settings.DeformingBlasRebuildInterval, 0));
        if (update && interval > 0 && level.UpdatesSinceBuild >= interval && rebuildBudget > 0)
        {
            update = false;
            --rebuildBudget;
        }
        if (sizes.ResultDataMaxSizeInBytes == 0 ||
            !EnsureBuffer(level.Result, sizes.ResultDataMaxSizeInBytes, D3D12_HEAP_TYPE_DEFAULT,
                          D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE, L"Scene BLAS") ||
            !EnsureBuffer(level.Scratch, (max)(sizes.ScratchDataSizeInBytes, sizes.UpdateScratchDataSizeInBytes),
                          D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, L"BLAS Scratch"))
        {
            return false;
        }
        D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC build{};
        build.Inputs = inputs;
        build.DestAccelerationStructureData = level.Result->GetGPUVirtualAddress();
        build.ScratchAccelerationStructureData = level.Scratch->GetGPUVirtualAddress();
        if (update)
        {
            build.Inputs.Flags |= D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PERFORM_UPDATE;
            build.SourceAccelerationStructureData = build.DestAccelerationStructureData;
        }
        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_DESC query{};
        UINT queryCount = 0;
        if (compact)
        {
            query.InfoType = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_COMPACTED_SIZE;
            query.DestBuffer = frame.CompactionSizes->GetGPUVirtualAddress() +
                               static_cast<UINT64>(frame.CompactionPending.size()) * sizeof(UINT64);
            queryCount = 1;
            level.CompactionQuery = static_cast<UINT>(frame.CompactionPending.size());
            frame.CompactionPending.push_back(key);
        }
        // アップロードヒープは GENERIC_READ のままにする。NON_PIXEL_SHADER_RESOURCE も含まれている。
        commandList->BuildRaytracingAccelerationStructure(&build, queryCount, queryCount ? &query : nullptr);
        geometryReads.CompleteBuild(level);
        level.SkinVertexWriteVersion = geometry.SkinVertexWriteVersion;
        level.Vertices = geometry.Vertices;
        level.Indices = geometry.Indices;
        level.LastBuilt = g_Serial;
        level.Quantized = quantized;
        level.AllowsCompaction = compact;
        level.Compacted = false;
        level.UncompactedBytes = level.Result->GetDesc().Width;
        if (update)
        {
            ++level.UpdatesSinceBuild;
            ++g_BlasStats.RefitsThisFrame;
        }
        else
        {
            // 初回ビルドは開始位置をずらし、多数のキャラクターの再構築が同じフレームに集中しないようにする。
            level.UpdatesSinceBuild = 0;
            if (geometry.Deforming && firstBuild && interval > 0)
            {
                level.UpdatesSinceBuild = (g_RebuildStagger++) % interval;
            }
            ++g_BlasStats.RebuildsThisFrame;
            if (geometry.SharedGeometryGeneration)
            {
                ++g_SharedBlasBuilds;
            }
        }
        return true;
    }

    bool EnsureTelemetryPipeline()
    {
        if (!g_TelemetryPipelineTried)
        {
            g_TelemetryPipelineTried = true;
            const D3D_SHADER_MACRO defines[] = {
                {"USE_NRD", NrdDenoiser::IsCompiled() ? "1" : "0"}, {"ENABLE_RAY_TELEMETRY", "1"}, {}};
            ComPtr<ID3DBlob> shader, errors;
            const HRESULT result =
                D3DCompileFromFile(L"shader/hlsl/RaytracingCS.hlsl", defines, D3D_COMPILE_STANDARD_FILE_INCLUDE, "main",
                                   "cs_6_5", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &shader, &errors);
            if (SUCCEEDED(result))
            {
                D3D12_COMPUTE_PIPELINE_STATE_DESC desc{};
                desc.pRootSignature = g_RootSignature.Get();
                desc.CS = CD3DX12_SHADER_BYTECODE(shader.Get());
                PersistentPsoCache::Compute(g_Device.Get(), desc, g_TelemetryPipeline);
            }
            if (!g_TelemetryPipeline)
            {
                WriteGraphicsLog("Ray telemetry: shadow/AO counter variant unavailable: %s\n",
                                 errors ? static_cast<const char*>(errors->GetBufferPointer())
                                        : "pipeline creation failed");
            }
        }
        return g_TelemetryPipeline != nullptr;
    }

    UINT GlassTableIndex(UINT slot)
    {
        return RendererState::g_kGLASS_DESCRIPTOR_START + slot * RendererState::g_kGLASS_FRAME_DESCRIPTORS;
    }

    bool BuildGlassMetadata(FrameResources& frame)
    {
        frame.GlassReady = false;
        const UINT count = static_cast<UINT>(frame.SceneGeometry.size());
        if (!count || !EnsureBuffer(frame.GlassMetadata, count * sizeof(GlassMesh), D3D12_HEAP_TYPE_UPLOAD,
                                    D3D12_RESOURCE_STATE_GENERIC_READ, L"Glass mesh metadata"))
        {
            return false;
        }
        const UINT start = GlassTableIndex(g_FrameIndex);
        void* data = nullptr;
        D3D12_RANGE noRead{0, 0};
        if (FAILED(frame.GlassMetadata->Map(0, &noRead, &data)))
        {
            return false;
        }
        auto* meshes = static_cast<GlassMesh*>(data);
        frame.GlassDescriptors.resize(count);
        GlassMesh m{};
        const RaytracingGeometry* previous = nullptr;
        for (UINT i = 0; i < count; ++i)
        {
            const auto& g = frame.SceneGeometry[i];
            // 同じエンティティのサブメッシュだけ行列を比較。材質・影情報は毎回書き直す。
            if (!previous || (previous->SurfaceOwner >> 32) != (g.SurfaceOwner >> 32) ||
                std::memcmp(&previous->World, &g.World, sizeof(g.World)) != 0)
            {
                const XMMATRIX world = XMLoadFloat4x4(&g.World);
                XMStoreFloat4x4(&m.World, XMMatrixTranspose(world));
                XMStoreFloat4x4(&m.NormalToWorld, XMMatrixInverse(nullptr, world));
            }
            previous = &g;
            UINT indexBitWidth = 0;
            if (g.Indices)
            {
                indexBitWidth = 32;
                if (g.IndexView.Format == DXGI_FORMAT_R16_UINT)
                {
                    indexBitWidth = 16;
                }
            }
            m.Layout = {g.VertexView.StrideInBytes, indexBitWidth,
                        static_cast<UINT>(g.VertexView.BufferLocation - g.Vertices->GetGPUVirtualAddress()),
                        g.Indices ? static_cast<UINT>(g.IndexView.BufferLocation - g.Indices->GetGPUVirtualAddress())
                                  : 0u};
            m.NoiseBase = g.Noise[0];
            m.BaseColor = g.BaseColor;
            // ガラス越しの発光はテクスチャを読まないので、動的ベイクのときは差し替え前の値を使う
            m.Emission = g.EmissionRevision != 0 ? g.BakedEmission : g.Emission;
            m.Optical = {g.IOR, g.Transmission, g.Roughness, g.Metallic};
            m.Absorption = {g.Absorption.x, g.Absorption.y, g.Absorption.z, g.Thickness};
            // z = 影のアルファテストのしきい値、w = 影のモード（0〜3）+ 4（両面）。RayShadowMaterial.hlsli が読む
            m.OpticalExtra = {g.TransmissionRoughness, g.Fresnel, g.ShadowCutoff,
                              static_cast<float>((g.ShadowMode & 3u) + (g.TwoSidedShadow ? 4u : 0u))};
            // 影レイ / ガラスが読むベーステクスチャ。グラフの不透明度マスクを動的ベイクしていれば、そちらを読む
            const ComPtr<ID3D12Resource>& surfaceTexture = g.ShadowTexture ? g.ShadowTexture : g.Texture;
            UINT surfaceResidentMip = g.TextureResidentMip;
            if (g.ShadowTexture)
            {
                surfaceResidentMip = 0;
            }
            m.Flags = {g.MediumID, static_cast<UINT>(surfaceTexture != nullptr),
                       g.Indices ? g.IndexCount / 3 : g.VertexView.SizeInBytes / g.VertexView.StrideInBytes / 3,
                       static_cast<UINT>(g.UsesAssetMaterial)};
            meshes[i] = m;
            // Shading data can change independently of the resources. Skip only descriptor work.
            auto& cached = frame.GlassDescriptors[i];
            const bool vertexChanged = !cached.Valid || cached.Vertices.Get() != g.Vertices.Get();
            const bool indexChanged = !cached.Valid || cached.Indices.Get() != g.Indices.Get();
            const bool textureChanged = !cached.Valid || cached.Texture.Get() != surfaceTexture.Get() ||
                                        cached.ResidentMip != surfaceResidentMip;
            if (!vertexChanged && !indexChanged && !textureChanged)
            {
                continue;
            }
            D3D12_SHADER_RESOURCE_VIEW_DESC raw{};
            raw.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
            raw.Format = DXGI_FORMAT_R32_TYPELESS;
            raw.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            raw.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
            if (vertexChanged)
            {
                raw.Buffer.NumElements = static_cast<UINT>(g.Vertices->GetDesc().Width / 4);
                g_Device->CreateShaderResourceView(g.Vertices.Get(), &raw, Cpu(start + 1 + i));
                cached.Vertices = g.Vertices;
            }
            if (indexChanged)
            {
                raw.Buffer.NumElements = g.Indices ? static_cast<UINT>(g.Indices->GetDesc().Width / 4) : 1;
                g_Device->CreateShaderResourceView(g.Indices.Get(), &raw, Cpu(start + 1 + kMaximumInstances + i));
                cached.Indices = g.Indices;
            }
            if (!textureChanged)
            {
                continue;
            }
            const auto textureDesc = surfaceTexture ? surfaceTexture->GetDesc() : D3D12_RESOURCE_DESC{};
            D3D12_SHADER_RESOURCE_VIEW_DESC tex{};
            tex.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
            tex.Format = surfaceTexture ? textureDesc.Format : DXGI_FORMAT_R8G8B8A8_UNORM;
            tex.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            switch (tex.Format)
            {
                case DXGI_FORMAT_R32_TYPELESS:
                    tex.Format = DXGI_FORMAT_R32_FLOAT;
                    break;
                case DXGI_FORMAT_R8G8B8A8_TYPELESS:
                    tex.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
                    break;
                case DXGI_FORMAT_B8G8R8A8_TYPELESS:
                    tex.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
                    break;
                case DXGI_FORMAT_BC1_TYPELESS:
                    tex.Format = DXGI_FORMAT_BC1_UNORM;
                    break;
                case DXGI_FORMAT_BC2_TYPELESS:
                    tex.Format = DXGI_FORMAT_BC2_UNORM;
                    break;
                case DXGI_FORMAT_BC3_TYPELESS:
                    tex.Format = DXGI_FORMAT_BC3_UNORM;
                    break;
                case DXGI_FORMAT_BC7_TYPELESS:
                    tex.Format = DXGI_FORMAT_BC7_UNORM;
                    break;
                default:
                    break;
            }
            tex.Texture2D.MipLevels = surfaceTexture ? textureDesc.MipLevels : 1;
            tex.Texture2D.ResourceMinLODClamp = static_cast<float>(surfaceResidentMip);
            g_Device->CreateShaderResourceView(surfaceTexture.Get(), &tex, Cpu(start + 1 + 2 * kMaximumInstances + i));
            cached.Texture = surfaceTexture;
            cached.ResidentMip = surfaceResidentMip;
            cached.Valid = true;
        }
        frame.GlassMetadata->Unmap(0, nullptr);
        D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
        srv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
        srv.Format = DXGI_FORMAT_UNKNOWN;
        srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srv.Buffer.NumElements = count;
        srv.Buffer.StructureByteStride = sizeof(GlassMesh);
        g_Device->CreateShaderResourceView(frame.GlassMetadata.Get(), &srv, Cpu(start));
        frame.GlassReady = true;
        return true;
    }

    vector<uint32_t> SelectResidentRayClusters(const VirtualGeometryGPU::PackedAsset& geometry, uint32_t pageBase)
    {
        // レイはカメラ外にも届くため、常駐ページからメッシュ全体を覆うカットを選ぶ。
        vector<uint8_t> active(geometry.Clusters.size());
        uint64_t triangles = 0;
        for (uint32_t root : geometry.Roots)
        {
            active[root] = 1;
            triangles += geometry.Clusters[root].TriangleCount;
        }
        constexpr uint64_t maxRayTriangles = 1'000'000;
        array<vector<uint32_t>, 31> groupsByLevel;
        for (uint32_t i = 0; i < geometry.Groups.size(); ++i)
        {
            groupsByLevel[geometry.Groups[i].Level].push_back(i);
        }
        const span<const uint32_t> links(geometry.HierarchyIndices);
        for (auto level = groupsByLevel.rbegin(); level != groupsByLevel.rend(); ++level)
        {
            for (uint32_t i : *level)
            {
                const auto& group = geometry.Groups[i];
                const auto parents = links.subspan(group.FirstParent, group.ParentCount);
                const auto children = links.subspan(group.FirstChild, group.ChildCount);
                if (!all_of(parents.begin(), parents.end(), [&](uint32_t parent) { return active[parent]; }) ||
                    !all_of(children.begin(), children.end(), [&](uint32_t child) {
                        const uint32_t page = pageBase + geometry.Clusters[child].PageIndex;
                        return VirtualGeometryStreaming::ResidentRayPageGeneration(page) != 0;
                    }))
                {
                    continue;
                }
                const auto sumTriangles = [&](uint64_t sum, uint32_t cluster) {
                    return sum + geometry.Clusters[cluster].TriangleCount;
                };
                const uint64_t refined = triangles - accumulate(parents.begin(), parents.end(), uint64_t{}, sumTriangles)
                                         + accumulate(children.begin(), children.end(), uint64_t{}, sumTriangles);
                if (refined > maxRayTriangles && refined > triangles)
                {
                    continue;
                }
                triangles = refined;
                for (uint32_t parent : parents)
                {
                    active[parent] = 0;
                }
                for (uint32_t child : children)
                {
                    active[child] = 1;
                }
            }
        }
        vector<uint32_t> clusters;
        for (uint32_t i = 0; i < active.size(); ++i)
        {
            if (active[i])
            {
                clusters.push_back(i);
            }
        }
        return clusters;
    }

    // VGRayAssembleCS.hlsl の RayAssembleJob と同じ並び。
    struct RayAssembleJob
    {
        UINT Slot = 0;
        UINT VertexOffset = 0;
        UINT TriangleOffset = 0;
        UINT Flags = 0;
        UINT VertexCount = 0;
        UINT TriangleCount = 0;
        UINT OutputVertex = 0;
        UINT OutputTriangle = 0;
    };
    static_assert(sizeof(RayAssembleJob) == 32);

    bool EnsureAssemblePipeline()
    {
        if (g_AssembleTried)
        {
            return g_AssemblePipeline != nullptr;
        }
        g_AssembleTried = true;
        static const bool disabled = ReadEnvironmentFlagOnce("DX12_DISABLE_GPU_RAY_ASSEMBLY");
        if (disabled || !VirtualGeometryStreaming::Supported())
        {
            WriteGraphicsLog("DXR: VG ray mesh assembly on CPU (disabled=%u)\n", static_cast<unsigned>(disabled));
            return false;
        }
        // [0] 定数（ジョブ数, 展開位置を書くか） [1] ジョブ（t0） [2..4] 出力（u0 頂点 / u1 索引 / u2 展開位置） [5] 常駐ページ（t0, space2）
        CD3DX12_DESCRIPTOR_RANGE pages;
        pages.Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, VirtualGeometryStreaming::MaximumSlots, 0, 2);
        CD3DX12_ROOT_PARAMETER parameters[6];
        parameters[0].InitAsConstants(2, 0);
        parameters[1].InitAsShaderResourceView(0);
        parameters[2].InitAsUnorderedAccessView(0);
        parameters[3].InitAsUnorderedAccessView(1);
        parameters[4].InitAsUnorderedAccessView(2);
        parameters[5].InitAsDescriptorTable(1, &pages);
        CD3DX12_ROOT_SIGNATURE_DESC rootDescription(_countof(parameters), parameters, 0, nullptr,
                                                    D3D12_ROOT_SIGNATURE_FLAG_NONE);
        ComPtr<ID3DBlob> serialized, errors, shader;
        if (FAILED(D3D12SerializeRootSignature(&rootDescription, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, &errors)) ||
            FAILED(PersistentPsoCache::CreateRootSignature(g_Device, 0, serialized->GetBufferPointer(),
                                                           serialized->GetBufferSize(), IID_PPV_ARGS(&g_AssembleRoot))))
        {
            WriteGraphicsLog("DXR: VG ray assembly root signature failed\n");
            return false;
        }
        if (FAILED(D3DCompileFromFile(L"shader/hlsl/VGRayAssembleCS.hlsl", nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
                                      "main", "cs_6_5", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &shader, &errors)) ||
            !shader)
        {
            WriteGraphicsLog("DXR: VGRayAssembleCS compile failed: %s\n",
                             errors ? static_cast<const char*>(errors->GetBufferPointer()) : "");
            g_AssembleRoot.Reset();
            return false;
        }
        D3D12_COMPUTE_PIPELINE_STATE_DESC description{};
        description.pRootSignature = g_AssembleRoot.Get();
        description.CS = CD3DX12_SHADER_BYTECODE(shader.Get());
        if (FAILED(PersistentPsoCache::Compute(g_Device.Get(), description, g_AssemblePipeline)))
        {
            WriteGraphicsLog("DXR: VGRayAssembleCS pipeline creation failed\n");
            g_AssemblePipeline.Reset();
            g_AssembleRoot.Reset();
            return false;
        }
        WriteGraphicsLog("DXR: VG ray mesh assembly on GPU\n");
        return true;
    }

    // クラスター BLAS（RT Clusters / Mega Geometry）を使う設定か。VG のレイ用メッシュはルートフォールバック扱いなので、
    // 使うなら必ずクラスター BLAS になる（BuildScene の geometryKey）。そのときだけ展開位置を作る。
    bool StreamedClusterInputsWanted()
    {
        return g_Settings.MegaGeometry && (g_ClusterApi.Execute || UseStandardClusters());
    }

    void RetireArena(FrameResources& frame, StreamedRayArena& arena)
    {
        frame.Retired.insert(frame.Retired.end(), {arena.Vertices, arena.Indices, arena.Positions});
        const uint64_t version = arena.Version;
        arena = {};
        arena.Version = version + 1;
    }

    // アリーナを新しいカットに合わせ、変わったクラスターだけを GPU で組み立てる。mesh には現在の内容を書く。
    bool UpdateStreamedRayArena(ID3D12GraphicsCommandList* commands, FrameResources& frame,
                                const VirtualGeometryGPU::PackedAsset& geometry, uint32_t pageBase,
                                span<const uint32_t> clusters, StreamedRayArena& arena, bool clusterInputs,
                                StaticMeshData& mesh)
    {
        if (!commands || !EnsureAssemblePipeline() || clusters.empty())
        {
            return false;
        }
        // 新しいカットの各クラスターのページを確認する（常駐しているスロットから読む）。
        UINT64 totalVertices = 0, totalTriangles = 0;
        for (uint32_t id : clusters)
        {
            const auto& cluster = geometry.Clusters[id];
            if (cluster.TriangleCount == 0 || cluster.VertexCount == 0)
            {
                return false;
            }
            totalVertices += cluster.VertexCount;
            totalTriangles += cluster.TriangleCount;
        }
        constexpr UINT64 kMaxTriangles = 1'000'000; // PartitionClusterTriangles の上限（索引 3,000,000）
        if (totalTriangles > kMaxTriangles || totalVertices * 2 * sizeof(StaticModelVertex) > UINT_MAX)
        {
            return false;
        }
        const auto pageSlot = [&](const VirtualGeometryGPUCluster& cluster, UINT& slot) {
            VirtualGeometryStreaming::PageInfo info{};
            if (!VirtualGeometryStreaming::InspectPage(pageBase + cluster.PageIndex, info) ||
                info.State != static_cast<uint32_t>(VirtualGeometryStreaming::PageState::Resident) ||
                info.Slot >= VirtualGeometryStreaming::MaximumSlots)
            {
                return false;
            }
            slot = info.Slot;
            return true;
        };

        vector<RayAssembleJob> jobs;
        const auto addCluster = [&](uint32_t id, auto hint) {
            const auto& cluster = geometry.Clusters[id];
            StreamedRayArena::Placement placement;
            placement.VertexCount = cluster.VertexCount;
            placement.TriangleCount = cluster.TriangleCount;
            RayAssembleJob job;
            if (!pageSlot(cluster, job.Slot) ||
                !arena.VertexRanges.Allocate(placement.VertexCount, placement.VertexStart))
            {
                return false;
            }
            if (!arena.TriangleRanges.Allocate(placement.TriangleCount, placement.TriangleStart))
            {
                arena.VertexRanges.Release(placement.VertexStart, placement.VertexCount);
                return false;
            }
            job.VertexOffset = cluster.VertexOffset;
            job.TriangleOffset = cluster.TriangleOffset;
            job.Flags = (cluster.Flags & VirtualGeometryCompression::ClusterFlag) ? 0x10000u : 0u;
            job.VertexCount = cluster.VertexCount;
            job.TriangleCount = cluster.TriangleCount;
            job.OutputVertex = placement.VertexStart;
            job.OutputTriangle = placement.TriangleStart;
            jobs.push_back(job);
            arena.Clusters.emplace_hint(hint, id, placement);
            return true;
        };

        // 差分：外れたクラスターは範囲を解放して三角形を縮退させ、新しいクラスターだけを組み立てる。
        bool full = !arena.Vertices || !arena.Indices || arena.ClusterInputs != clusterInputs;
        if (!full)
        {
            // SelectResidentRayClusters emits unique IDs in ascending order. Walk both ordered
            // ranges without allocating a bitmap sized for the largest (possibly sparse) ID.
            auto wanted = clusters.begin();
            for (auto it = arena.Clusters.begin(); it != arena.Clusters.end();)
            {
                while (wanted != clusters.end() && *wanted < it->first)
                {
                    ++wanted;
                }
                if (wanted != clusters.end() && *wanted == it->first)
                {
                    ++wanted;
                    ++it;
                    continue;
                }
                const auto& placement = it->second;
                RayAssembleJob clear;
                clear.Flags = 0x2u;
                clear.TriangleCount = placement.TriangleCount;
                clear.OutputTriangle = placement.TriangleStart;
                jobs.push_back(clear);
                arena.VertexRanges.Release(placement.VertexStart, placement.VertexCount);
                arena.TriangleRanges.Release(placement.TriangleStart, placement.TriangleCount);
                it = arena.Clusters.erase(it);
            }
            // Free all removed ranges before first-fit additions. Inserting just before the
            // next retained node leaves its iterator valid.
            auto retained = arena.Clusters.cbegin();
            for (uint32_t id : clusters)
            {
                if (retained != arena.Clusters.cend() && retained->first == id)
                {
                    ++retained;
                    continue;
                }
                if (!addCluster(id, retained))
                {
                    full = true; // 入りきらない（または断片化）：全体を作り直して詰める
                    break;
                }
            }
        }
        if (full)
        {
            // 少し余裕を持たせて確保し、以後の差分を同じバッファに入れる。
            const UINT vertexCapacity = static_cast<UINT>(totalVertices + totalVertices / 2 + 1024);
            const UINT triangleCapacity =
                static_cast<UINT>((min)(totalTriangles + totalTriangles / 2 + 1024, kMaxTriangles));
            RetireArena(frame, arena);
            arena.ClusterInputs = clusterInputs;
            arena.VertexRanges.Reset(vertexCapacity);
            arena.TriangleRanges.Reset(triangleCapacity);
            // CLAS キャッシュの表：VG クラスター番号 × 2 + 分割番号（CachedClusterSlot）
            const UINT64 entries = UINT64(geometry.Clusters.size()) * 2;
            arena.TableEntries = entries <= kClusterGeometryValueMask ? static_cast<UINT>(entries) : 0u;
            arena.TableBytes = static_cast<UINT>((UINT64(arena.TableEntries) * sizeof(uint32_t) + 255) & ~UINT64{255});
            jobs.clear();
            for (uint32_t id : clusters)
            {
                if (!addCluster(id, arena.Clusters.end()))
                {
                    RetireArena(frame, arena);
                    return false;
                }
            }
            if (!EnsureBuffer(arena.Vertices, UINT64(vertexCapacity) * sizeof(StaticModelVertex),
                              D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, L"VG ray vertices") ||
                !EnsureBuffer(arena.Indices, arena.TableBytes + UINT64(triangleCapacity) * 3 * sizeof(uint32_t),
                              D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, L"VG ray indices") ||
                (clusterInputs &&
                 !EnsureBuffer(arena.Positions, UINT64(triangleCapacity) * 3 * sizeof(XMFLOAT3),
                               D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                               L"VG ray cluster positions")))
            {
                RetireArena(frame, arena);
                return false;
            }
        }

        // 現在の配置を三角形の順に並べ、メッシュの記述（BLAS / CLAS の入力）と CLAS キャッシュの表を作る。
        vector<pair<uint32_t, StreamedRayArena::Placement>> placed(arena.Clusters.begin(), arena.Clusters.end());
        sort(placed.begin(), placed.end(),
             [](const auto& a, const auto& b) { return a.second.TriangleStart < b.second.TriangleStart; });
        mesh = {};
        mesh.VirtualGeometryRootFallback = true;
        bool cacheable = arena.TableEntries != 0;
        vector<uint32_t> table(arena.TableEntries, 0u);
        for (const auto& [id, placement] : placed)
        {
            const uint64_t generation =
                VirtualGeometryStreaming::ResidentRayPageGeneration(pageBase + geometry.Clusters[id].PageIndex);
            mesh.VirtualGeometryRootTriangleCounts.push_back(placement.TriangleCount);
            mesh.VirtualGeometryRayTriangleStarts.push_back(placement.TriangleStart);
            mesh.VirtualGeometryRayClusterKeys.emplace_back(generation, id);
            // 世代の分からないページ / 128 三角形を超えるクラスターがあれば CLAS キャッシュを使わない
            cacheable = cacheable && generation != 0 && placement.TriangleCount <= 128;
            for (uint32_t part = 0; cacheable && part * 64 < placement.TriangleCount; ++part)
            {
                table[CachedClusterSlot(id, part)] = placement.TriangleStart + part * 64;
            }
        }
        if (!cacheable)
        {
            mesh.VirtualGeometryRayClusterKeys.clear();
        }
        const UINT tableBytes = cacheable ? static_cast<UINT>(table.size() * sizeof(uint32_t)) : 0u;

        const UINT64 jobBytes = jobs.size() * sizeof(RayAssembleJob);
        ComPtr<ID3D12Resource> upload;
        if ((jobBytes || tableBytes) &&
            !EnsureBuffer(upload, (max)(jobBytes + tableBytes, UINT64{256}), D3D12_HEAP_TYPE_UPLOAD,
                          D3D12_RESOURCE_STATE_GENERIC_READ, L"VG ray assembly jobs"))
        {
            RetireArena(frame, arena);
            return false;
        }
        if (upload)
        {
            void* mapped = nullptr;
            const D3D12_RANGE noRead{0, 0};
            if (FAILED(upload->Map(0, &noRead, &mapped)))
            {
                RetireArena(frame, arena);
                return false;
            }
            memcpy(mapped, jobs.data(), jobBytes);
            memcpy(static_cast<BYTE*>(mapped) + jobBytes, table.data(), tableBytes);
            upload->Unmap(0, nullptr);
            frame.Retired.push_back(upload);
        }

        // ここからコマンドを記録する（以降は失敗しない）。
        RenderProfiler::ScopedEvent profile("DXR VG Ray Mesh Assembly", commands);
        const D3D12_RESOURCE_STATES before = full ? D3D12_RESOURCE_STATE_UNORDERED_ACCESS : D3D12_RESOURCE_STATE_GENERIC_READ;
        vector<D3D12_RESOURCE_BARRIER> barriers;
        const auto transition = [&](ID3D12Resource* resource, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to) {
            if (resource && from != to)
            {
                barriers.push_back(CD3DX12_RESOURCE_BARRIER::Transition(resource, from, to));
            }
        };
        const auto flush = [&] {
            if (!barriers.empty())
            {
                commands->ResourceBarrier(static_cast<UINT>(barriers.size()), barriers.data());
                barriers.clear();
            }
        };
        if (tableBytes)
        {
            transition(arena.Indices.Get(), before, D3D12_RESOURCE_STATE_COPY_DEST);
            flush();
            commands->CopyBufferRegion(arena.Indices.Get(), 0, upload.Get(), jobBytes, tableBytes);
            transition(arena.Indices.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        }
        else
        {
            transition(arena.Indices.Get(), before, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        }
        transition(arena.Vertices.Get(), before, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        transition(arena.Positions.Get(), before, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        flush();
        if (!jobs.empty())
        {
            // 常駐ページの SRV はフレーム定数ヒープの末尾にある（VirtualGeometryStreaming::PageDescriptors）。
            // このヒープは呼び出し元（PostProcessPass の RendererState::m_CbvHeap）と同じなので、Execute が途中で
            // 戻っても呼び出し元のヒープのまま。この後の DXR の各パスは自分のヒープ（g_Heap）を設定し直す。
            // ページはコピーキューが書く COMMON のバッファで、読み取り状態へ暗黙に昇格する（メッシュシェーダーと同じ）。
            ID3D12DescriptorHeap* heaps[] = {FrameConstants::GetCbvHeap()};
            commands->SetDescriptorHeaps(1, heaps);
            commands->SetComputeRootSignature(g_AssembleRoot.Get());
            commands->SetPipelineState(g_AssemblePipeline.Get());
            const UINT constants[] = {static_cast<UINT>(jobs.size()), clusterInputs ? 1u : 0u};
            commands->SetComputeRoot32BitConstants(0, _countof(constants), constants, 0);
            commands->SetComputeRootShaderResourceView(1, upload->GetGPUVirtualAddress());
            commands->SetComputeRootUnorderedAccessView(2, arena.Vertices->GetGPUVirtualAddress());
            commands->SetComputeRootUnorderedAccessView(3, arena.Indices->GetGPUVirtualAddress() + arena.TableBytes);
            // 展開位置を作らないときは書き込まない（WritePositions = 0）。ルート UAV には頂点バッファを仮に置く。
            commands->SetComputeRootUnorderedAccessView(
                4, (clusterInputs ? arena.Positions : arena.Vertices)->GetGPUVirtualAddress());
            commands->SetComputeRootDescriptorTable(5, VirtualGeometryStreaming::PageDescriptors());
            commands->Dispatch(static_cast<UINT>(jobs.size()), 1, 1);
        }
        transition(arena.Vertices.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_GENERIC_READ);
        transition(arena.Indices.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_GENERIC_READ);
        transition(arena.Positions.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_GENERIC_READ);
        flush();
        ++arena.Version;

        // 索引は使用中の範囲の末尾まで（途中の空きは縮退三角形）。頂点も同様。
        const UINT vertexCount = (max)(arena.VertexRanges.HighWater(), 1u);
        const UINT triangleCount = arena.TriangleRanges.HighWater();
        mesh.VertexBuffer = arena.Vertices;
        mesh.IndexBuffer = arena.Indices;
        mesh.RayClusterPositions = arena.Positions;
        mesh.VertexBufferView = {arena.Vertices->GetGPUVirtualAddress(), vertexCount * UINT(sizeof(StaticModelVertex)),
                                 sizeof(StaticModelVertex)};
        mesh.IndexBufferView = {arena.Indices->GetGPUVirtualAddress() + arena.TableBytes,
                                triangleCount * 3 * UINT(sizeof(uint32_t)), DXGI_FORMAT_R32_UINT};
        mesh.IndexCount = triangleCount * 3;
        return true;
    }

    void ResolveStreamedRayGeometry(ID3D12GraphicsCommandList* commands, FrameResources& frame, RaytracingGeometry& entry)
    {
        const auto* mesh = entry.ClusterSource;
        if (!mesh || !mesh->VirtualGeometryRootFallback || !mesh->VirtualGeometrySettings.Enabled ||
            !VirtualGeometryTraversal::Active())
        {
            return;
        }
        const auto& runtime = mesh->VirtualGeometryLODs[0];
        // 詳細クラスターは GPU の常駐ページから組み立てる。組み立てられなければルートだけのメッシュのまま。
        if (!runtime || !runtime->Pages || !EnsureAssemblePipeline())
        {
            return;
        }
        const uint32_t asset = VirtualGeometryResources::Find(runtime.get());
        if (!VirtualGeometryResources::Ready(asset))
        {
            return;
        }
        const uint32_t pageBase = VirtualGeometryResources::AssetTable()[asset].VertexOffset;
        const uint64_t revision = VirtualGeometryStreaming::RayPageRevision(pageBase);
        auto& cached = g_StreamedGeometry[asset];
        const bool clusterInputs = StreamedClusterInputsWanted();
        // クラスター BLAS の設定が変わったら、展開位置の有無を合わせるため作り直す
        const bool settingsChanged = cached.Active && cached.Arena.ClusterInputs != clusterInputs;
        if (cached.LastSeen != g_Serial && (cached.Revision != revision || settingsChanged))
        {
            const auto& geometry = runtime->Pages->Metadata;
            auto clusters = SelectResidentRayClusters(geometry, pageBase);
            if (clusters != cached.Clusters || settingsChanged)
            {
                const bool rootOnly = clusters.size() == geometry.Roots.size() &&
                    all_of(clusters.begin(), clusters.end(), [&](uint32_t id) {
                        return geometry.Clusters[id].GroupIndex == UINT32_MAX;
                    });
                if (rootOnly)
                {
                    // ルートだけなら元のメッシュを使う。アリーナはそのまま残し、次の差分の起点にする
                    cached.Active = false;
                    cached.Clusters = std::move(clusters);
                }
                else if (UpdateStreamedRayArena(commands, frame, geometry, pageBase, clusters, cached.Arena,
                                                clusterInputs, cached.Mesh))
                {
                    cached.Active = true;
                    cached.Clusters = std::move(clusters);
                }
                else
                {
                    cached.Active = false;
                    cached.Clusters.clear();
                }
            }
            cached.Revision = revision;
        }
        cached.LastSeen = g_Serial;
        if (!cached.Active)
        {
            return;
        }
        const auto& refined = cached.Mesh;
        entry.Vertices = refined.VertexBuffer;
        entry.Indices = refined.IndexBuffer;
        entry.VertexView = refined.VertexBufferView;
        entry.IndexView = refined.IndexBufferView;
        entry.IndexCount = refined.IndexCount;
        entry.VertexState = D3D12_RESOURCE_STATE_GENERIC_READ;
        entry.IndexState = D3D12_RESOURCE_STATE_GENERIC_READ;
        entry.ClusterSource = &refined;
        entry.StreamedRevision = cached.Arena.Version;
    }

    void AccumulateBlasStorageStats(const BottomLevel& bottom)
    {
        if (!bottom.Result)
        {
            return;
        }
        const UINT64 bytes = bottom.Result->GetDesc().Width;
        g_BlasStats.ResultBytes += bytes;
        if (bottom.Clusters)
        {
            ++g_BlasStats.ClusteredBottomLevels;
            g_BlasStats.ResultBytes += bottom.Clusters->GetDesc().Width;
        }
        if (bottom.Quantized)
        {
            ++g_BlasStats.Quantized;
        }
        if (bottom.Compacted && bottom.UncompactedBytes > bytes)
        {
            ++g_BlasStats.Compacted;
            g_BlasStats.CompactionSavedBytes += bottom.UncompactedBytes - bytes;
        }
    }

    bool BuildScene(ID3D12GraphicsCommandList4* commandList, FrameResources& frame)
    {
        RenderProfiler::ScopedEvent profile("DXR Acceleration Structures", commandList);
        auto geometry = GatherRaytracingGeometry();
        for (auto& entry : geometry)
        {
            ResolveStreamedRayGeometry(commandList, frame, entry);
        }
        // 使われなくなったアセットのアリーナは、GPU が使い終えるまで保持してから解放する
        std::erase_if(g_StreamedGeometry, [&frame](auto& item) {
            if (item.second.LastSeen == g_Serial)
            {
                return false;
            }
            RetireArena(frame, item.second.Arena);
            return true;
        });
        // クラスター BLAS の PrimitiveIndex はクラスター内の番号になる。D3D12 標準版・NVAPI 版とも GeometryIndex に
        // 元の番号への戻し方を入れる（kClusterGeometryTableBit）ので、反射 / GI / ガラス / マテリアル影でもそのまま使える。
        const bool useClusters = g_Settings.MegaGeometry && (g_ClusterApi.Execute || UseStandardClusters());
        const bool materialShadows = Raytracing::UsesMaterialRayShadows();
        // マテリアル対応の影キャスター（アルファテスト / 透過率）。インスタンスを FORCE_NON_OPAQUE にして候補を評価する。
        const auto materialShadowCaster = [materialShadows](const RaytracingGeometry& entry) {
            return materialShadows && (entry.ShadowMode == 2u || entry.ShadowMode == 3u);
        };
        const auto geometryKey = [useClusters](const RaytracingGeometry& entry) {
            const bool clustered = useClusters && entry.ClusterSource &&
                                   (entry.ClusterSource->VirtualGeometryRootFallback || entry.IndexCount >= 3072) &&
                                   ClusterIndexCount(*entry.ClusterSource) == entry.IndexCount;
            return GeometryKey(entry.VertexView.BufferLocation, entry.IndexView.BufferLocation,
                               entry.VertexView.SizeInBytes, entry.IndexCount, entry.VertexView.StrideInBytes,
                               static_cast<UINT>(entry.IndexView.Format), clustered, entry.SharedGeometryGeneration,
                               entry.StreamedRevision);
        };
        frame.GlassReady = false;
        frame.HasTransmittanceShadowCasters = false;
        frame.BinaryShadowAlphaSlots.clear();
        frame.TransmissionShadowSlots.clear();
        frame.BinaryShadowNeedsMaterial = false;
        frame.SceneGeometry.clear();
        auto& instances = frame.PendingInstances;
        instances.clear();
        instances.reserve((min)(geometry.size(), static_cast<size_t>(kMaximumInstances)));
        g_BlasStats = {};
        // 前回このスロットで照会したコンパクションサイズを反映する（BLAS のアドレスが変わるので TLAS 構築前）。
        ApplyPendingCompaction(commandList, frame);
        GeometryReadBatch geometryReads(commandList);
        // 下記のインスタンス上限と有効性検証に合わせる。キャッシュ済みの静的 BLAS は入力遷移不要。
        // 共有する頂点・インデックスリソースは1回だけ状態遷移する。
        auto& pendingBlas = frame.PendingBlas;
        pendingBlas.clear();
        pendingBlas.reserve(instances.capacity());
        auto& wantsQuantized = frame.PendingQuantizedBits;
        wantsQuantized.clear();
        map<VertexSourceKey, const RaytracingGeometry*> quantizeSources;
        size_t inputEnd = 0;
        for (size_t index = 0; index < geometry.size() && pendingBlas.size() < kMaximumInstances; ++index)
        {
            const auto& entry = geometry[index];
            if (entry.VertexView.StrideInBytes < sizeof(XMFLOAT3))
            {
                continue;
            }
            inputEnd = index + 1;
            const GeometryKey key = geometryKey(entry);
            auto& cache = BlasCache(frame, key);
            const auto bottom = cache.try_emplace(key).first;
            pendingBlas.push_back(std::addressof(*bottom));
            if (HasUnchangedSkinnedBlas(entry, bottom->second))
            {
                KeepPackedSkinInput(frame, entry, bottom->second);
            }
            else if (!bottom->second.Result || entry.Deforming)
            {
                geometryReads.Add(entry.Vertices.Get(), entry.VertexState);
                geometryReads.Add(entry.Indices.Get(), entry.IndexState);
                if (bottom->second.Result)
                {
                    geometryReads.PrepareUpdate(bottom->second.Result.Get());
                }
                if (WantsQuantizedVertices(entry))
                {
                    const size_t slot = pendingBlas.size() - 1;
                    if (wantsQuantized.empty())
                    {
                        // 量子化不要なら確保・初期化しない。必要時も採用上限のビット数で足りる。
                        const size_t slots = (std::min)(geometry.size(), static_cast<size_t>(kMaximumInstances));
                        wantsQuantized.resize((slots + 63u) / 64u, 0);
                    }
                    wantsQuantized[slot / 64] |= uint64_t{1} << (slot % 64);
                    quantizeSources.emplace(MakeVertexSourceKey(entry), &entry);
                }
            }
        }
        geometryReads.Begin();
        // 頂点ソースの読み取り遷移後に 16bit 量子化をまとめて実行する。
        const auto quantizedSources = QuantizeVertexSources(commandList, frame, quantizeSources);
        // The gathered records already have TLAS order when nothing was filtered. Transfer their
        // storage instead of copying every material and COM reference. Never pin an oversized gather.
        const size_t accepted = pendingBlas.size();
        const bool keepGathered = accepted == geometry.size() && geometry.capacity() <= kMaximumInstances &&
                                  geometry.capacity() <= accepted * 2;
        if (!keepGathered)
        {
            frame.SceneGeometry.reserve(accepted);
        }
        UINT rebuildBudget = static_cast<UINT>((std::max)(g_Settings.DeformingBlasRebuildsPerFrame, 0));
        for (size_t index = 0; index < inputEnd; ++index)
        {
            auto& entry = geometry[index];
            // 先頭区間に却下された項目が無ければストライドを読み直さない。
            if (accepted != inputEnd && entry.VertexView.StrideInBytes < sizeof(XMFLOAT3))
            {
                continue;
            }
            const size_t slot = instances.size();
            auto& [key, bottom] = *pendingBlas[slot];
            ID3D12Resource* packed = nullptr;
            if (!wantsQuantized.empty() && (wantsQuantized[slot / 64] & (uint64_t{1} << (slot % 64))) != 0)
            {
                const auto found = quantizedSources.find(MakeVertexSourceKey(entry));
                if (found != quantizedSources.end())
                {
                    packed = found->second;
                }
            }
            if (!BuildBottomLevel(commandList, entry, bottom, geometryReads, frame, key, packed, rebuildBudget))
            {
                return false;
            }
            if (!entry.Deforming && bottom.LastBuilt != g_Serial)
            {
                // 過去フレームでビルド済みの静的 BLAS: スクラッチは再利用しないので解放し、
                // 未照会ならコンパクションサイズを照会する。
                if (bottom.Scratch)
                {
                    frame.Retired.push_back(bottom.Scratch);
                    bottom.Scratch.Reset();
                }
                QueryCompaction(commandList, frame, key, bottom);
            }
            D3D12_RAYTRACING_INSTANCE_DESC instance{};
            XMFLOAT4X4 transform;
            XMStoreFloat4x4(&transform, XMMatrixTranspose(XMLoadFloat4x4(&entry.World)));
            memcpy(instance.Transform, &transform, sizeof(instance.Transform));
            instance.InstanceID = static_cast<UINT>(instances.size());
            // ビット0は影の可視性。ビット1は AO と反射用に残す。
            // ガラスは専用の可視性ビットを使い、既存の AO/GI 判定は不透明物体としての意味を維持する。
            // bit3 は従来のマテリアル影全体。bit4/5 はアルファテスト / 透過率専用で、
            // 片方だけを必要とする影レイは他方の候補シェーダーを起動しない。
            const bool shadowMaterial = materialShadowCaster(entry);
            if (entry.Transmission > 0.001f)
            {
                instance.InstanceMask = 4;
            }
            else if (entry.CastShadow)
            {
                instance.InstanceMask = 3;
            }
            else
            {
                instance.InstanceMask = 2;
            }
            instance.Flags = D3D12_RAYTRACING_INSTANCE_FLAG_TRIANGLE_CULL_DISABLE;
            if (shadowMaterial)
            {
                instance.InstanceMask |= DxrShadowMask::MaterialInstanceBits(entry.ShadowMode);
                instance.Flags |= D3D12_RAYTRACING_INSTANCE_FLAG_FORCE_NON_OPAQUE;
                frame.HasTransmittanceShadowCasters |= entry.ShadowMode == 3u;
            }
            instance.AccelerationStructure = bottom.Result->GetGPUVirtualAddress();
            if (shadowMaterial)
            {
                // Even unusual transmittance geometry carrying the opaque bit must go through any-hit.
                frame.BinaryShadowNeedsMaterial |=
                    (instance.InstanceMask & (DxrShadowMask::Opaque | DxrShadowMask::AlphaTest)) != 0;
                auto& slots = entry.ShadowMode == 2u ? frame.BinaryShadowAlphaSlots : frame.TransmissionShadowSlots;
                slots.emplace_back(static_cast<UINT>(instance.InstanceID), UsesClusteredGeometry(key));
            }
            instances.push_back(instance);
            entry.ClusterSource = nullptr;
            if (!keepGathered)
            {
                frame.SceneGeometry.push_back(std::move(entry));
            }
        }
        if (keepGathered)
        {
            frame.SceneGeometry = std::move(geometry);
        }
        BuildGlassMetadata(frame);
        // TLAS 構築とレイ判定の前に、すべての BLAS 書き込みを可視化する。
        geometryReads.Finish();
        if (!frame.CompactionPending.empty() && frame.CompactionSizes && frame.CompactionReadback)
        {
            // ビルド時に書かれたコンパクションサイズをリードバックへ写す。次にこのスロットを使うときに読む。
            const auto toCopy = CD3DX12_RESOURCE_BARRIER::Transition(
                frame.CompactionSizes.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
            commandList->ResourceBarrier(1, &toCopy);
            commandList->CopyBufferRegion(frame.CompactionReadback.Get(), 0, frame.CompactionSizes.Get(), 0,
                                          static_cast<UINT64>(frame.CompactionPending.size()) * sizeof(UINT64));
            const auto toWrite = CD3DX12_RESOURCE_BARRIER::Transition(
                frame.CompactionSizes.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            commandList->ResourceBarrier(1, &toWrite);
            frame.CompactionReadbackValid = true;
        }
        // 今フレームで使わなかった量子化頂点（ビルド済みの静的メッシュ分など）は解放する。
        for (auto iterator = frame.PackedSources.begin(); iterator != frame.PackedSources.end();)
        {
            if (iterator->second.LastUsed != g_Serial)
            {
                if (iterator->second.Buffer)
                {
                    frame.Retired.push_back(iterator->second.Buffer);
                }
                iterator = frame.PackedSources.erase(iterator);
            }
            else
            {
                ++iterator;
            }
        }
        // Visit each cache node once: only the retained BLAS contribute to storage statistics.
        g_BlasStats.ResultBytes = 0;
        for (auto* cache : {&frame.Geometry, &g_SharedBlas})
        {
            std::erase_if(*cache, [&](const auto& item) {
                const auto& bottom = item.second;
                if (bottom.LastSeen == g_Serial)
                {
                    AccumulateBlasStorageStats(bottom);
                    return false;
                }
                // The current slot's fence also covers earlier submissions using shared geometry.
                for (const auto* buffer : {std::addressof(bottom.Result), std::addressof(bottom.Scratch),
                                           std::addressof(bottom.Vertices), std::addressof(bottom.Indices),
                                           std::addressof(bottom.Clusters)})
                {
                    if (*buffer)
                    {
                        frame.Retired.push_back(*buffer);
                    }
                }
                return true;
            });
        }
        g_BlasStats.BottomLevels = static_cast<UINT>(frame.Geometry.size() + g_SharedBlas.size());
        g_InstanceCount = static_cast<UINT>(instances.size());
        if (instances.empty())
        {
            return false;
        }
        // The slot's upload survives BLAS refits. Check every transform, mask, ID, flag and address;
        // a referenced BLAS update still requires a new TLAS even if all instance bytes match.
        const size_t instanceBytes = instances.size() * sizeof(instances.front());
        const bool sameInstances = frame.Instances && frame.BuiltInstances.size() == instances.size() &&
                                   std::memcmp(frame.BuiltInstances.data(), instances.data(), instanceBytes) == 0;
        if (sameInstances && frame.TopLevel)
        {
            // Other frame slots can build unrelated BLAS. Every accepted map node was marked seen
            // before retirement; these are exactly the inputs of this TLAS (duplicates are safe).
            // A changed global revision alone is not proof that these inputs changed. Fall back to
            // a rebuild if the counter wrapped. No scan is needed on globally unchanged frames.
            const UINT64 last = frame.BuiltBlasRevision;
            if (last == g_BlasRevision ||
                (last < g_BlasRevision && std::none_of(pendingBlas.begin(), pendingBlas.end(),
                                                       [last](const auto* node) { return node->second.Revision > last; })))
            {
                frame.BuiltBlasRevision = g_BlasRevision;
                return true;
            }
        }
        if (!sameInstances)
        {
            frame.BuiltInstances.clear();
            if (!EnsureBuffer(frame.Instances, instanceBytes, D3D12_HEAP_TYPE_UPLOAD,
                              D3D12_RESOURCE_STATE_GENERIC_READ, L"TLAS Instance Descriptions"))
            {
                return false;
            }
            void* mapped = nullptr;
            const CD3DX12_RANGE noRead(0, 0);
            if (FAILED(frame.Instances->Map(0, &noRead, &mapped)))
            {
                return false;
            }
            memcpy(mapped, instances.data(), instanceBytes);
            frame.Instances->Unmap(0, nullptr);
        }
        D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS inputs{};
        inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
        inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
        inputs.NumDescs = g_InstanceCount;
        inputs.InstanceDescs = frame.Instances->GetGPUVirtualAddress();
        inputs.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
        // 最適化：ドライバーへのサイズ照会は、インスタンス数かフラグが変わったときだけ行う。
        if (frame.PrebuildCount != g_InstanceCount || frame.PrebuildFlags != inputs.Flags)
        {
            frame.PrebuildSizes = {};
            g_Device->GetRaytracingAccelerationStructurePrebuildInfo(&inputs, &frame.PrebuildSizes);
            frame.PrebuildCount = g_InstanceCount;
            frame.PrebuildFlags = inputs.Flags;
        }
        const D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO sizes = frame.PrebuildSizes;
        if (sizes.ResultDataMaxSizeInBytes == 0)
        {
            frame.PrebuildCount = UINT_MAX; // 照会失敗時は次フレームで再照会する
            return false;
        }
        if (!EnsureBuffer(frame.TopLevel, sizes.ResultDataMaxSizeInBytes, D3D12_HEAP_TYPE_DEFAULT,
                          D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE, L"Scene TLAS") ||
            !EnsureBuffer(frame.Scratch, sizes.ScratchDataSizeInBytes, D3D12_HEAP_TYPE_DEFAULT,
                          D3D12_RESOURCE_STATE_UNORDERED_ACCESS, L"TLAS Scratch"))
        {
            return false;
        }
        D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC build{};
        build.Inputs = inputs;
        build.DestAccelerationStructureData = frame.TopLevel->GetGPUVirtualAddress();
        build.ScratchAccelerationStructureData = frame.Scratch->GetGPUVirtualAddress();
        commandList->BuildRaytracingAccelerationStructure(&build, 0, nullptr);
        const auto barrier = CD3DX12_RESOURCE_BARRIER::UAV(frame.TopLevel.Get());
        commandList->ResourceBarrier(1, &barrier);
        frame.BuiltInstances.swap(instances);
        frame.BuiltBlasRevision = g_BlasRevision;
        return true;
    }

    void FindSunDirection()
    {
        g_SunDirection = {};
        for (EntityID entity : World::GetView<SunComponent, LightComponent>())
        {
            const auto& light = ComponentManager::GetComponentUnchecked<LightComponent>(entity);
            if (light.Type == LightType::Directional && light.RenderMode == LightRenderMode::Physical &&
                light.IsActive && light.CastShadow && light.AffectsOpaque && light.Intensity > 0.0f)
            {
                XMFLOAT3 direction;
                XMStoreFloat3(&direction, XMVector3Normalize(XMLoadFloat3(&light.Direction)));
                g_SunDirection = {direction.x, direction.y, direction.z, 1.0f};
                return;
            }
        }
    }
} // 名前空間

bool Raytracing::Initialize(ID3D12Device* device, ID3D12DescriptorHeap* heap, UINT increment)
{
    Shutdown();
    g_Heap = heap;
    g_Increment = increment;
    if (!device || !heap || increment == 0)
    {
        return false;
    }
    for (UINT slot = 0; slot < kFrameCount; ++slot)
    {
        D3D12_SHADER_RESOURCE_VIEW_DESC empty{};
        empty.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
        empty.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        empty.Buffer.NumElements = 1;
        empty.Buffer.StructureByteStride = sizeof(GlassMesh);
        device->CreateShaderResourceView(nullptr, &empty, Cpu(GlassTableIndex(slot)));
    }
    if (!device || !heap || increment == 0)
    {
        return false;
    }
    // マテリアルのピクセルシェーダーはラスタ専用デバイスでも b5 のプレビュー識別値を読む。
    // DXR 機能の検査前に、有効なゼロ埋めの定数バッファを用意する。
    const auto lightingHeap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_UPLOAD);
    const auto lightingDescription = CD3DX12_RESOURCE_DESC::Buffer(kLightingStride * kFrameCount);
    if (FAILED(device->CreateCommittedResource(&lightingHeap, D3D12_HEAP_FLAG_NONE, &lightingDescription,
                                               D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                               IID_PPV_ARGS(&g_LightingConstants))))
    {
        return false;
    }
    void* rasterLightingData = nullptr;
    D3D12_RANGE lightingNoRead{0, 0};
    if (FAILED(g_LightingConstants->Map(0, &lightingNoRead, &rasterLightingData)))
    {
        return false;
    }
    memset(rasterLightingData, 0, kLightingStride * kFrameCount);
    g_MappedLightingConstants = static_cast<BYTE*>(rasterLightingData);
    D3D12_SHADER_RESOURCE_VIEW_DESC fallback{};
    fallback.Format = DXGI_FORMAT_R16G16_FLOAT;
    fallback.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    fallback.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    fallback.Texture2D.MipLevels = 1;
    device->CreateShaderResourceView(nullptr, &fallback, Cpu(kFallbackSrv));
    char disabled[8]{};
    if (GetEnvironmentVariableA("DX12_DISABLE_DXR", disabled, sizeof(disabled)) > 0 && atoi(disabled) != 0)
    {
        g_Status = "検証設定で DXR を無効にしています";
        WriteGraphicsLog("DXR: disabled by validation override; raster fallback\n");
        return false;
    }
    D3D12_FEATURE_DATA_D3D12_OPTIONS5 options{};
    D3D12_FEATURE_DATA_SHADER_MODEL shaderModel{D3D_SHADER_MODEL_6_5};
    if (FAILED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5, &options, sizeof(options))) ||
        options.RaytracingTier < D3D12_RAYTRACING_TIER_1_1 ||
        FAILED(device->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &shaderModel, sizeof(shaderModel))) ||
        shaderModel.HighestShaderModel < D3D_SHADER_MODEL_6_5 ||
        FAILED(device->QueryInterface(IID_PPV_ARGS(&g_Device))))
    {
        g_Status = "DXR Tier 1.1 / Shader Model 6.5 非対応";
        WriteGraphicsLog("DXR: unavailable; keeping raster rendering\n");
        return false;
    }
    CD3DX12_DESCRIPTOR_RANGE ranges[8];
    ranges[0].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 1);
    ranges[1].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 2);
    ranges[2].Init(D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0);
    ranges[3].Init(D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 5, 1);
    ranges[4].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 3);
    ranges[5].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 4);
    ranges[6].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 5);
    ranges[7].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 6);
    if (!Stbn::Initialize(device, GraphicsDevice::GetCommandQueue()))
    {
        WriteGraphicsLog("STBN: GPU upload failed\n");
        return false;
    }
    // 12：マテリアル対応の影レイが読む表（GraphicsDevice のガラス表と同じ並び：space12〜14）
    CD3DX12_DESCRIPTOR_RANGE shadowMaterialRanges[4];
    shadowMaterialRanges[0].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 12);
    shadowMaterialRanges[1].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, RendererState::g_kGLASS_MAX_MESHES, 1, 12);
    shadowMaterialRanges[2].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, RendererState::g_kGLASS_MAX_MESHES, 0, 13);
    shadowMaterialRanges[3].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, RendererState::g_kGLASS_MAX_MESHES, 0, 14);
    CD3DX12_ROOT_PARAMETER parameters[13];
    parameters[0].InitAsShaderResourceView(0);
    for (UINT index = 0; index < 3; ++index)
    {
        parameters[index + 1].InitAsDescriptorTable(1, &ranges[index]);
    }
    parameters[4].InitAsConstantBufferView(0);
    for (UINT index = 3; index < 8; ++index)
    {
        parameters[index + 2].InitAsDescriptorTable(1, &ranges[index]);
    }
    parameters[10].InitAsUnorderedAccessView(0, 9);
    parameters[11].InitAsShaderResourceView(0, 16);
    parameters[12].InitAsDescriptorTable(_countof(shadowMaterialRanges), shadowMaterialRanges);
    const CD3DX12_ROOT_SIGNATURE_DESC rootDescription(_countof(parameters), parameters);
    ComPtr<ID3DBlob> serialized;
    ComPtr<ID3DBlob> errors;
    if (FAILED(D3D12SerializeRootSignature(&rootDescription, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, &errors)) ||
        FAILED(PersistentPsoCache::CreateRootSignature(device, 0, serialized->GetBufferPointer(), serialized->GetBufferSize(),
                                           IID_PPV_ARGS(&g_RootSignature))))
    {
        g_Status = "DXR root signature 作成失敗";
        return false;
    }
    ComPtr<ID3DBlob> shader;
    if (FAILED(D3DReadFileToBlob(NrdDenoiser::IsCompiled() ? L"shader/hlsl/build/RaytracingNrdCS.cso"
                                                           : L"shader/hlsl/build/RaytracingCS.cso",
                                 &shader)))
    {
        g_Status = "RaytracingCS.cso がありません";
        return false;
    }
    D3D12_COMPUTE_PIPELINE_STATE_DESC pipeline{};
    pipeline.pRootSignature = g_RootSignature.Get();
    pipeline.CS = CD3DX12_SHADER_BYTECODE(shader.Get());
    WriteGraphicsLog("Step: DXR shadow/AO pipeline\n");
    if (FAILED(PersistentPsoCache::Compute(device, pipeline, g_Pipeline)) ||
        !EnsureBuffer(g_Constants, kConstantStride * kFrameCount, D3D12_HEAP_TYPE_UPLOAD,
                      D3D12_RESOURCE_STATE_GENERIC_READ, L"Raytracing Frame Constants") ||
        !EnsureBuffer(g_LightingConstants, kLightingStride * kFrameCount, D3D12_HEAP_TYPE_UPLOAD,
                      D3D12_RESOURCE_STATE_GENERIC_READ, L"Scene Ray Lighting Constants"))
    {
        g_Pipeline.Reset();
        g_Status = "DXR pipeline 作成失敗";
        return false;
    }
    {
        void* mapped = nullptr;
        const D3D12_RANGE noRead{0, 0};
        if (FAILED(g_Constants->Map(0, &noRead, &mapped)) || !mapped)
        {
            g_Pipeline.Reset();
            g_Status = "DXR constants map 失敗";
            return false;
        }
        g_MappedConstants = static_cast<BYTE*>(mapped);
    }
    if (NrdDenoiser::IsCompiled())
    {
        shader.Reset();
        if (FAILED(D3DReadFileToBlob(L"shader/hlsl/build/NrdComposeShadowCS.cso", &shader)))
        {
            return false;
        }
        pipeline.CS = CD3DX12_SHADER_BYTECODE(shader.Get());
        if (FAILED(PersistentPsoCache::Compute(device, pipeline, g_ComposeShadow)))
        {
            return false;
        }
        shader.Reset();
        if (FAILED(D3DReadFileToBlob(L"shader/hlsl/build/NrdComposeAmbientCS.cso", &shader)))
        {
            return false;
        }
        pipeline.CS = CD3DX12_SHADER_BYTECODE(shader.Get());
        if (FAILED(PersistentPsoCache::Compute(device, pipeline, g_ComposeAmbient)))
        {
            return false;
        }
        // Keep the two existing single-signal pipelines usable with older shader bundles.
        shader.Reset();
        g_ComposeVisibility.Reset();
        if (SUCCEEDED(D3DReadFileToBlob(L"shader/hlsl/build/NrdComposeVisibilityCS.cso", &shader)))
        {
            pipeline.CS = CD3DX12_SHADER_BYTECODE(shader.Get());
            if (FAILED(PersistentPsoCache::Compute(device, pipeline, g_ComposeVisibility)))
            {
                g_ComposeVisibility.Reset();
            }
        }
        if (!g_ComposeVisibility)
        {
            WriteGraphicsLog("NRD: combined shadow / AO shader unavailable, composing separately\n");
        }
    }
    g_Status = "DXR Tier 1.1 対応";
    if (g_MappedLightingConstants)
    {
        memset(g_MappedLightingConstants, 0, kLightingStride * kFrameCount);
    }
    WriteGraphicsLog("Step: RayReflections::Initialize\n");
    if (!RayReflections::Initialize(device, heap, increment))
    {
        WriteGraphicsLog("DXR: reflection pipeline initialization failed\n");
    }
    WriteGraphicsLog("Step: OptixDenoiser::Initialize\n");
    if (!OptixDenoiser::Initialize(device))
    {
        WriteGraphicsLog("OptiX unavailable: %s\n", OptixDenoiser::GetStatus());
    }
    char clusterMode[8]{};
    if (GetEnvironmentVariableA("DX12_RTX_MEGA_GEOMETRY", clusterMode, sizeof(clusterMode)) > 0)
    {
        g_Settings.MegaGeometry = atoi(clusterMode) != 0;
    }
    if (UseStandardClusters())
    {
        // DX12_RT_CLUSTERS=1：D3D12 標準の RT Clusters を NVAPI より優先し、クラスター BLAS を有効にする。
        g_Settings.MegaGeometry = true;
        WriteGraphicsLog("RT Clusters: D3D12 standard cluster operations enabled for shadow/AO\n");
    }
    WriteGraphicsLog("RTX Mega Geometry: %s\n",
                     g_ClusterApi.Initialize(device) ? "NVAPI clusters ready for static shadow/AO"
                                                     : "unsupported; using conventional DXR");
    WriteGraphicsLog("DXR: Tier 1.1 inline raytracing ready\n");
    return true;
}

void Raytracing::Shutdown()
{
    WriteGraphicsLog("DXR shutdown: release streamed geometry\n");
    g_StreamedGeometry.clear();
    WriteGraphicsLog("DXR shutdown: unload NVAPI clusters\n");
    g_ClusterApi.Shutdown();
    g_TelemetryPipeline.Reset();
    g_TelemetryPipelineTried = false;
    WriteGraphicsLog("DXR shutdown: release reflection and GI resources\n");
    RayReflections::Shutdown();
    Stbn::Shutdown();
    WriteGraphicsLog("DXR shutdown: release OptiX interop\n");
    OptixDenoiser::Shutdown();
    WriteGraphicsLog("DXR shutdown: release NRD and frame resources\n");
    g_NrdSun.reset();
    g_NrdWidth = g_NrdHeight = g_NrdDispatchCount = 0;
    g_NrdHistoryValid = false;
    g_NrdCamera = g_kINVALID_ENTITY;
    g_ComposeShadow.Reset();
    g_ComposeAmbient.Reset();
    g_ComposeVisibility.Reset();
    g_NrdAmbient.reset();
    WriteGraphicsLog("DXR shutdown: release acceleration structures\n");
    if (g_SharedBlasBuilds)
    {
        WriteGraphicsLog("DXR shared terrain BLAS: builds=%llu reuses=%llu\n",
                         static_cast<unsigned long long>(g_SharedBlasBuilds),
                         static_cast<unsigned long long>(g_SharedBlasReuses));
    }
    g_SharedBlas.clear();
    g_SharedBlasBuilds = g_SharedBlasReuses = 0;
    g_Frames = {};
    if (g_ClasCache.Builds)
    {
        WriteGraphicsLog("RT Clusters CLAS cache: builds=%llu hits=%llu\n",
                         static_cast<unsigned long long>(g_ClasCache.Builds),
                         static_cast<unsigned long long>(g_ClasCache.Hits));
    }
    g_ClasCache.Reset();
    g_ClasCache.Builds = g_ClasCache.Hits = 0;
    g_SharedGuides = {};
    if (g_Constants && g_MappedConstants)
    {
        g_Constants->Unmap(0, nullptr);
        g_MappedConstants = nullptr;
    }
    if (g_LightingConstants && g_MappedLightingConstants)
    {
        g_LightingConstants->Unmap(0, nullptr);
        g_MappedLightingConstants = nullptr;
    }
    g_Constants.Reset();
    g_LightingConstants.Reset();
    g_LightShadowFlags = {};
    g_Pipeline.Reset();
    g_RootSignature.Reset();
    g_Device.Reset();
    g_Heap.Reset();
    g_Active = false;
    g_ReflectionsActive = false;
    g_GiActive = false;
    g_ShadowHistoryValid = false;
    g_AmbientHistoryValid = false;
    g_InstanceCount = 0;
    g_Serial = 0;
    g_QuantizePipeline.Reset();
    g_QuantizeRoot.Reset();
    g_QuantizeTried = false;
    g_RebuildStagger = 0;
    g_BlasStats = {};
    WriteGraphicsLog("DXR shutdown: released\n");
}

void Raytracing::ReleaseInactiveResources()
{
    if (!g_Device || !GpuMemoryBudget::Options.Enabled || !GpuMemoryBudget::Options.ReleaseInactive)
    {
        return;
    }
    const bool needed = RendererSettings::GetRealtimeGiEnabled() ||
                        (g_Settings.Enabled && (UsesRaytracedShadows() || UsesRaytracedAmbientOcclusion() ||
                                                g_Settings.Reflections || RenderQuality::Get().RaytracedRefraction));
    const bool releaseSun = g_NrdSun && (!needed || !g_Settings.Denoise || !UsesRaytracedShadows());
    const bool releaseAmbient = g_NrdAmbient && (!needed || !g_Settings.Denoise || !UsesRaytracedAmbientOcclusion());
    bool releaseScene = !needed && !g_SharedBlas.empty();
    for (const auto& frame : g_Frames)
    {
        releaseScene |= !needed && (frame.TopLevel || frame.Result || !frame.Geometry.empty());
    }
    if (!(releaseScene || releaseSun || releaseAmbient) || !GraphicsDevice::WaitForGpuIdle())
    {
        return;
    }
    if (releaseSun)
    {
        g_NrdSun.reset();
        g_ShadowHistoryValid = false;
    }
    if (releaseAmbient)
    {
        g_NrdAmbient.reset();
        g_AmbientHistoryValid = false;
    }
    if (releaseScene)
    {
        g_StreamedGeometry.clear();
        g_SharedBlas.clear();
        g_Frames = {};
        g_ClasCache.Reset();
        g_SharedGuides = {};
        g_InstanceCount = 0;
        g_Active = g_ReflectionsActive = g_GiActive = false;
        g_NrdHistoryValid = false;
        g_GuideSerial = 0;
        g_BlasStats = {};
    }
}

void Raytracing::Execute(ID3D12GraphicsCommandList* commandList, ID3D12Resource* depth, ID3D12Resource* normal,
                         D3D12_GPU_DESCRIPTOR_HANDLE depthSrv, D3D12_GPU_DESCRIPTOR_HANDLE normalSrv, UINT frameIndex)
{
    g_Active = false;
    g_ReflectionsActive = false;
    g_GiActive = false;
    const bool shadowHistoryValid = g_ShadowHistoryValid;
    const bool ambientHistoryValid = g_AmbientHistoryValid;
    g_ShadowHistoryValid = false;
    g_AmbientHistoryValid = false;
    g_NrdDispatchCount = 0;
    g_AmbientDispatchCount = 0;
    g_InstanceCount = 0;
    g_FrameIndex = frameIndex % kFrameCount;
    g_Frames[g_FrameIndex].Retired.clear();
    auto updateLighting = [&](bool sceneReady) {
        if (!g_LightingConstants)
        {
            return;
        }
        LightingConstants lighting{};
        const bool rayShadows = UsesRaytracedShadows();
        const float shadowMode = static_cast<float>(rayShadows);
        lighting.Flags = {static_cast<float>(rayShadows), shadowMode,
                          static_cast<float>(sceneReady),
                          sceneReady && g_Frames[g_FrameIndex].GlassReady
                              ? static_cast<float>(g_Frames[g_FrameIndex].SceneGeometry.size())
                              : 0.0f};
        lighting.Parameters = {clamp(g_Settings.ShadowDistance, 1.0f, 50000.0f),
                               clamp(g_Settings.NormalBias, 0.001f, 0.1f),
                               clamp(g_Settings.SunAngularRadius, 0.0f, 0.05f),
                               -static_cast<float>(clamp(g_Settings.Samples, 1, 8))};
        lighting.Lights = g_LightShadowFlags;
        {
            const auto& current = g_Frames[g_FrameIndex];
            const bool materialShadows =
                rayShadows && sceneReady && current.GlassReady && Raytracing::UsesMaterialRayShadows();
            lighting.MaterialFlags = {materialShadows ? 1.0f : 0.0f,
                                      materialShadows && current.HasTransmittanceShadowCasters ? 1.0f : 0.0f,
                                      NeuralRaySamplingEnabled() ? 1.0f : 0.0f,
                                      sceneReady && current.GlassReady && ReflectionsRequested() ? 1.0f : 0.0f};
        }
        if (g_MappedLightingConstants)
        {
            memcpy(g_MappedLightingConstants + g_FrameIndex * kLightingStride, &lighting, sizeof(lighting));
        }
    };
    updateLighting(false);
    // 修正：DXR GI は RT の ON/OFF（g_Settings.Enabled）に関係なく実行する
    const bool giRequested = RendererSettings::GetRealtimeGiEnabled();
    const bool rtFeatures = g_Settings.Enabled && (UsesRaytracedShadows() || UsesRaytracedAmbientOcclusion() ||
                                                   g_Settings.Reflections || RenderQuality::Get().RaytracedRefraction);
    if (!IsAvailable() || !(rtFeatures || giRequested) || !commandList || !depth || !normal)
    {
        g_NrdHistoryValid = false;
        return;
    }
    RenderProfiler::ScopedEvent profile("DXR Shadows / AO", commandList);
    ++g_Serial;
    FrameResources& frame = g_Frames[g_FrameIndex];
    const auto extent = depth->GetDesc();
    ComPtr<ID3D12GraphicsCommandList4> rayCommands;
    if (FAILED(commandList->QueryInterface(IID_PPV_ARGS(&rayCommands))) ||
        !EnsureOutput(frame, static_cast<UINT>(extent.Width), extent.Height) || !BuildScene(rayCommands.Get(), frame))
    {
        return;
    }
    FindSunDirection();
    const EntityID cameraEntity = Camera::GetCameraEntity();
    if (cameraEntity != g_NrdCamera)
    {
        g_NrdHistoryValid = false;
    }
    g_NrdCamera = cameraEntity;
    // NRD 対応の追跡シェーダーは、デノイズ無効時も4つのガイドを出力する。
    const bool guidesReady = !NrdDenoiser::IsCompiled() || EnsureDenoiser(frame);
    if (!guidesReady)
    {
        return;
    }
    XMMATRIX view;
    XMMATRIX projection;
    Camera::GetCameraMatrices(Camera::GetCameraEntity(), view, projection);
    Constants constants{};
    XMStoreFloat4x4(&constants.InvViewProjection, XMMatrixTranspose(XMMatrixInverse(nullptr, view * projection)));
    constants.SunDirection = g_SunDirection;
    // w = マテリアル対応の影レイが読める表のインスタンス数（0 = 無効：従来どおり不透明だけを判定）
    const bool materialShadows = UsesRaytracedShadows() && UsesMaterialRayShadows() && frame.GlassReady;
    const bool binaryMaterialShadows = materialShadows && frame.BinaryShadowNeedsMaterial;
    constants.Stability = {g_Settings.StableSampling ? 1.f : 0.f, 0, 0,
                           binaryMaterialShadows ? static_cast<float>(frame.SceneGeometry.size()) : 0.0f};
    constants.ExtentSamples = {frame.Width, frame.Height, static_cast<UINT>(clamp(g_Settings.Samples, 1, 8)),
                               static_cast<UINT>(g_Serial)};
    constants.Distances = {clamp(g_Settings.ShadowDistance, 1.0f, 50000.0f),
                           clamp(g_Settings.AmbientRadius, 0.05f, 10.0f), clamp(g_Settings.NormalBias, 0.001f, 0.1f),
                           clamp(g_Settings.SunAngularRadius, 0.0f, 0.05f)};
    constants.Features = {static_cast<UINT>(UsesRaytracedShadows()), static_cast<UINT>(UsesRaytracedAmbientOcclusion()),
                          static_cast<UINT>(NrdDenoiser::IsCompiled() && g_Settings.Denoise), 0};
    XMStoreFloat4x4(&constants.WorldToView, XMMatrixTranspose(view));
    NrdFrame nrdFrame;
    XMStoreFloat4x4(&nrdFrame.View, view);
    XMStoreFloat4x4(&nrdFrame.Projection, projection);
    const auto projectionJitter = SceneDepth::ProjectionJitter(nrdFrame.Projection);
    nrdFrame.Jitter = {-projectionJitter.x * frame.Width * 0.5f, projectionJitter.y * frame.Height * 0.5f};
    SceneDepth::SetProjectionJitter(nrdFrame.Projection, {});
    nrdFrame.PreviousView = g_NrdHistoryValid ? g_PreviousNrdFrame.View : nrdFrame.View;
    nrdFrame.PreviousProjection = g_NrdHistoryValid ? g_PreviousNrdFrame.Projection : nrdFrame.Projection;
    nrdFrame.PreviousJitter = g_NrdHistoryValid ? g_PreviousNrdFrame.Jitter : nrdFrame.Jitter;
    nrdFrame.LightDirection = {g_SunDirection.x, g_SunDirection.y, g_SunDirection.z};
    nrdFrame.FrameIndex = g_FrameIndex;
    nrdFrame.Sequence = static_cast<UINT>(g_Serial);
    nrdFrame.StableProfile = g_Settings.StableNrdProfile;
    nrdFrame.Range = 2000.0f;
    nrdFrame.AmbientRadius = constants.Distances.y;
    if (ComponentManager::HasComponent<CameraComponent>(cameraEntity))
    {
        const auto& cam = ComponentManager::GetComponentUnchecked<CameraComponent>(cameraEntity);
        // 無限遠逆 Z 透視投影では FarClip (例: 1000 m) を超えた大規模地形も描画されるため、
        // NRD のデノイズ範囲が途中で切れて生の 1 spp ノイズがちらつかないよう遠方まで広げる。
        float minRange = 1.0f;
        if (!cam.IsOrthographic)
        {
            minRange = 50000.0f;
        }
        nrdFrame.Range = (max)(cam.FarClip, minRange);
    }
    nrdFrame.ResetHistory = !g_NrdHistoryValid;
    const uint64_t historyConfiguration = static_cast<uint64_t>(g_Settings.RenderMode) |
                                          (static_cast<uint64_t>(g_Settings.Reflections) << 8) |
                                          (static_cast<uint64_t>(g_Settings.Denoise) << 9) |
                                          (static_cast<uint64_t>(RendererSettings::GetRealtimeGiEnabled()) << 10) |
                                          (static_cast<uint64_t>(g_Settings.RadianceDenoiser) << 16) |
                                          (static_cast<uint64_t>(g_Settings.StableNrdProfile) << 20) |
                                          (static_cast<uint64_t>(g_Settings.StableSampling) << 21);
    const auto temporalState =
        TemporalHistory::Context::Capture(cameraEntity, frame.Width, frame.Height, historyConfiguration);
    const auto historyDecision = TemporalHistory::Evaluate(g_PreviousTemporalState, temporalState, g_NrdHistoryValid);
    nrdFrame.HistoryResetReasons = historyDecision.Reasons;
    nrdFrame.ResetHistory |= !historyDecision.CanReuse;
    if (nrdFrame.ResetHistory)
    {
        nrdFrame.PreviousView = nrdFrame.View;
        nrdFrame.PreviousProjection = nrdFrame.Projection;
        nrdFrame.PreviousJitter = nrdFrame.Jitter;
    }
    NrdFrame sunFrame = nrdFrame;
    const auto& oldDirection = g_PreviousNrdFrame.LightDirection;
    const float directionSimilarity = oldDirection.x * nrdFrame.LightDirection.x +
                                      oldDirection.y * nrdFrame.LightDirection.y +
                                      oldDirection.z * nrdFrame.LightDirection.z;
    // 太陽半径の半分を超える移動では、前フレームの半影を引き継がない。
    const float shadowHistoryAngle = (max)(constants.Distances.w * 0.5f, XMConvertToRadians(0.5f));
    sunFrame.ResetHistory |= !shadowHistoryValid || directionSimilarity < cosf(shadowHistoryAngle) ||
                             g_PreviousShadowDistances.x != constants.Distances.x ||
                             g_PreviousShadowDistances.z != constants.Distances.z ||
                             g_PreviousShadowDistances.w != constants.Distances.w;
    NrdFrame ambientFrame = nrdFrame;
    ambientFrame.ResetHistory |= !ambientHistoryValid || g_PreviousNrdFrame.AmbientRadius != nrdFrame.AmbientRadius;
    // 履歴が有効な信号は NRD が使う最初のレイだけ追跡する。
    constants.Stability.y = constants.Features.z != 0 && !sunFrame.ResetHistory ? 1.0f : 0.0f;
    constants.Stability.z = constants.Features.z != 0 && !ambientFrame.ResetHistory ? 1.0f : 0.0f;
    constants.Jitter = {nrdFrame.Jitter.x, nrdFrame.Jitter.y, nrdFrame.PreviousJitter.x, nrdFrame.PreviousJitter.y};
    // Features.z: bit 0 enables denoising, bit 1 opts into material IDs in the existing guide.
    if (constants.Features.z != 0u && NrdDenoiser::UseSpecularMaterialIds())
    {
        constants.Features.z |= 2u;
    }
    // Sky pixels carry viewZ=1e6; a larger (or invalid) range needs the original hardware-depth test.
    const bool composeFromViewZ =
        (constants.Features.z & 1u) != 0u && nrdFrame.Range > 0.0f && nrdFrame.Range <= 1000000.0f;
    if (composeFromViewZ)
    {
        constants.Features.z |= 4u;
    }
    memcpy(&constants.Features.w, &nrdFrame.Range, sizeof(float));
    if (!g_MappedConstants)
    {
        return;
    }
    memcpy(g_MappedConstants + g_FrameIndex * kConstantStride, &constants, sizeof(constants));

    ID3D12Resource* velocity = RenderTargets::GetGBufferResource(GBufferType::VELOCITY);
    ID3D12Resource* material = RenderTargets::GetGBufferResource(GBufferType::MATERIAL);
    {
        D3D12_RESOURCE_BARRIER enterBarriers[10]{};
        UINT enterCount = 0;
        enterBarriers[enterCount++] = CD3DX12_RESOURCE_BARRIER::Transition(
            depth, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        enterBarriers[enterCount++] = CD3DX12_RESOURCE_BARRIER::Transition(
            normal, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        enterBarriers[enterCount++] = CD3DX12_RESOURCE_BARRIER::Transition(
            frame.Result.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        if (NrdDenoiser::IsCompiled())
        {
            for (auto& guide : frame.Guides)
            {
                enterBarriers[enterCount++] = CD3DX12_RESOURCE_BARRIER::Transition(
                    guide.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            }
            enterBarriers[enterCount++] = CD3DX12_RESOURCE_BARRIER::Transition(
                frame.AmbientGuide.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            if (velocity)
            {
                enterBarriers[enterCount++] = CD3DX12_RESOURCE_BARRIER::Transition(
                    velocity, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            }
            if (material)
            {
                enterBarriers[enterCount++] = CD3DX12_RESOURCE_BARRIER::Transition(
                    material, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            }
        }
        commandList->ResourceBarrier(enterCount, enterBarriers);
    }
    ID3D12DescriptorHeap* heaps[] = {g_Heap.Get()};
    commandList->SetDescriptorHeaps(1, heaps);
    commandList->SetComputeRootSignature(g_RootSignature.Get());
    const bool instrumented = RayTelemetry::IsCollecting() && EnsureTelemetryPipeline();
    RayTelemetry::Data().RecordProvider(RayTelemetry::ShadowAo, instrumented);
    commandList->SetPipelineState(instrumented ? g_TelemetryPipeline.Get() : g_Pipeline.Get());
    if (instrumented)
    {
        commandList->SetComputeRootUnorderedAccessView(10, RayTelemetry::Data().Address());
    }
    Stbn::Bind(commandList, 11);
    // 表は常にバインドする（無効時もシェーダーは読まないが、ルート引数を未設定のままにしない）
    commandList->SetComputeRootDescriptorTable(12, Gpu(GlassTableIndex(g_FrameIndex)));
    commandList->SetComputeRootShaderResourceView(0, frame.TopLevel->GetGPUVirtualAddress());
    commandList->SetComputeRootDescriptorTable(1, depthSrv);
    commandList->SetComputeRootDescriptorTable(2, normalSrv);
    commandList->SetComputeRootDescriptorTable(3, Gpu(kUavStart + g_FrameIndex));
    commandList->SetComputeRootConstantBufferView(4,
                                                  g_Constants->GetGPUVirtualAddress() + g_FrameIndex * kConstantStride);
    if (NrdDenoiser::IsCompiled())
    {
        commandList->SetComputeRootDescriptorTable(5, Gpu(kGuideUavStart + g_FrameIndex * 5));
        commandList->SetComputeRootDescriptorTable(6, RenderTargets::GetGBufferSrvHandle(GBufferType::VELOCITY));
        commandList->SetComputeRootDescriptorTable(7, RenderTargets::GetGBufferSrvHandle(GBufferType::MATERIAL));
    }
    {
        RenderProfiler::ScopedEvent traceProfile("DXR Shadow / AO Trace", commandList);
        // This trace records before g_Active is published. Its resource scope belongs to
        // the current accepted alpha instances, not to the later pixel-shader glass pass.
        const auto trace = [&] { commandList->Dispatch((frame.Width + 7) / 8, (frame.Height + 7) / 8, 1); };
        if (materialShadows && !frame.BinaryShadowAlphaSlots.empty())
        {
            GeometryReadBatch reads(commandList);
            PrepareBinaryShadowInputs(reads, frame);
            reads.Begin();
            trace();
        } // Restores source states before NRD or any subsequent graphics consumer.
        else
        {
            trace();
        }
    }
    if (NrdDenoiser::IsCompiled())
    {
        RenderProfiler::ScopedEvent denoiseProfile("DXR Shadow / AO Denoise and Compose", commandList);
        constexpr auto kComputeRead = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        {
            D3D12_RESOURCE_BARRIER postTraceBarriers[7]{};
            UINT postTraceCount = 0;
            for (auto& guide : frame.Guides)
            {
                postTraceBarriers[postTraceCount++] = CD3DX12_RESOURCE_BARRIER::Transition(
                    guide.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, kComputeRead);
            }
            postTraceBarriers[postTraceCount++] = CD3DX12_RESOURCE_BARRIER::Transition(
                frame.AmbientGuide.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, kComputeRead);
            if (velocity)
            {
                postTraceBarriers[postTraceCount++] = CD3DX12_RESOURCE_BARRIER::Transition(
                    velocity, kComputeRead, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            }
            if (material)
            {
                postTraceBarriers[postTraceCount++] = CD3DX12_RESOURCE_BARRIER::Transition(
                    material, kComputeRead, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            }
            commandList->ResourceBarrier(postTraceCount, postTraceBarriers);
        }
        // Use only successful outputs from this frame, never a previous frame's denoised textures.
        ID3D12Resource* shadowOutput = nullptr;
        ID3D12Resource* ambientOutput = nullptr;
        const bool denoise = g_Settings.Denoise && UsesRaytracedShadows() && g_SunDirection.w > 0.5f;
        if (denoise &&
            g_NrdSun->Execute(commandList,
                              {{frame.Guides[0].Get(), kComputeRead},
                               {frame.Guides[1].Get(), kComputeRead},
                               {frame.Guides[2].Get(), kComputeRead},
                               {frame.Guides[3].Get(), kComputeRead}},
                              sunFrame, kComputeRead))
        {
            g_NrdDispatchCount = g_NrdSun->GetDispatchCount();
            g_ShadowHistoryValid = true;
            g_PreviousShadowDistances = constants.Distances;
            shadowOutput = g_NrdSun->GetOutput();
            if (g_Serial == 1)
            {
                WriteGraphicsLog("NRD: SIGMA GPU dispatches=%u\n", g_NrdDispatchCount);
            }
        }
        if (g_Settings.Denoise && UsesRaytracedAmbientOcclusion() &&
            g_NrdAmbient->Execute(commandList,
                                  {{frame.Guides[0].Get(), kComputeRead},
                                   {frame.Guides[1].Get(), kComputeRead},
                                   {frame.Guides[2].Get(), kComputeRead},
                                   {frame.AmbientGuide.Get(), kComputeRead}},
                                  ambientFrame, kComputeRead))
        {
            g_AmbientDispatchCount = g_NrdAmbient->GetDispatchCount();
            g_AmbientHistoryValid = true;
            g_NrdDispatchCount += g_AmbientDispatchCount;
            ambientOutput = g_NrdAmbient->GetOutput();
        }

        // NRD sets its own heap and root signature. Restore the engine heap even on failure.
        commandList->SetDescriptorHeaps(1, heaps);
        if (shadowOutput || ambientOutput)
        {
            RenderProfiler::ScopedEvent composeProfile("DXR Shadow / AO Compose", commandList);
            commandList->SetComputeRootSignature(g_RootSignature.Get());
            // NRD restores each external guide to kComputeRead; the trace still binds actual depth at t1.
            commandList->SetComputeRootDescriptorTable(1, composeFromViewZ ? Gpu(kComposeViewZSrvStart + g_FrameIndex)
                                                                          : depthSrv);
            commandList->SetComputeRootDescriptorTable(3, Gpu(kUavStart + g_FrameIndex));
            commandList->SetComputeRootConstantBufferView(4, g_Constants->GetGPUVirtualAddress() +
                                                                 g_FrameIndex * kConstantStride);
            const auto bindOutput = [&](ID3D12Resource* output, DXGI_FORMAT format, UINT slot, UINT rootIndex) {
                if (!output)
                {
                    return;
                }
                D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
                srv.Format = format;
                srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
                srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
                srv.Texture2D.MipLevels = 1;
                g_Device->CreateShaderResourceView(output, &srv, Cpu(slot));
                commandList->SetComputeRootDescriptorTable(rootIndex, Gpu(slot));
            };
            bindOutput(shadowOutput, DXGI_FORMAT_R8_UNORM, kNrdShadowSrvStart + g_FrameIndex, 8);
            bindOutput(ambientOutput, DXGI_FORMAT_R16_UNORM, kNrdAmbientSrvStart + g_FrameIndex, 9);
            // frame.Result は Trace から UNORDERED_ACCESS のまま保持している。合成前に書き込み完了を保証する。
            const auto resultUavBarrier = CD3DX12_RESOURCE_BARRIER::UAV(frame.Result.Get());
            commandList->ResourceBarrier(1, &resultUavBarrier);
            const auto compose = [&](ID3D12PipelineState* pipeline) {
                commandList->SetPipelineState(pipeline);
                commandList->Dispatch((frame.Width + 7) / 8, (frame.Height + 7) / 8, 1);
            };
            if (shadowOutput && ambientOutput && g_ComposeVisibility)
            {
                compose(g_ComposeVisibility.Get());
            }
            else
            {
                if (shadowOutput)
                {
                    compose(g_ComposeShadow.Get());
                }
                if (ambientOutput)
                {
                    if (shadowOutput)
                    {
                        // Legacy two-pass fallback: AO reads the shadow written by the first pass.
                        const auto barrier = CD3DX12_RESOURCE_BARRIER::UAV(frame.Result.Get());
                        commandList->ResourceBarrier(1, &barrier);
                    }
                    compose(g_ComposeAmbient.Get());
                }
            }
        }
    }
    {
        const D3D12_RESOURCE_BARRIER exitBarriers[3] = {
            CD3DX12_RESOURCE_BARRIER::Transition(frame.Result.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                                 D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE),
            CD3DX12_RESOURCE_BARRIER::Transition(depth, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                                                 D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE),
            CD3DX12_RESOURCE_BARRIER::Transition(normal, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                                                 D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE)};
        commandList->ResourceBarrier(_countof(exitBarriers), exitBarriers);
    }
    g_Active = true;
    updateLighting(true);
    if (RadianceRequested())
    {
        RenderProfiler::ScopedEvent reflectionProfile("DXR Radiance (Reflections / GI)", commandList);
        const bool radianceReady = RayReflections::Execute(commandList, frame.TopLevel.Get(), frame.SceneGeometry,
                                                           nrdFrame, frame.Guides, g_Settings.Denoise);
        g_ReflectionsActive = radianceReady && ReflectionsRequested() &&
                              RayReflections::GetReflectionSamplingLayout().ResultReady;
        g_GiActive = radianceReady && RendererSettings::GetRealtimeGiEnabled() && RayReflections::IsGiActive();
    }
    if (g_ReflectionsActive || g_GiActive)
    {
        g_NrdDispatchCount += RayReflections::GetDenoiserDispatchCount();
    }
    // カメラと動きの履歴はシーンに属し、有効なデノイズ信号の種類には依存しない。
    g_PreviousNrdFrame = nrdFrame;
    g_PreviousTemporalState = temporalState;
    g_NrdHistoryValid = true;
    g_GuideSerial = g_Serial;
    if (g_Serial == 1)
    {
        WriteGraphicsLog("DXR: first dispatch, instances=%u extent=%ux%u\n", g_InstanceCount, frame.Width,
                         frame.Height);
    }
}

bool Raytracing::IsAvailable()
{
    return g_Pipeline != nullptr;
}

bool Raytracing::IsMegaGeometrySupported()
{
    return g_ClusterApi.Execute != nullptr || UseStandardClusters();
}

bool Raytracing::ReflectionsRequested()
{
    return g_Settings.Enabled && g_Settings.Reflections;
}

bool Raytracing::RadianceRequested()
{
    return ReflectionsRequested() || RendererSettings::GetRealtimeGiEnabled();
}

bool Raytracing::UsesRaytracedShadows()
{
    return IsAvailable() && g_Settings.Enabled && g_Settings.RenderMode == Mode::Full && g_Settings.Shadows;
}

bool Raytracing::NeedsRasterShadowMaps()
{
    // マテリアル対応の影レイが無効なとき、DXR の影レイはアルファマスクと透過率を評価しないので補助マップを使う。
    // 有効なときも、TLAS に入らないキャスター（3D スプライト）は補助マップに残る（TransmittanceShadows が数える）。
    return !UsesRaytracedShadows() || TransmittanceShadows::HasRasterShadowCasters();
}

bool Raytracing::UsesMaterialRayShadows()
{
    // 影レイがマテリアルを読む表はディファードライティング / フォワード半透明 / DXR の影パスにだけバインドされる。
    // フォワード描画の不透明パスは表を読めないので、従来どおりシャドウマップの補助マップを使う。
    return UsesRaytracedShadows() && RenderConfiguration::GetRenderMode() == RenderMode::DEFERRED;
}

void Raytracing::BindShadowMaterials(ID3D12GraphicsCommandList* commands, UINT rootIndex)
{
    if (commands && g_Heap)
    {
        commands->SetGraphicsRootDescriptorTable(rootIndex,
                                                 Gpu(GlassTableIndex(GraphicsDevice::GetFrameIndex() % kFrameCount)));
    }
}

bool Raytracing::UsesRaytracedAmbientOcclusion()
{
    return IsAvailable() && g_Settings.Enabled && g_Settings.RenderMode == Mode::Full && g_Settings.AmbientOcclusion;
}

bool Raytracing::IsActive()
{
    return g_Active;
}

const char* Raytracing::GetStatus()
{
    return g_Status;
}

Raytracing::Settings& Raytracing::GetSettings()
{
    return g_Settings;
}

namespace
{
    int NeuralSamplingOverride(const wchar_t* name)
    {
        wchar_t value[2]{};
        if (GetEnvironmentVariableW(name, value, _countof(value)) == 1 &&
            (value[0] == L'0' || value[0] == L'1'))
        {
            return value[0] - L'0';
        }
        return -1;
    }
}

bool Raytracing::NeuralRaySamplingEnabled()
{
    static const int override = NeuralSamplingOverride(L"DX12_NEURAL_RAY_SAMPLING");
    return override < 0 ? g_Settings.NeuralRaySampling : override != 0;
}

bool Raytracing::NeuralGiVisibilityEnabled()
{
    static const int override = NeuralSamplingOverride(L"DX12_NEURAL_GI_VISIBILITY");
    return override < 0 ? g_Settings.NeuralGiVisibility : override != 0;
}

D3D12_GPU_DESCRIPTOR_HANDLE Raytracing::GetResultSrv()
{
    return Gpu(g_Active ? kSrvStart + g_FrameIndex : kFallbackSrv);
}

XMFLOAT4 Raytracing::GetSunDirection()
{
    return g_SunDirection;
}

Raytracing::BlasStatistics Raytracing::GetBlasStatistics()
{
    return g_BlasStats;
}

UINT Raytracing::GetInstanceCount()
{
    return g_InstanceCount;
}

UINT Raytracing::GetDenoiserDispatchCount()
{
    return g_NrdDispatchCount;
}

bool Raytracing::GetNrdGuides(ID3D12Resource* guides[3], NrdFrame& frame, uint64_t& serial)
{
    if (!guides || !g_Active || !NrdDenoiser::IsCompiled() || g_GuideSerial == 0)
    {
        return false;
    }
    for (UINT index = 0; index < 3; ++index)
    {
        if (!g_SharedGuides[index])
        {
            return false;
        }
        guides[index] = g_SharedGuides[index].Get();
    }
    frame = g_PreviousNrdFrame;
    serial = g_GuideSerial;
    return true;
}

D3D12_GPU_VIRTUAL_ADDRESS Raytracing::GetSceneAddress()
{
    const auto& frame = g_Frames[g_FrameIndex];
    return g_Active && frame.TopLevel ? frame.TopLevel->GetGPUVirtualAddress() : 0;
}

UINT Raytracing::GetAmbientDenoiserDispatchCount()
{
    return g_AmbientDispatchCount;
}

bool Raytracing::AreReflectionsActive()
{
    return g_ReflectionsActive;
}

D3D12_GPU_DESCRIPTOR_HANDLE Raytracing::GetReflectionSrv()
{
    return g_ReflectionsActive ? RayReflections::GetResultSrv(g_FrameIndex) : GetResultSrv();
}

D3D12_GPU_VIRTUAL_ADDRESS Raytracing::GetLightingConstantsAddress(UINT frameIndex)
{
    return g_LightingConstants
               ? g_LightingConstants->GetGPUVirtualAddress() + (frameIndex % kFrameCount) * kLightingStride
               : 0;
}

void Raytracing::BeginLightList()
{
    g_LightShadowFlags = {};
}

void Raytracing::SetLightShadowFlag(UINT index, bool castShadow)
{
    if (index < g_LightShadowFlags.size())
    {
        g_LightShadowFlags[index].x = static_cast<UINT>(castShadow);
    }
}

void Raytracing::BindGlass(ID3D12GraphicsCommandList* commands)
{
    if (commands && g_Heap)
    {
        commands->SetGraphicsRootDescriptorTable(36,
                                                 Gpu(GlassTableIndex(GraphicsDevice::GetFrameIndex() % kFrameCount)));
    }
}

static bool BeginSurfaceTableRead(ID3D12GraphicsCommandList* commands, bool deferredShadowsOnly)
{
    auto& frame = g_Frames[GraphicsDevice::GetFrameIndex() % kFrameCount];
    if (!commands || !g_Active || !frame.GlassReady || frame.GlassReading ||
        (deferredShadowsOnly && frame.BinaryShadowAlphaSlots.empty() && frame.TransmissionShadowSlots.empty()))
    {
        return false;
    }
    frame.GlassRestore.clear();
    frame.GlassSkinnedVertices.clear();
    static vector<D3D12_RESOURCE_BARRIER> before;
    static vector<pair<ID3D12Resource*, D3D12_RESOURCE_STATES>> resources;
    before.clear();
    resources.clear();
    const auto shaderRead = deferredShadowsOnly ? D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE
        : static_cast<D3D12_RESOURCE_STATES>(D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE |
                                              D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    const auto add = [&](const RaytracingGeometry& g, bool vertex, bool index) {
        if (vertex && g.Vertices && (g.VertexState & shaderRead) != shaderRead)
        {
            resources.emplace_back(g.Vertices.Get(), g.VertexState);
        }
        if (index && g.Indices && (g.IndexState & shaderRead) != shaderRead)
        {
            resources.emplace_back(g.Indices.Get(), g.IndexState);
        }
    };
    if (deferredShadowsOnly)
    {
        resources.reserve((frame.BinaryShadowAlphaSlots.size() + frame.TransmissionShadowSlots.size()) * 2);
        const auto collect = [&](const auto& slots, bool transmission) {
            for (const auto& [slot, clustered] : slots)
            {
                const auto& g = frame.SceneGeometry[slot];
                const auto stride = g.VertexView.StrideInBytes;
                const bool readsUv = stride >= 32 && (g.ShadowTexture || g.Texture);
                const bool readsVertex = readsUv || (transmission && stride >= 24);
                // Deferred shading only uses the ray table for material shadows. Both normal base maps
                // and live opacity replacements are already pixel-readable.
                add(g, readsVertex, readsVertex || clustered);
            }
        };
        collect(frame.BinaryShadowAlphaSlots, false);
        collect(frame.TransmissionShadowSlots, true);
    }
    else
    {
        // Transparent surfaces may trace arbitrary secondary hits, not just shadow casters.
        resources.reserve(frame.SceneGeometry.size() * 2);
        for (const auto& g : frame.SceneGeometry)
        {
            add(g, true, true);
        }
    }
    std::sort(resources.begin(), resources.end(), [](const auto& a, const auto& b) {
        return a.first < b.first;
    });
    ID3D12Resource* previousResource = nullptr;
    for (const auto& [resource, originalState] : resources)
    {
        if (resource == previousResource)
        {
            continue;
        }
        previousResource = resource;
        auto readState = static_cast<D3D12_RESOURCE_STATES>(originalState | shaderRead);
        if (originalState == D3D12_RESOURCE_STATE_UNORDERED_ACCESS)
        {
            // UAV 書き込みとシェーダー読み取りは同時にできない。このパスが終わるまで、スキニング済み頂点を
            // ラスタライズとガラスの両方から読み取れる状態に保つ。
            readState = static_cast<D3D12_RESOURCE_STATES>(D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER | shaderRead);
            frame.GlassSkinnedVertices.insert(resource);
        }
        before.push_back(CD3DX12_RESOURCE_BARRIER::Transition(resource, originalState, readState));
        frame.GlassRestore.push_back(CD3DX12_RESOURCE_BARRIER::Transition(resource, readState, originalState));
    }
    if (!before.empty())
    {
        commands->ResourceBarrier(static_cast<UINT>(before.size()), before.data());
    }
    frame.GlassReading = true;
    return true;
}

void Raytracing::BeginGlassRead(ID3D12GraphicsCommandList* commands)
{
    BeginSurfaceTableRead(commands, false);
}

bool Raytracing::BeginDeferredShadowRead(ID3D12GraphicsCommandList* commands)
{
    return BeginSurfaceTableRead(commands, true);
}

bool Raytracing::IsReadingSkinnedVerticesForGlass(ID3D12Resource* resource)
{
    const auto& frame = g_Frames[GraphicsDevice::GetFrameIndex() % kFrameCount];
    return frame.GlassReading && frame.GlassSkinnedVertices.contains(resource);
}

void Raytracing::EndGlassRead(ID3D12GraphicsCommandList* commands)
{
    auto& frame = g_Frames[GraphicsDevice::GetFrameIndex() % kFrameCount];
    if (!commands || !frame.GlassReading)
    {
        return;
    }
    if (!frame.GlassRestore.empty())
    {
        commands->ResourceBarrier(static_cast<UINT>(frame.GlassRestore.size()), frame.GlassRestore.data());
    }
    frame.GlassRestore.clear();
    frame.GlassSkinnedVertices.clear();
    frame.GlassReading = false;
}

void Raytracing::BindLighting(ID3D12GraphicsCommandList* commands, UINT sceneIndex, UINT constantsIndex)
{
    if (!commands || !g_LightingConstants)
    {
        return;
    }
    const UINT slot = GraphicsDevice::GetFrameIndex() % kFrameCount;
    commands->SetGraphicsRootShaderResourceView(
        sceneIndex, g_Frames[slot].TopLevel ? g_Frames[slot].TopLevel->GetGPUVirtualAddress() : 0);
    commands->SetGraphicsRootConstantBufferView(constantsIndex,
                                                g_LightingConstants->GetGPUVirtualAddress() + slot * kLightingStride);
}

ID3D12Resource* Raytracing::GetResultResource()
{
    if (!g_Active)
    {
        return nullptr;
    }
    return g_Frames[g_FrameIndex].Result.Get();
}

bool Raytracing::IsGiActive()
{
    return g_GiActive;
}

D3D12_GPU_DESCRIPTOR_HANDLE Raytracing::GetGiSrv()
{
    return RayReflections::GetGiSrv(g_FrameIndex);
}


