#include "pch.h"
#include "persistentpsocache.h"
#include "virtualgeometrymeshnodes.h"
#include "graphicsdevice.h"
#include "graphicslog.h"
#include "renderprofiler.h"
#include "meshnodes/meshnodecompiler.h"
#include <imgui.h>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <memory>
#include <mutex>
#include <unordered_map>

namespace VirtualGeometryMeshNodes
{
    namespace
    {
        constexpr wchar_t kShaderPath[] = L"shader/hlsl/VirtualGeometryMeshNodes.hlsl";
        constexpr wchar_t kGraphName[] = L"VirtualGeometryRaster";
        constexpr wchar_t kLaunchNode[] = L"VGLaunch"; // エントリー（固定グリッド。GPU 入力を受ける）
        constexpr wchar_t kClassifyNode[] = L"VGClassify";
        constexpr wchar_t kRasterExport[] = L"VGRasterNode";
        constexpr wchar_t kRasterNode[] = L"VGRaster";
        constexpr wchar_t kPixelEntry[] = L"main"; // VirtualGeometryOpaquePS / MeshletVelocityPS / 専用 PS の入口
        constexpr wchar_t kMeshletShaderPath[] = L"shader/hlsl/MeshletMeshNodes.hlsl";
        constexpr wchar_t kGpuDrivenShaderPath[] = L"shader/hlsl/GPUDrivenMeshNodes.hlsl";
        constexpr wchar_t kTerrainShaderPath[] = L"shader/hlsl/TerrainMeshNodes.hlsl";
        constexpr uint32_t kVariantCount = static_cast<uint32_t>(Variant::Count);

        bool IsMeshlet(Variant variant)
        {
            return variant == Variant::MeshletOpaque || variant == Variant::MeshletVelocity;
        }

        bool IsGpuDriven(Variant variant)
        {
            return variant == Variant::GpuDrivenOpaque || variant == Variant::GpuDrivenVelocity ||
                   variant == Variant::GpuDrivenVisibility || variant == Variant::GpuDrivenOccluder;
        }

        bool IsTerrain(Variant variant)
        {
            return variant == Variant::TerrainGeometry || variant == Variant::TerrainVisibility;
        }

        // CPU 入力レコードが {チャンク, 可視リストの容量（地形はメッシュレット数）} の経路
        bool UsesCapacityRecord(Variant variant)
        {
            return IsMeshlet(variant) || IsGpuDriven(variant) || IsTerrain(variant);
        }

        bool IsVelocity(Variant variant)
        {
            return variant == Variant::Velocity || variant == Variant::MeshletVelocity ||
                   variant == Variant::GpuDrivenVelocity;
        }

        struct SlotSource
        {
            uint32_t Material = 0;
            ComPtr<ID3DBlob> Pixel;
        };

        struct Graph
        {
            ComPtr<ID3D12StateObject> StateObject;
            D3D12_PROGRAM_IDENTIFIER Program{};
            UINT Entrypoint = UINT_MAX;
            ComPtr<ID3D12Resource> Backing;
            UINT64 BackingBytes = 0;
            bool DispatchedOnce = false;
            std::vector<uint32_t> Materials;      // 区画 1.. のマテリアル（組み込めたもの）
            std::vector<ID3DBlob*> RequestedKey;  // 依頼した組（マテリアルと PS の対応）の識別
            std::vector<uint32_t> RequestedMaterials;
        };

        struct BuildInput
        {
            PipelineDesc Desc;
            std::wstring PixelEntry;
            ComPtr<ID3DBlob> Generic;
            ComPtr<ID3D12Device5> Device;
            DXGI_FORMAT VisibilityFormat = DXGI_FORMAT_UNKNOWN;
            bool ClusteredRayQuery = false;
        };

        struct BuildResult
        {
            std::shared_ptr<Graph> Value;
            std::string Note, Error;
            double Milliseconds = 0.0;
        };

        struct CompileResult
        {
            ComPtr<IDxcBlob> SlotLibrary;    // 専用区画の表を埋め込んだ版（区画があるときだけ）
            ComPtr<IDxcBlob> GenericLibrary; // 汎用 1 区画の版
            std::string Error;
        };

        struct Pending
        {
            std::future<BuildResult> Future;
            bool Stale = false;
            std::vector<ID3DBlob*> Key;
            std::vector<uint32_t> Materials;
        };

        struct Retired
        {
            UINT64 Fence = 0;
            std::shared_ptr<Graph> Value;
        };

        struct PixelEntry
        {
            ComPtr<ID3D12PipelineState> Pipeline; // 生かしておく（アドレスの再利用で別の PS を引かないため）
            ComPtr<ID3DBlob> Pixel;
        };

        struct State
        {
            Settings Options;
            Statistics Stats;
            bool Configured = false;
            bool MeshletConfigured = false;
            ComPtr<ID3D12RootSignature> GpuDrivenRoot;
            ComPtr<ID3DBlob> GpuDrivenPixel, GpuDrivenVelocityPixel, GpuDrivenVisibilityPixel, GpuDrivenOccluderPixel;
            DXGI_FORMAT GpuDrivenVisibilityFormat = DXGI_FORMAT_UNKNOWN;
            bool TerrainConfigured = false;
            TerrainDesc Terrain;
            bool EnvironmentApplied = false;
            PipelineDesc Desc;
            std::array<std::shared_ptr<Graph>, kVariantCount> Graphs;
            std::array<Pending, kVariantCount> Builds;
            std::array<bool, kVariantCount> Failed{};
            std::vector<Retired> RetiredGraphs;
            uint64_t FrameCounter = 0;
            std::vector<ID3DBlob*> DesiredKey; // 前フレームに望んだ専用 PS の組（作り直しの待ち合わせ用）
            uint32_t StableFrames = 0;
            std::vector<ID3DBlob*> MeshletDesiredKey; // メッシュレット経路の同じ待ち合わせ
            uint32_t MeshletStableFrames = 0;
            std::vector<ID3DBlob*> GpuDrivenDesiredKey; // GPU 駆動 Opaque の同じ待ち合わせ
            uint32_t GpuDrivenStableFrames = 0;
            std::vector<uint32_t> EmptyMaterials;
            std::string CrashNote; // 前回の異常終了で自動的に無効にしたとき
        };

        State& Data()
        {
            static State state;
            return state;
        }

        std::mutex g_PixelMutex;
        std::unordered_map<ID3D12PipelineState*, PixelEntry> g_Pixels;

        uint32_t Index(Variant variant)
        {
            return static_cast<uint32_t>(variant);
        }

        // ---------------------------------------------------------------- 異常終了の検出
        // CreateStateObject の前に印のファイルを書き、戻ったら消す。印が残っていれば前回はその中で落ちている
        std::filesystem::path CreationMarkerPath()
        {
            return std::filesystem::path("Data/Cache/MeshNodes") / "vg_create.marker";
        }

        // DispatchGraph の実行中に GPU がハングした（GraphicsDevice::CheckDeviceHealth が DRED を見て書く）。
        // 作成時の印と違い、UI で有効に戻すまで残す（毎回ハング → 起動不能を防ぐ）
        std::filesystem::path HangMarkerPath()
        {
            return std::filesystem::path("Data/Cache/MeshNodes") / "vg_hang.marker";
        }

        struct CreationGuard
        {
            CreationGuard()
            {
                std::error_code error;
                std::filesystem::create_directories(CreationMarkerPath().parent_path(), error);
                std::ofstream(CreationMarkerPath(), std::ios::trunc) << "VirtualGeometryMeshNodes CreateStateObject\n";
            }
            void Complete()
            {
                std::error_code error;
                std::filesystem::remove(CreationMarkerPath(), error);
            }
        };

        // Serialize driver builds and the crash marker without blocking the render thread.
        std::mutex g_GraphCreationMutex;
        HRESULT CreateGraph(Variant variant, IDxcBlob* library, const std::vector<ID3DBlob*>& pixels, bool renamePixels,
                            const BuildInput& input, Graph& graph, std::string& error)
        {
            const auto& desc = input.Desc;
            auto* device = input.Device.Get();
            if (!device)
            {
                error = "ID3D12Device5 を取得できません";
                return E_NOINTERFACE;
            }
            const uint32_t slots = static_cast<uint32_t>(pixels.size());

            // 固定機能（すべての区画で共通）
            // RT Clusters 有効時は、SM 6.9 未満のピクセルシェーダーの RayQuery にクラスター化ジオメトリを許可する。
            const D3D12_STATE_OBJECT_CONFIG config{
                D3D12_STATE_OBJECT_FLAG_WORK_GRAPHS_USE_GRAPHICS_STATE_FOR_GLOBAL_ROOT_SIGNATURE |
                (input.ClusteredRayQuery
                 ? D3D12_STATE_OBJECT_FLAG_RAYQUERY_ALLOW_CLUSTERED_GEOMETRY_ON_PRE_SM69_SHADERS
                 : D3D12_STATE_OBJECT_FLAG_NONE)};
            const D3D12_GLOBAL_ROOT_SIGNATURE globalRoot{desc.Root.Get()};
            const D3D12_DXIL_LIBRARY_DESC nodeLibrary{{library->GetBufferPointer(), library->GetBufferSize()}, 0, nullptr};
            const D3D12_PRIMITIVE_TOPOLOGY_TYPE topology = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
            D3D12_RT_FORMAT_ARRAY targets = IsVelocity(variant) ? desc.VelocityTargets : desc.Targets;
            if (variant == Variant::GpuDrivenVisibility)
            {
                // ビジビリティバッファ：レンダーターゲットは 1 つ（VISIBILITY）
                targets = {};
                targets.NumRenderTargets = 1;
                targets.RTFormats[0] = input.VisibilityFormat;
            }
            const DXGI_FORMAT depthFormat = desc.DepthFormat;
            D3D12_RASTERIZER_DESC rasterizer = desc.Rasterizer;
            if (variant == Variant::GpuDrivenOccluder)
            {
                // 深度専用：カラーターゲットなし。遮蔽物は背面を除外する（従来の OccluderPSO と同じ）
                targets = {};
                rasterizer.CullMode = D3D12_CULL_MODE_BACK;
            }
            const D3D12_BLEND_DESC blend = variant == Variant::Overdraw ? desc.OverdrawBlend : desc.Blend;
            const D3D12_DEPTH_STENCIL_DESC depth = IsVelocity(variant)           ? desc.VelocityDepth
                                                   : variant == Variant::Overdraw ? desc.OverdrawDepth
                                                                                  : desc.Depth;
            const DXGI_SAMPLE_DESC sample = desc.Sample;
            const UINT sampleMask = desc.SampleMask;

            // 配列の要素アドレスを参照するため、先に大きさを確定させて確保する（再確保させない）
            const size_t sharedCount = 11;
            std::vector<D3D12_STATE_SUBOBJECT> subobjects(sharedCount + size_t(slots) * 2 + 1);
            subobjects[0] = {D3D12_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG, &config};
            subobjects[1] = {D3D12_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY, &nodeLibrary};
            subobjects[2] = {D3D12_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE, &globalRoot};
            subobjects[3] = {D3D12_STATE_SUBOBJECT_TYPE_PRIMITIVE_TOPOLOGY, &topology};
            subobjects[4] = {D3D12_STATE_SUBOBJECT_TYPE_RENDER_TARGET_FORMATS, &targets};
            subobjects[5] = {D3D12_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL_FORMAT, &depthFormat};
            subobjects[6] = {D3D12_STATE_SUBOBJECT_TYPE_RASTERIZER, &rasterizer};
            subobjects[7] = {D3D12_STATE_SUBOBJECT_TYPE_BLEND, &blend};
            subobjects[8] = {D3D12_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL, &depth};
            subobjects[9] = {D3D12_STATE_SUBOBJECT_TYPE_SAMPLE_DESC, &sample};
            subobjects[10] = {D3D12_STATE_SUBOBJECT_TYPE_SAMPLE_MASK, &sampleMask};
            const std::array<const D3D12_STATE_SUBOBJECT*, 8> programState = {
                &subobjects[3], &subobjects[4], &subobjects[5], &subobjects[6],
                &subobjects[7], &subobjects[8], &subobjects[9], &subobjects[10]};

            // 区画が汎用 1 つだけのときは、動作実績のある mesh node デモ（MeshNodeRenderer）と同じ構成にする：
            //  ピクセルシェーダーは入口名（main）のまま、ノードは INCLUDE_ALL_AVAILABLE_NODES で自動登録（上書き・明示ノードなし）。
            //  改名・mesh launch の上書き・明示ノードは、専用区画（実験的・既定は無効）のときだけ使う。
            //  なお CreateStateObject 中のデバイス削除の原因は、計算ノードの大きな NodeMaxDispatchGrid だった
            //  （VirtualGeometryMeshNodes.hlsl の VG_CHUNK_CLUSTERS を参照）
            const bool simple = slots == 1;
            if (simple)
            {
                renamePixels = false;
            }
            // 区画ごと：ピクセルシェーダー（入口 main を VGPixel_k へ改名）と、mesh node + PS の汎用プログラム
            std::vector<std::wstring> pixelNames(slots), programNames(slots);
            std::vector<D3D12_EXPORT_DESC> pixelExports(slots);
            std::vector<D3D12_DXIL_LIBRARY_DESC> pixelLibraries(slots);
            std::vector<std::array<LPCWSTR, 2>> programExports(slots);
            std::vector<D3D12_GENERIC_PROGRAM_DESC> programs(slots);
            std::vector<D3D12_NODE_ID> nodeIds(slots);
            std::vector<D3D12_MESH_LAUNCH_OVERRIDES> overrides(slots);
            std::vector<D3D12_NODE> nodes(size_t(slots) + 2);
            for (uint32_t slot = 0; slot < slots; ++slot)
            {
                pixelNames[slot] = renamePixels ? L"VGPixel_" + std::to_wstring(slot) : std::wstring(desc.PixelEntry);
                programNames[slot] = L"VGRasterProgram_" + std::to_wstring(slot);
                pixelExports[slot] = {pixelNames[slot].c_str(), renamePixels ? desc.PixelEntry : nullptr,
                                      D3D12_EXPORT_FLAG_NONE};
                pixelLibraries[slot] = {{pixels[slot]->GetBufferPointer(), pixels[slot]->GetBufferSize()},
                                        1,
                                        &pixelExports[slot]};
                subobjects[sharedCount + slot * 2] = {D3D12_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY, &pixelLibraries[slot]};
                programExports[slot] = {kRasterExport, pixelNames[slot].c_str()};
                programs[slot].ProgramName = programNames[slot].c_str();
                programs[slot].NumExports = static_cast<UINT>(programExports[slot].size());
                programs[slot].pExports = programExports[slot].data();
                programs[slot].NumSubobjects = static_cast<UINT>(programState.size());
                programs[slot].ppSubobjects = programState.data();
                subobjects[sharedCount + slot * 2 + 1] = {D3D12_STATE_SUBOBJECT_TYPE_GENERIC_PROGRAM, &programs[slot]};
                // 同じ mesh node（VGRasterNode）を、区画ごとに VGRaster[slot] として登録する
                nodeIds[slot] = {kRasterNode, slot};
                overrides[slot] = {};
                overrides[slot].pNewName = &nodeIds[slot];
                nodes[slot + 2].NodeType = D3D12_NODE_TYPE_PROGRAM;
                nodes[slot + 2].Program.Program = programNames[slot].c_str();
                nodes[slot + 2].Program.OverridesType = D3D12_PROGRAM_NODE_OVERRIDES_TYPE_MESH_LAUNCH;
                nodes[slot + 2].Program.pMeshLaunchOverrides = &overrides[slot];
            }
            nodes[0].NodeType = D3D12_NODE_TYPE_SHADER;
            nodes[0].Shader.Shader = kLaunchNode;
            nodes[0].Shader.OverridesType = D3D12_NODE_OVERRIDES_TYPE_NONE;
            nodes[1].NodeType = D3D12_NODE_TYPE_SHADER;
            nodes[1].Shader.Shader = kClassifyNode;
            nodes[1].Shader.OverridesType = D3D12_NODE_OVERRIDES_TYPE_NONE;
            const D3D12_NODE_ID entrypoint{kLaunchNode, 0};
            D3D12_WORK_GRAPH_DESC workGraph{};
            workGraph.ProgramName = kGraphName;
            if (simple)
            {
                // デモと同じ：ライブラリのノードと汎用プログラムを自動で登録する
                workGraph.Flags = D3D12_WORK_GRAPH_FLAG_INCLUDE_ALL_AVAILABLE_NODES;
            }
            else
            {
                // 区画は明示した program node だけにする（VGRasterNode 単体を自動で足すと VGRaster[0] が重複する）
                workGraph.Flags = D3D12_WORK_GRAPH_FLAG_NONE;
                workGraph.NumEntrypoints = 1;
                workGraph.pEntrypoints = &entrypoint;
                workGraph.NumExplicitlyDefinedNodes = static_cast<UINT>(nodes.size());
                workGraph.pExplicitlyDefinedNodes = nodes.data();
            }
            subobjects.back() = {D3D12_STATE_SUBOBJECT_TYPE_WORK_GRAPH, &workGraph};

            D3D12_STATE_OBJECT_DESC stateObject{};
            stateObject.Type = D3D12_STATE_OBJECT_TYPE_EXECUTABLE;
            stateObject.NumSubobjects = static_cast<UINT>(subobjects.size());
            stateObject.pSubobjects = subobjects.data();
            // 作成中に異常終了したら、次回の起動で mesh nodes を自動で無効にする（印のファイルが残る）
            CreationGuard guard;
            HRESULT result = device->CreateStateObject(&stateObject, IID_PPV_ARGS(&graph.StateObject));
            guard.Complete();
            if (FAILED(result))
            {
                char text[96];
                sprintf_s(text, "CreateStateObject が失敗しました（hr=0x%08X、区画 %u）", static_cast<unsigned>(result),
                          slots);
                error = text;
                return result;
            }

            ComPtr<ID3D12StateObjectProperties1> properties;
            ComPtr<ID3D12WorkGraphProperties1> graphProperties;
            if (FAILED(graph.StateObject.As(&properties)) || FAILED(graph.StateObject.As(&graphProperties)))
            {
                error = "ID3D12StateObjectProperties1 / ID3D12WorkGraphProperties1 を取得できません";
                return E_NOINTERFACE;
            }
            graph.Program = properties->GetProgramIdentifier(kGraphName);
            const UINT graphIndex = graphProperties->GetWorkGraphIndex(kGraphName);
            if (graphIndex == UINT_MAX)
            {
                error = "ワークグラフのインデックスを取得できません";
                return E_FAIL;
            }
            // mesh node を含むグラフは、メモリ要件の問い合わせ前に入力レコード数の上限を指定する（チャンク数）
            graphProperties->SetMaximumInputRecords(graphIndex, MaxChunks, 1);
            graph.Entrypoint = graphProperties->GetEntrypointIndex(graphIndex, entrypoint);
            if (graph.Entrypoint == UINT_MAX)
            {
                error = "エントリーポイント VGLaunch が見つかりません";
                return E_FAIL;
            }
            D3D12_WORK_GRAPH_MEMORY_REQUIREMENTS requirements{};
            graphProperties->GetWorkGraphMemoryRequirements(graphIndex, &requirements);
            // 最大量を確保すると、大量のクラスターでも途中でバッキングメモリ待ちになりにくい
            UINT64 size = (std::max)(requirements.MaxSizeInBytes, requirements.MinSizeInBytes);
            if (requirements.SizeGranularityInBytes > 1)
            {
                size = (size + requirements.SizeGranularityInBytes - 1) / requirements.SizeGranularityInBytes *
                       requirements.SizeGranularityInBytes;
            }
            graph.BackingBytes = size;
            if (size > 0)
            {
                const CD3DX12_HEAP_PROPERTIES heap(D3D12_HEAP_TYPE_DEFAULT);
                const CD3DX12_RESOURCE_DESC buffer =
                    CD3DX12_RESOURCE_DESC::Buffer(size, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
                if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer,
                                                           D3D12_RESOURCE_STATE_COMMON, nullptr,
                                                           IID_PPV_ARGS(&graph.Backing))))
                {
                    error = "バッキングメモリの作成に失敗しました";
                    return E_OUTOFMEMORY;
                }
                graph.Backing->SetName(L"Virtual Geometry Mesh Nodes Backing Memory");
            }
            return S_OK;
        }

        bool CompileLibrary(Variant variant, const PipelineDesc& desc, const std::vector<uint32_t>& materials, ComPtr<IDxcBlob>& library,
                            std::string& error)
        {
            std::vector<MeshNodeCompiler::Define> defines;
            if (variant == Variant::Velocity)
            {
                defines.push_back({L"VIRTUAL_GEOMETRY_VELOCITY", L"1"});
            }
            if (variant == Variant::MeshletVelocity)
            {
                defines.push_back({L"MESHLET_VELOCITY", L"1"});
            }
            if (variant == Variant::GpuDrivenVelocity)
            {
                defines.push_back({L"GD_VELOCITY", L"1"});
            }
            if (variant == Variant::GpuDrivenVisibility)
            {
                defines.push_back({L"GD_VISIBILITY", L"1"});
            }
            // 三角形を詰め直す mesh node（GPU 駆動・地形）は、固定機能が背面を捨てる PSO のときだけ
            // シェーダーでも先に背面を捨てる（CreateGraph の固定機能と同じ判定。表は時計回り）
            {
                const auto& rasterizer = desc.Rasterizer;
                const bool cullBack = (variant == Variant::GpuDrivenOccluder ||
                                       rasterizer.CullMode == D3D12_CULL_MODE_BACK) &&
                                      !rasterizer.FrontCounterClockwise;
                defines.push_back({L"MESH_NODE_CULL_BACK", cullBack ? L"1" : L"0"});
            }
            if (!materials.empty())
            {
                std::wstring table;
                for (size_t index = 0; index < materials.size(); ++index)
                {
                    table += (index ? L"," : L"") + std::to_wstring(materials[index]) + L"u";
                }
                defines.push_back({L"VG_SLOT_COUNT", std::to_wstring(materials.size())});
                defines.push_back({L"VG_SLOT_MATERIALS", table});
            }
            const wchar_t* path = IsMeshlet(variant)    ? kMeshletShaderPath
                                  : IsGpuDriven(variant) ? kGpuDrivenShaderPath
                                  : IsTerrain(variant)   ? kTerrainShaderPath
                                                         : kShaderPath;
            return MeshNodeCompiler::Compile(path, L"lib_6_9", nullptr, true, defines, library, error);
        }

        CompileResult Compile(Variant variant, const PipelineDesc& desc, const std::vector<uint32_t>& materials)
        {
            CompileResult output;
            if (!materials.empty() && !CompileLibrary(variant, desc, materials, output.SlotLibrary, output.Error))
            {
                // 専用区画の版が作れなくても、汎用の版で続ける
                WriteGraphicsLog("VG mesh nodes: slot library compile failed: %s\n", output.Error.c_str());
                output.SlotLibrary.Reset();
                output.Error.clear();
            }
            if (!CompileLibrary(variant, desc, {}, output.GenericLibrary, output.Error))
            {
                output.GenericLibrary.Reset();
            }
            return output;
        }

        // ---------------------------------------------------------------- メインスレッド
        void Retire(std::shared_ptr<Graph> graph)
        {
            if (graph)
            {
                Data().RetiredGraphs.push_back({GraphicsDevice::GetPendingSubmissionFence(), std::move(graph)});
            }
        }

        void ReleaseRetired()
        {
            auto& retired = Data().RetiredGraphs;
            const UINT64 completed = GraphicsDevice::GetCompletedFence();
            retired.erase(std::remove_if(retired.begin(), retired.end(),
                                         [completed](const Retired& item) { return item.Fence <= completed; }),
                          retired.end());
        }

        BuildInput CaptureInput(Variant variant)
        {
            BuildInput input;
            GraphicsDevice::GetDevice()->QueryInterface(IID_PPV_ARGS(&input.Device));
            input.ClusteredRayQuery = PersistentPsoCache::AllowsClusteredRayQuery();
            input.VisibilityFormat = Data().GpuDrivenVisibilityFormat;
            auto& desc = input.Desc;
            desc = Data().Desc;
            if (IsGpuDriven(variant))
            {
                desc.Root = Data().GpuDrivenRoot;
            }
            if (IsTerrain(variant))
            {
                // 地形は MeshShaderPipeline の AS/MS の PSO と同じ固定機能・ルートシグネチャ
                const auto& terrain = Data().Terrain;
                desc = {};
                desc.Root = terrain.Root;
                desc.Blend = terrain.Blend;
                desc.Rasterizer = terrain.Rasterizer;
                desc.Depth = terrain.Depth;
                desc.DepthFormat = terrain.DepthFormat;
                desc.Targets = variant == Variant::TerrainVisibility ? terrain.VisibilityTargets : terrain.GeometryTargets;
                desc.PixelEntry = variant == Variant::TerrainVisibility ? L"PSMain" : L"main";
            }
            ID3DBlob* generic = variant == Variant::TerrainGeometry     ? Data().Terrain.GeometryPixel.Get()
                                : variant == Variant::TerrainVisibility ? Data().Terrain.VisibilityPixel.Get()
                                : variant == Variant::GpuDrivenOpaque     ? Data().GpuDrivenPixel.Get()
                                : variant == Variant::GpuDrivenVelocity ? Data().GpuDrivenVelocityPixel.Get()
                                : variant == Variant::GpuDrivenVisibility ? Data().GpuDrivenVisibilityPixel.Get()
                                : variant == Variant::GpuDrivenOccluder   ? Data().GpuDrivenOccluderPixel.Get()
                                : variant == Variant::Velocity          ? desc.VelocityPixel.Get()
                                : variant == Variant::MeshletOpaque   ? desc.MeshletOpaquePixel.Get()
                                : variant == Variant::MeshletVelocity ? desc.MeshletVelocityPixel.Get()
                                : variant == Variant::OpaqueNoDepth   ? desc.OpaqueNoDepthPixel.Get()
                                                                      : desc.OpaquePixel.Get();
            input.Generic = generic;
            input.PixelEntry = desc.PixelEntry;
            return input;
        }

        std::shared_ptr<Graph> CreateFromCompiled(Variant variant, const CompileResult& compiled,
                                                  const BuildInput& input, const std::vector<SlotSource>& slots,
                                                  std::string& note, std::string& error)
        {
            auto* generic = input.Generic.Get();
            if (!input.Desc.Root || !generic)
            {
                error = "パイプラインの設定が登録されていません";
                return nullptr;
            }
            if (!slots.empty() && compiled.SlotLibrary)
            {
                std::vector<ID3DBlob*> pixels = {generic};
                std::vector<uint32_t> materials;
                for (const auto& slot : slots)
                {
                    pixels.push_back(slot.Pixel.Get());
                    materials.push_back(slot.Material);
                }
                auto graph = std::make_shared<Graph>();
                if (SUCCEEDED(CreateGraph(variant, compiled.SlotLibrary.Get(), pixels, true, input, *graph, error)))
                {
                    graph->Materials = std::move(materials);
                    return graph;
                }
                // 専用 PS の組み込みに失敗：汎用だけで作り直す（専用マテリアルも汎用 PS で正しく描ける）
                WriteGraphicsLog("VG mesh nodes: specialized slots rejected (%s); retrying generic only\n",
                                 error.c_str());
                note = "専用 PSO の区画を組み込めないため、汎用ピクセルシェーダーだけで描いています: " + error;
                error.clear();
            }
            if (!compiled.GenericLibrary)
            {
                error = compiled.Error.empty() ? "シェーダーのコンパイルに失敗しました" : compiled.Error;
                return nullptr;
            }
            auto graph = std::make_shared<Graph>();
            if (FAILED(CreateGraph(variant, compiled.GenericLibrary.Get(), {generic}, false, input, *graph, error)))
            {
                return nullptr;
            }
            return graph;
        }

        void PollBuilds()
        {
            auto& state = Data();
            for (uint32_t index = 0; index < kVariantCount; ++index)
            {
                auto& pending = state.Builds[index];
                if (!pending.Future.valid() ||
                    pending.Future.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
                {
                    continue;
                }
                auto result = pending.Future.get();
                auto& stats = state.Stats.Variants[index];
                stats.Building = false;
                if (pending.Stale)
                {
                    continue;
                }
                ++stats.Builds;
                stats.Note = std::move(result.Note);
                stats.BuildMilliseconds = result.Milliseconds;
                auto graph = std::move(result.Value);
                const auto& error = result.Error;
                if (!graph)
                {
                    stats.Error = error;
                    state.Failed[index] = true;
                    WriteGraphicsLog("VG mesh nodes: variant %u unavailable: %s\n", index, error.c_str());
                    break;
                }
                stats.Error.clear();
                graph->RequestedKey = pending.Key;
                graph->RequestedMaterials = pending.Materials;
                Retire(std::move(state.Graphs[index]));
                state.Graphs[index] = std::move(graph);
                stats.Ready = true;
                stats.Slots = static_cast<uint32_t>(state.Graphs[index]->Materials.size()) + 1u;
                stats.BackingBytes = state.Graphs[index]->BackingBytes;
                WriteGraphicsLog("VG mesh nodes: variant %u ready (slots %u, backing %llu bytes, %.1f ms)\n", index,
                                 stats.Slots, stats.BackingBytes, stats.BuildMilliseconds);
                break; // 1 回のポーリングで 1 つだけ入れ替える
            }
        }

        void RequestBuild(Variant variant, std::vector<SlotSource> slots)
        {
            auto& state = Data();
            const uint32_t index = Index(variant);
            auto& pending = state.Builds[index];
            if (pending.Future.valid() || state.Failed[index])
            {
                return;
            }
            pending.Key.clear();
            pending.Materials.clear();
            for (const auto& slot : slots)
            {
                pending.Key.push_back(slot.Pixel.Get());
                pending.Materials.push_back(slot.Material);
            }
            pending.Stale = false;
            state.Stats.Variants[index].Building = true;
            pending.Future = std::async(std::launch::async,
                [variant, slots = std::move(slots), materials = pending.Materials, input = CaptureInput(variant)]() mutable {
                    const auto start = std::chrono::steady_clock::now();
                    input.Desc.PixelEntry = input.PixelEntry.c_str();
                    const auto compiled = Compile(variant, input.Desc, materials);
                    BuildResult result;
                    {
                        std::lock_guard lock(g_GraphCreationMutex);
                        result.Value = CreateFromCompiled(variant, compiled, input, slots, result.Note, result.Error);
                    }
                    result.Milliseconds = std::chrono::duration<double, std::milli>(
                        std::chrono::steady_clock::now() - start).count();
                    return result;
                });
        }

        // 登録済みの PS のうち、MaterialGraphSpecialization が破棄した PSO（参照が自分だけ）を捨てる
        void PrunePixels()
        {
            std::lock_guard lock(g_PixelMutex);
            for (auto it = g_Pixels.begin(); it != g_Pixels.end();)
            {
                it->second.Pipeline->AddRef();
                const ULONG references = it->second.Pipeline->Release();
                it = references <= 1 ? g_Pixels.erase(it) : std::next(it);
            }
        }

        std::vector<SlotSource> DesiredSlots(const std::vector<MaterialGraphSpecialization::NativeMaterial>& specialized)
        {
            std::vector<SlotSource> slots;
            if (!Data().Options.Specialization)
            {
                return slots;
            }
            std::lock_guard lock(g_PixelMutex);
            for (const auto& item : specialized)
            {
                if (slots.size() + 1 >= MaxSlots)
                {
                    break;
                }
                const auto found = g_Pixels.find(item.Pso);
                if (item.Pso && found != g_Pixels.end() && found->second.Pixel)
                {
                    slots.push_back({item.Material, found->second.Pixel});
                }
            }
            // 並びが変わっただけで作り直さないよう、マテリアル番号の順にする
            std::sort(slots.begin(), slots.end(),
                      [](const SlotSource& a, const SlotSource& b) { return a.Material < b.Material; });
            return slots;
        }

        bool SameRequest(const Graph& graph, const std::vector<SlotSource>& slots)
        {
            if (graph.RequestedKey.size() != slots.size())
            {
                return false;
            }
            for (size_t index = 0; index < slots.size(); ++index)
            {
                if (graph.RequestedKey[index] != slots[index].Pixel.Get() ||
                    graph.RequestedMaterials[index] != slots[index].Material)
                {
                    return false;
                }
            }
            return true;
        }
        void ApplyEnvironment()
        {
            auto& state = Data();
            if (state.EnvironmentApplied)
            {
                return;
            }
            state.EnvironmentApplied = true;
            char value[8]{};
            if (GetEnvironmentVariableA("DX12_VG_MESH_NODES", value, sizeof(value)) > 0)
            {
                state.Options.Enabled = atoi(value) != 0;
            }
            // 経路ごとの切り替え（未設定なら既定の有効のまま）
            const auto readPath = [](const char* name, bool& target) {
                char text[8]{};
                if (GetEnvironmentVariableA(name, text, sizeof(text)) > 0)
                {
                    target = atoi(text) != 0;
                    WriteGraphicsLog("VG mesh nodes: %s=%d\n", name, target ? 1 : 0);
                }
            };
            readPath("DX12_MESH_NODES_VG", state.Options.VirtualGeometry);
            readPath("DX12_MESH_NODES_MESHLET", state.Options.Meshlet);
            readPath("DX12_MESH_NODES_GPU_DRIVEN", state.Options.GpuDriven);
            readPath("DX12_MESH_NODES_TERRAIN", state.Options.Terrain);
            // 前回の起動が CreateStateObject の途中で落ちていたら、今回は無効で始める（UI から再び有効にできる）
            std::error_code markerError;
            if (std::filesystem::exists(CreationMarkerPath(), markerError))
            {
                std::filesystem::remove(CreationMarkerPath(), markerError);
                state.Options.Enabled = false;
                state.CrashNote = "前回の起動でステートオブジェクトの作成中に異常終了したため、mesh nodes を無効にしました";
                WriteGraphicsLog("VG mesh nodes: previous CreateStateObject crashed; disabled for this run\n");
            }
            if (std::filesystem::exists(HangMarkerPath(), markerError))
            {
                state.Options.Enabled = false;
                state.CrashNote = "前回 DispatchGraph の実行中に GPU がハング（TDR）したため、mesh nodes を無効にしました。"
                                  "チェックを入れると再び有効になります";
                WriteGraphicsLog("VG mesh nodes: previous DispatchGraph hung; disabled until re-enabled from UI\n");
            }
        }

        // VG の BeginFrame が呼ばれない（VG が無効・メッシュレット / GPU 駆動だけ）フレームでも、
        // 環境設定・対応状況の更新と、完成したステートオブジェクトの入れ替えを行う
        void ServiceFrame()
        {
            ApplyEnvironment();
            Data().Stats.Supported = GraphicsDevice::GetFeatureCapabilities().MeshNodes;
            PollBuilds();
            ReleaseRetired();
        }
    } // namespace

    bool PathEnabled(Variant variant)
    {
        const auto& options = Data().Options;
        if (!options.Enabled)
        {
            return false;
        }
        if (IsMeshlet(variant))
        {
            return options.Meshlet;
        }
        if (IsGpuDriven(variant))
        {
            return options.GpuDriven;
        }
        if (IsTerrain(variant))
        {
            return options.Terrain;
        }
        return options.VirtualGeometry; // Opaque / Velocity / Overdraw
    }

    void Configure(const PipelineDesc& desc)
    {
        auto& state = Data();
        state.Desc = desc;
        state.Configured = desc.Root && desc.OpaquePixel && desc.VelocityPixel;
        state.MeshletConfigured = desc.MeshletOpaquePixel && desc.MeshletVelocityPixel;
        // 設定が変わった（PSO の作り直し）ので、作成済みのグラフも作り直す
        for (uint32_t index = 0; index < kVariantCount; ++index)
        {
            Retire(std::move(state.Graphs[index]));
            state.Builds[index].Stale = true;
            state.Failed[index] = false;
            state.Stats.Variants[index].Ready = false;
        }
    }

    void RegisterSpecializedPixel(ID3D12PipelineState* pipeline, ID3DBlob* pixel)
    {
        if (!pipeline || !pixel)
        {
            return;
        }
        std::lock_guard lock(g_PixelMutex);
        g_Pixels[pipeline] = {pipeline, pixel};
    }

    Settings& GetSettings()
    {
        return Data().Options;
    }

    const Statistics& GetStatistics()
    {
        return Data().Stats;
    }

    bool BeginFrame(const std::vector<MaterialGraphSpecialization::NativeMaterial>& specialized, bool overdrawView,
                    uint32_t maxClusters)
    {
        auto& state = Data();
        ApplyEnvironment();
        auto& stats = state.Stats;
        stats.ActiveThisFrame = false;
        stats.Supported = GraphicsDevice::GetFeatureCapabilities().MeshNodes;
        ++state.FrameCounter;
        PollBuilds();
        ReleaseRetired();
        if ((state.FrameCounter % 240) == 0)
        {
            PrunePixels();
        }
        if (!stats.Supported)
        {
            stats.Reason = "mesh nodes（Work Graphs Tier 1.1）に未対応。DX12_MESH_NODES_PREVIEW=1 と開発者モードで有効になります";
            return false;
        }
        if (!state.Options.Enabled)
        {
            stats.Reason = state.CrashNote.empty() ? "無効（従来のマテリアルビンで描画）" : state.CrashNote;
            return false;
        }
        if (!state.CrashNote.empty())
        {
            // UI から有効に戻した：ハングの印も消す
            std::error_code markerError;
            std::filesystem::remove(HangMarkerPath(), markerError);
        }
        state.CrashNote.clear(); // UI から有効に戻した
        if (!state.Options.VirtualGeometry)
        {
            stats.Reason = "VG の mesh nodes は無効（DX12_MESH_NODES_VG=0 または UI）";
            return false;
        }
        if (!state.Configured)
        {
            stats.Reason = "メッシュシェーダーのパイプラインが未初期化";
            return false;
        }
        if (maxClusters > MaxClusters)
        {
            stats.Reason = "Max selected clusters が振り分けノードの上限（4,194,240 = 131070 x 32 チャンク）を超えています（従来のマテリアルビンで描画）";
            return false;
        }
        // 専用 PS の区画を組み込まない設定（既定）の mesh nodes は、すべてのマテリアルを汎用 PS で描くため、
        // 描画時評価のグラフや超解像のリアルタイム計算を画素ごとに VM で解釈することになり、GPU 負荷が数倍になる
        // （約 840 命令のグラフで GBuffer が 1.4 ms → 4.3 ms）。専用 PSO ができているマテリアルがあるフレームは、
        // 専用 PSO で描ける従来のマテリアルビンに譲る（mesh nodes のステートオブジェクトの作り直しも起こさない）。
        if (!state.Options.Specialization && !specialized.empty())
        {
            stats.Reason = "専用 PSO のマテリアルがあるため、従来のマテリアルビンで描画（Specialized pixel slots が無効）";
            return false;
        }

        // 不透明：専用 PSO の組が変わったら裏で作り直す（できるまでは今のグラフで描く。どの組でも結果は同じ）。
        // 起動直後は専用 PSO が次々にできるので、組が 30 フレーム変わらなくなってから作り直す
        const auto& opaque = state.Graphs[Index(Variant::Opaque)];
        if (!state.Options.Specialization)
        {
            if (!state.DesiredKey.empty())
            {
                state.DesiredKey.clear();
                state.StableFrames = 0;
            }
            else
            {
                ++state.StableFrames;
            }
            if (!opaque || (!opaque->RequestedKey.empty() && state.StableFrames >= 30))
            {
                RequestBuild(Variant::Opaque, {});
            }
        }
        else
        {
            std::vector<SlotSource> slots = DesiredSlots(specialized);
            std::vector<ID3DBlob*> desiredKey;
            desiredKey.reserve(slots.size());
            for (const auto& slot : slots)
            {
                desiredKey.push_back(slot.Pixel.Get());
            }
            state.StableFrames = desiredKey == state.DesiredKey ? state.StableFrames + 1 : 0;
            state.DesiredKey = std::move(desiredKey);
            if (!opaque || (!SameRequest(*opaque, slots) && state.StableFrames >= 30))
            {
                RequestBuild(Variant::Opaque, std::move(slots));
            }
        }
        if (!state.Graphs[Index(Variant::Velocity)])
        {
            RequestBuild(Variant::Velocity, {});
        }
        if (overdrawView && !state.Graphs[Index(Variant::Overdraw)])
        {
            RequestBuild(Variant::Overdraw, {});
        }
        // POM の無いマテリアルを深度を出力しない PS で描く版（汎用 PS だけの 1 区画。粗いシェーディング用）
        if (state.Desc.OpaqueNoDepthPixel && !state.Graphs[Index(Variant::OpaqueNoDepth)])
        {
            RequestBuild(Variant::OpaqueNoDepth, {});
        }
        const Variant primary = overdrawView ? Variant::Overdraw : Variant::Opaque;
        stats.ActiveThisFrame = state.Graphs[Index(primary)] != nullptr;
        if (!stats.ActiveThisFrame)
        {
            stats.Reason = state.Failed[Index(primary)] ?"ステートオブジェクトの作成に失敗（従来の経路で描画）"
                                                     : "ステートオブジェクトを作成中（従来の経路で描画）";
        }
        else
        {
            stats.Reason.clear();
        }
        return stats.ActiveThisFrame;
    }

    void BeginMeshletFrame(const std::vector<MaterialGraphSpecialization::NativeMaterial>& specialized)
    {
        auto& state = Data();
        ApplyEnvironment();
        state.Stats.Supported = GraphicsDevice::GetFeatureCapabilities().MeshNodes;
        if (!state.Configured || !state.MeshletConfigured || !PathEnabled(Variant::MeshletOpaque) ||
            !state.Stats.Supported)
        {
            return;
        }
        // VG 側の BeginFrame（ステートオブジェクトの入れ替えを行う）は同じ Prepare で先に呼ばれる。
        // ここでは未作成・作り直しのメッシュレット用バリアントの作成だけを依頼する（裏でコンパイル）。
        // 専用 PSO の組が変わったら、VG と同じく組が 30 フレーム変わらなくなってから作り直す
        // （できるまでは今のグラフで描く。専用 PS を使わない汎用の区画でも結果は同じ）
        const auto& opaque = state.Graphs[Index(Variant::MeshletOpaque)];
        if (!state.Options.Specialization)
        {
            if (!state.MeshletDesiredKey.empty())
            {
                state.MeshletDesiredKey.clear();
                state.MeshletStableFrames = 0;
            }
            else
            {
                ++state.MeshletStableFrames;
            }
            if (!opaque || (!opaque->RequestedKey.empty() && state.MeshletStableFrames >= 30))
            {
                RequestBuild(Variant::MeshletOpaque, {});
            }
        }
        else
        {
            std::vector<SlotSource> slots = DesiredSlots(specialized);
            std::vector<ID3DBlob*> desiredKey;
            desiredKey.reserve(slots.size());
            for (const auto& slot : slots)
            {
                desiredKey.push_back(slot.Pixel.Get());
            }
            state.MeshletStableFrames = desiredKey == state.MeshletDesiredKey ? state.MeshletStableFrames + 1 : 0;
            state.MeshletDesiredKey = std::move(desiredKey);
            if (!opaque || (!SameRequest(*opaque, slots) && state.MeshletStableFrames >= 30))
            {
                RequestBuild(Variant::MeshletOpaque, std::move(slots));
            }
        }
        if (!state.Graphs[Index(Variant::MeshletVelocity)])
        {
            RequestBuild(Variant::MeshletVelocity, {});
        }
    }

    void ConfigureGpuDriven(ID3D12RootSignature* root, ID3DBlob* pixel, ID3DBlob* velocityPixel, ID3DBlob* visibilityPixel,
                            DXGI_FORMAT visibilityFormat, ID3DBlob* occluderPixel)
    {
        auto& state = Data();
        state.GpuDrivenRoot = root;
        state.GpuDrivenPixel = pixel;
        state.GpuDrivenVelocityPixel = velocityPixel;
        state.GpuDrivenVisibilityPixel = visibilityPixel;
        state.GpuDrivenVisibilityFormat = visibilityFormat;
        state.GpuDrivenOccluderPixel = occluderPixel;
        for (const Variant variant : {Variant::GpuDrivenOpaque, Variant::GpuDrivenVelocity, Variant::GpuDrivenVisibility,
                                      Variant::GpuDrivenOccluder})
        {
            Retire(std::move(state.Graphs[Index(variant)]));
            state.Builds[Index(variant)].Stale = true;
            state.Failed[Index(variant)] = false;
            state.Stats.Variants[Index(variant)].Ready = false;
        }
    }

    void BeginGpuDrivenFrame()
    {
        ServiceFrame();
        auto& state = Data();
        static bool logged = false;
        if (!logged)
        {
            logged = true;
            WriteGraphicsLog("VG mesh nodes: GPU driven begin (configured=%d root=%d pixel=%d enabled=%d supported=%d)\n",
                             state.Configured, state.GpuDrivenRoot != nullptr, state.GpuDrivenPixel != nullptr,
                             state.Options.Enabled, state.Stats.Supported);
        }
        if (!state.Configured || !state.GpuDrivenRoot || !state.GpuDrivenPixel ||
            !PathEnabled(Variant::GpuDrivenOpaque) || !state.Stats.Supported)
        {
            return;
        }
        for (const Variant variant : {Variant::GpuDrivenOpaque, Variant::GpuDrivenVelocity, Variant::GpuDrivenVisibility,
                                      Variant::GpuDrivenOccluder})
        {
            if (!state.Graphs[Index(variant)] && state.GpuDrivenVelocityPixel && state.GpuDrivenVisibilityPixel &&
                state.GpuDrivenOccluderPixel)
            {
                RequestBuild(variant, {});
            }
        }
    }

    void ConfigureTerrain(const TerrainDesc& desc)
    {
        auto& state = Data();
        state.Terrain = desc;
        state.TerrainConfigured = desc.Root && desc.GeometryPixel && desc.VisibilityPixel;
        // 設定が変わった（PSO の作り直し）ので、作成済みのグラフも作り直す
        for (const Variant variant : {Variant::TerrainGeometry, Variant::TerrainVisibility})
        {
            Retire(std::move(state.Graphs[Index(variant)]));
            state.Builds[Index(variant)].Stale = true;
            state.Failed[Index(variant)] = false;
            state.Stats.Variants[Index(variant)].Ready = false;
        }
    }

    void BeginTerrainFrame()
    {
        ServiceFrame();
        auto& state = Data();
        if (!state.TerrainConfigured || !PathEnabled(Variant::TerrainGeometry) || !state.Stats.Supported)
        {
            return;
        }
        // バックグラウンドでの作成中と失敗時は従来の AS/MS で描く
        for (const Variant variant : {Variant::TerrainGeometry, Variant::TerrainVisibility})
        {
            if (!state.Graphs[Index(variant)])
            {
                RequestBuild(variant, {});
            }
        }
    }

    void UpdateGpuDrivenMaterials(const std::vector<MaterialGraphSpecialization::NativeMaterial>& specialized)
    {
        auto& state = Data();
        if (!state.Configured || !state.GpuDrivenRoot || !state.GpuDrivenPixel ||
            !PathEnabled(Variant::GpuDrivenOpaque) || !state.Stats.Supported)
        {
            return;
        }
        // 専用 PSO の組が変わったら、VG と同じく組が 30 フレーム変わらなくなってから作り直す
        // （できるまでは今のグラフで描く。専用 PS を使わない汎用の区画でも結果は同じ）
        const auto& opaque = state.Graphs[Index(Variant::GpuDrivenOpaque)];
        if (!state.Options.Specialization)
        {
            if (!state.GpuDrivenDesiredKey.empty())
            {
                state.GpuDrivenDesiredKey.clear();
                state.GpuDrivenStableFrames = 0;
            }
            else
            {
                ++state.GpuDrivenStableFrames;
            }
            if (opaque && !opaque->RequestedKey.empty() && state.GpuDrivenStableFrames >= 30)
            {
                RequestBuild(Variant::GpuDrivenOpaque, {});
            }
            return;
        }
        std::vector<SlotSource> slots = DesiredSlots(specialized);
        std::vector<ID3DBlob*> desiredKey;
        desiredKey.reserve(slots.size());
        for (const auto& slot : slots)
        {
            desiredKey.push_back(slot.Pixel.Get());
        }
        state.GpuDrivenStableFrames = desiredKey == state.GpuDrivenDesiredKey ? state.GpuDrivenStableFrames + 1 : 0;
        state.GpuDrivenDesiredKey = std::move(desiredKey);
        if (opaque && !SameRequest(*opaque, slots) && state.GpuDrivenStableFrames >= 30)
        {
            RequestBuild(Variant::GpuDrivenOpaque, std::move(slots));
        }
    }

    bool Ready(Variant variant)
    {
        const auto& state = Data();
        return PathEnabled(variant) && state.Stats.Supported && state.Graphs[Index(variant)] != nullptr;
    }

    const std::vector<uint32_t>& SpecializedMaterials()
    {
        const auto& graph = Data().Graphs[Index(Variant::Opaque)];
        return graph ? graph->Materials : Data().EmptyMaterials;
    }

    bool DispatchPipline(ID3D12GraphicsCommandList* list, Variant variant, uint32_t maxClusters, bool initialize,
                         uint32_t launchFlags)
    {
        auto& state = Data();
        const auto& graph = state.Graphs[Index(variant)];
        if (!list || !graph || maxClusters > MaxClusters || !PathEnabled(variant))
        {
            ++state.Stats.FallbackDispatches;
            return false;
        }
        ComPtr<ID3D12GraphicsCommandList10> graphList;
        if (FAILED(list->QueryInterface(IID_PPV_ARGS(&graphList))))
        {
            state.Stats.Variants[Index(variant)].Error =
                "ID3D12GraphicsCommandList10 を取得できません（SetProgram / DispatchGraph が使えません）";
            state.Failed[Index(variant)] = true;
            Retire(std::move(state.Graphs[Index(variant)]));
            ++state.Stats.FallbackDispatches;
            return false;
        }

        if (graph->Backing && graph->DispatchedOnce)
        {
            // 前の DispatchGraph が同じバッキングメモリを使い終えてから初期化する（続けて発行するときも同じ）
            const D3D12_RESOURCE_BARRIER barrier = CD3DX12_RESOURCE_BARRIER::UAV(graph->Backing.Get());
            graphList->ResourceBarrier(1, &barrier);
        }
        graph->DispatchedOnce = true;
        if (initialize)
        {
            D3D12_SET_PROGRAM_DESC program{};
            program.Type = D3D12_PROGRAM_TYPE_WORK_GRAPH;
            program.WorkGraph.ProgramIdentifier = graph->Program;
            program.WorkGraph.Flags = D3D12_SET_WORK_GRAPH_FLAG_INITIALIZE;
            if (graph->Backing)
            {
                program.WorkGraph.BackingMemory.StartAddress = graph->Backing->GetGPUVirtualAddress();
                program.WorkGraph.BackingMemory.SizeInBytes = graph->BackingBytes;
            }
            graphList->SetProgram(&program);
        }

        // チャンク番号を CPU 入力で渡す（レコードは DispatchGraph の呼び出し時に複製される）。
        // 実際の可視クラスター数は VGLaunch が GPU で読み、クラスターの無いチャンクは何もしない
        // メッシュレット経路のレコードは {チャンク, 可視リストの容量}（MeshletMeshNodes.hlsl の MLLaunchRecord）
        const uint32_t chunks = (std::max)(1u, (maxClusters + ChunkClusters - 1) / ChunkClusters);
        // 地形のレコードは {チャンク, メッシュレット数, 起動フラグ}（TerrainMeshNodes.hlsl の TNLaunchRecord）
        const uint32_t stride = IsTerrain(variant) ? 3u : UsesCapacityRecord(variant) ? 2u : 1u;
        std::array<uint32_t, MaxChunks * 3> records{};
        for (uint32_t chunk = 0; chunk < chunks; ++chunk)
        {
            records[chunk * stride] = chunk;
            if (stride >= 2)
            {
                records[chunk * stride + 1] = maxClusters;
            }
            if (stride == 3)
            {
                records[chunk * stride + 2] = launchFlags;
            }
        }
        D3D12_DISPATCH_GRAPH_DESC dispatch{};
        dispatch.Mode = D3D12_DISPATCH_MODE_NODE_CPU_INPUT;
        dispatch.NodeCPUInput.EntrypointIndex = graph->Entrypoint;
        dispatch.NodeCPUInput.NumRecords = chunks;
        dispatch.NodeCPUInput.pRecords = records.data();
        dispatch.NodeCPUInput.RecordStrideInBytes = stride * sizeof(uint32_t);
        graphList->DispatchGraph(&dispatch);
        if (state.Stats.Dispatches == 0)
        {
            WriteGraphicsLog("VG mesh nodes: first DispatchGraph (variant %u, chunks %u)\n", Index(variant), chunks);
        }
        ++state.Stats.Dispatches;
        return true;
    }

    void DrawDebug()
    {
        auto& state = Data();
        const auto& stats = state.Stats;
        ImGui::SeparatorText("Mesh nodes (Work Graph raster)");
        ImGui::Text("Work Graphs Tier 1.1: %s", stats.Supported ? "supported" : "unavailable");
        ImGui::BeginDisabled(!stats.Supported);
        ImGui::Checkbox("Use mesh nodes for VG raster", &state.Options.Enabled);
        ImGui::SameLine();
        ImGui::Checkbox("Specialized pixel slots", &state.Options.Specialization);
        ImGui::BeginDisabled(!state.Options.Enabled);
        ImGui::Checkbox("VG##meshNodesPath", &state.Options.VirtualGeometry);
        ImGui::SameLine();
        ImGui::Checkbox("Meshlet##meshNodesPath", &state.Options.Meshlet);
        ImGui::SameLine();
        ImGui::Checkbox("GPU driven##meshNodesPath", &state.Options.GpuDriven);
        ImGui::SameLine();
        ImGui::Checkbox("Terrain##meshNodesPath", &state.Options.Terrain);
        ImGui::EndDisabled();
        ImGui::EndDisabled();
        ImGui::Text("This frame: %s", stats.ActiveThisFrame ? "mesh nodes (material bins skipped)" : "material bins");
        if (!stats.Reason.empty())
        {
            ImGui::TextDisabled("%s", stats.Reason.c_str());
        }
        const char* names[] = {"Opaque", "Velocity", "Overdraw", "MeshletOpaque", "MeshletVelocity", "GpuDrivenOpaque",
                                 "GpuDrivenVelocity", "GpuDrivenVisibility", "GpuDrivenOccluder",
                                 "TerrainGeometry", "TerrainVisibility", "OpaqueNoDepth"};
        bool anyFailed = false;
        for (uint32_t index = 0; index < kVariantCount; ++index)
        {
            const auto& variant = stats.Variants[index];
            ImGui::Text("%-8s %s  slots %u  backing %.2f MiB  build %.1f ms (x%u)", names[index],
                        variant.Building ? "building" : variant.Ready ? "ready" : "-", variant.Slots,
                        double(variant.BackingBytes) / (1024.0 * 1024.0), variant.BuildMilliseconds, variant.Builds);
            if (!variant.Note.empty())
            {
                ImGui::TextWrapped("  %s", variant.Note.c_str());
            }
            if (!variant.Error.empty())
            {
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.45f, 0.35f, 1.0f));
                ImGui::TextWrapped("  %s", variant.Error.c_str());
                ImGui::PopStyleColor();
                anyFailed = true;
            }
        }
        ImGui::Text("DispatchGraph %llu / fallback %llu", stats.Dispatches, stats.FallbackDispatches);
        for (const auto& pass : RenderProfiler::GetLatest().Passes)
        {
            if (pass.Name == "Terrain Mesh Nodes" || pass.Name == "Meshlet Mesh Nodes" || pass.Name == "Meshlet Velocity Mesh Nodes" ||
                pass.Name == "Nanite Mesh Nodes" || pass.Name == "Nanite Velocity Mesh Nodes" ||
                pass.Name == "Nanite Mesh Shader" || pass.Name == "Nanite Velocity Mesh Shader")
            {
                ImGui::Text("%s: %.4f GPU ms", pass.Name.c_str(), pass.GpuMs);
            }
        }
        if (anyFailed && ImGui::Button("Retry mesh node build"))
        {
            for (uint32_t index = 0; index < kVariantCount; ++index)
            {
                state.Failed[index] = false;
                state.Stats.Variants[index].Error.clear();
            }
            MeshNodeCompiler::Reset();
        }
    }

    void Shutdown()
    {
        auto& state = Data();
        for (auto& pending : state.Builds)
        {
            if (pending.Future.valid())
            {
                pending.Future.wait();
                pending.Future = {};
            }
        }
        state.Graphs = {};
        state.RetiredGraphs.clear();
        state.Configured = false;
        state.Desc = {};
        state.Failed = {};
        state.Stats = {};
        {
            std::lock_guard lock(g_PixelMutex);
            g_Pixels.clear();
        }
    }
} // namespace VirtualGeometryMeshNodes

