#include "pch.h"
#include "virtualgeometrymeshnodes.h"
#include "graphicsdevice.h"
#include "graphicslog.h"
#include "renderprofiler.h"
#include "meshnodes/meshnodecompiler.h"
#include <imgui.h>
#include <chrono>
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
        constexpr wchar_t kClassifyNode[] = L"VGClassify";
        constexpr wchar_t kRasterExport[] = L"VGRasterNode";
        constexpr wchar_t kRasterNode[] = L"VGRaster";
        constexpr wchar_t kPixelEntry[] = L"main"; // VirtualGeometryOpaquePS / MeshletVelocityPS / 専用 PS の入口
        constexpr uint32_t kVariantCount = static_cast<uint32_t>(Variant::Count);
        // GPU 入力（D3D12_NODE_GPU_INPUT 24 バイト）の置き場所。フレームごとに 16 回分
        constexpr uint32_t kInputFrames = 3;
        constexpr uint32_t kInputsPerFrame = 16;
        constexpr uint32_t kInputStride = 32;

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
            std::vector<uint32_t> Materials;      // 区画 1.. のマテリアル（組み込めたもの）
            std::vector<ID3DBlob*> RequestedKey;  // 依頼した組（マテリアルと PS の対応）の識別
            std::vector<uint32_t> RequestedMaterials;
        };

        struct BuildResult
        {
            std::shared_ptr<Graph> Result;
            std::string Error;
            std::string Note;
            double Milliseconds = 0.0;
        };

        struct Pending
        {
            std::future<BuildResult> Future;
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
            bool EnvironmentApplied = false;
            PipelineDesc Desc;
            std::array<std::shared_ptr<Graph>, kVariantCount> Graphs;
            std::array<Pending, kVariantCount> Builds;
            std::array<bool, kVariantCount> Failed{};
            std::vector<Retired> RetiredGraphs;
            ComPtr<ID3D12Resource> InputRing;
            uint8_t* InputMapped = nullptr;
            UINT InputFrame = UINT_MAX;
            uint32_t InputCursor = 0;
            uint64_t FrameCounter = 0;
            std::vector<ID3DBlob*> DesiredKey; // 前フレームに望んだ専用 PS の組（作り直しの待ち合わせ用）
            uint32_t StableFrames = 0;
            std::vector<uint32_t> EmptyMaterials;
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

        // ---------------------------------------------------------------- ステートオブジェクトの作成（ワーカースレッド）
        HRESULT CreateGraph(Variant variant, IDxcBlob* library, const std::vector<ID3DBlob*>& pixels, bool renamePixels,
                            const PipelineDesc& desc, Graph& graph, std::string& error)
        {
            ComPtr<ID3D12Device5> device;
            if (FAILED(GraphicsDevice::GetDevice()->QueryInterface(IID_PPV_ARGS(&device))))
            {
                error = "ID3D12Device5 を取得できません";
                return E_NOINTERFACE;
            }
            const uint32_t slots = static_cast<uint32_t>(pixels.size());

            // 固定機能（すべての区画で共通）
            const D3D12_STATE_OBJECT_CONFIG config{
                D3D12_STATE_OBJECT_FLAG_WORK_GRAPHS_USE_GRAPHICS_STATE_FOR_GLOBAL_ROOT_SIGNATURE};
            const D3D12_GLOBAL_ROOT_SIGNATURE globalRoot{desc.Root.Get()};
            const D3D12_DXIL_LIBRARY_DESC nodeLibrary{{library->GetBufferPointer(), library->GetBufferSize()}, 0, nullptr};
            const D3D12_PRIMITIVE_TOPOLOGY_TYPE topology = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
            const D3D12_RT_FORMAT_ARRAY targets = variant == Variant::Velocity ? desc.VelocityTargets : desc.Targets;
            const DXGI_FORMAT depthFormat = desc.DepthFormat;
            const D3D12_RASTERIZER_DESC rasterizer = desc.Rasterizer;
            const D3D12_BLEND_DESC blend = variant == Variant::Overdraw ? desc.OverdrawBlend : desc.Blend;
            const D3D12_DEPTH_STENCIL_DESC depth = variant == Variant::Velocity   ? desc.VelocityDepth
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

            // 区画ごと：ピクセルシェーダー（入口 main を VGPixel_k へ改名）と、mesh node + PS の汎用プログラム
            std::vector<std::wstring> pixelNames(slots), programNames(slots);
            std::vector<D3D12_EXPORT_DESC> pixelExports(slots);
            std::vector<D3D12_DXIL_LIBRARY_DESC> pixelLibraries(slots);
            std::vector<std::array<LPCWSTR, 2>> programExports(slots);
            std::vector<D3D12_GENERIC_PROGRAM_DESC> programs(slots);
            std::vector<D3D12_NODE_ID> nodeIds(slots);
            std::vector<D3D12_MESH_LAUNCH_OVERRIDES> overrides(slots);
            std::vector<D3D12_NODE> nodes(size_t(slots) + 1);
            for (uint32_t slot = 0; slot < slots; ++slot)
            {
                pixelNames[slot] = renamePixels ? L"VGPixel_" + std::to_wstring(slot) : std::wstring(kPixelEntry);
                programNames[slot] = L"VGRasterProgram_" + std::to_wstring(slot);
                pixelExports[slot] = {pixelNames[slot].c_str(), renamePixels ? kPixelEntry : nullptr,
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
                nodes[slot + 1].NodeType = D3D12_NODE_TYPE_PROGRAM;
                nodes[slot + 1].Program.Program = programNames[slot].c_str();
                nodes[slot + 1].Program.OverridesType = D3D12_PROGRAM_NODE_OVERRIDES_TYPE_MESH_LAUNCH;
                nodes[slot + 1].Program.pMeshLaunchOverrides = &overrides[slot];
            }
            nodes[0].NodeType = D3D12_NODE_TYPE_SHADER;
            nodes[0].Shader.Shader = kClassifyNode;
            nodes[0].Shader.OverridesType = D3D12_NODE_OVERRIDES_TYPE_NONE;
            const D3D12_NODE_ID entrypoint{kClassifyNode, 0};
            D3D12_WORK_GRAPH_DESC workGraph{};
            workGraph.ProgramName = kGraphName;
            // 区画は明示した program node だけにする（VGRasterNode 単体を自動で足すと VGRaster[0] が重複する）
            workGraph.Flags = D3D12_WORK_GRAPH_FLAG_NONE;
            workGraph.NumEntrypoints = 1;
            workGraph.pEntrypoints = &entrypoint;
            workGraph.NumExplicitlyDefinedNodes = static_cast<UINT>(nodes.size());
            workGraph.pExplicitlyDefinedNodes = nodes.data();
            subobjects.back() = {D3D12_STATE_SUBOBJECT_TYPE_WORK_GRAPH, &workGraph};

            D3D12_STATE_OBJECT_DESC stateObject{};
            stateObject.Type = D3D12_STATE_OBJECT_TYPE_EXECUTABLE;
            stateObject.NumSubobjects = static_cast<UINT>(subobjects.size());
            stateObject.pSubobjects = subobjects.data();
            HRESULT result = device->CreateStateObject(&stateObject, IID_PPV_ARGS(&graph.StateObject));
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
            // mesh node を含むグラフは、メモリ要件の問い合わせ前に入力レコード数の上限を指定する（GPU 入力 1 件）
            graphProperties->SetMaximumInputRecords(graphIndex, 1, 1);
            graph.Entrypoint = graphProperties->GetEntrypointIndex(graphIndex, entrypoint);
            if (graph.Entrypoint == UINT_MAX)
            {
                error = "エントリーポイント VGClassify が見つかりません";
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
                                                           D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr,
                                                           IID_PPV_ARGS(&graph.Backing))))
                {
                    error = "バッキングメモリの作成に失敗しました";
                    return E_OUTOFMEMORY;
                }
                graph.Backing->SetName(L"Virtual Geometry Mesh Nodes Backing Memory");
            }
            return S_OK;
        }

        bool CompileLibrary(Variant variant, const std::vector<uint32_t>& materials, ComPtr<IDxcBlob>& library,
                            std::string& error)
        {
            std::vector<MeshNodeCompiler::Define> defines;
            if (variant == Variant::Velocity)
            {
                defines.push_back({L"VIRTUAL_GEOMETRY_VELOCITY", L"1"});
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
            return MeshNodeCompiler::Compile(kShaderPath, L"lib_6_9", nullptr, true, defines, library, error);
        }

        BuildResult Build(Variant variant, std::vector<SlotSource> sources, PipelineDesc desc)
        {
            const auto begin = std::chrono::steady_clock::now();
            BuildResult output;
            ID3DBlob* generic = variant == Variant::Velocity ? desc.VelocityPixel.Get() : desc.OpaquePixel.Get();
            if (!desc.Root || !generic)
            {
                output.Error = "パイプラインの設定が登録されていません";
                return output;
            }
            auto attempt = [&](const std::vector<SlotSource>& slots, bool rename, std::string& error) {
                std::vector<uint32_t> materials;
                std::vector<ID3DBlob*> pixels = {generic};
                for (const auto& slot : slots)
                {
                    materials.push_back(slot.Material);
                    pixels.push_back(slot.Pixel.Get());
                }
                ComPtr<IDxcBlob> library;
                if (!CompileLibrary(variant, materials, library, error))
                {
                    return std::shared_ptr<Graph>();
                }
                auto graph = std::make_shared<Graph>();
                if (FAILED(CreateGraph(variant, library.Get(), pixels, rename, desc, *graph, error)))
                {
                    return std::shared_ptr<Graph>();
                }
                graph->Materials = std::move(materials);
                return graph;
            };
            std::string error;
            output.Result = attempt(sources, true, error);
            if (!output.Result && !sources.empty())
            {
                // 専用 PS の組み込みに失敗：汎用だけで作り直す（専用マテリアルも汎用 PS で正しく描ける）
                WriteGraphicsLog("VG mesh nodes: specialized slots rejected (%s); retrying generic only\n",
                                 error.c_str());
                output.Note = "専用 PSO の区画を組み込めないため、汎用ピクセルシェーダーだけで描いています: " + error;
                error.clear();
                output.Result = attempt({}, true, error);
            }
            if (!output.Result)
            {
                // ピクセルシェーダーの改名が受理されない環境：入口名のまま 1 区画で作る
                WriteGraphicsLog("VG mesh nodes: renamed pixel export rejected (%s); retrying entry name\n",
                                 error.c_str());
                std::string retryError;
                output.Result = attempt({}, false, retryError);
                if (!output.Result)
                {
                    output.Error = error + " / " + retryError;
                }
            }
            output.Milliseconds =
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count();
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
                BuildResult result = pending.Future.get();
                auto& stats = state.Stats.Variants[index];
                stats.Building = false;
                stats.BuildMilliseconds = result.Milliseconds;
                ++stats.Builds;
                stats.Note = result.Note;
                if (!result.Result)
                {
                    stats.Error = result.Error;
                    state.Failed[index] = true;
                    WriteGraphicsLog("VG mesh nodes: variant %u unavailable: %s\n", index, result.Error.c_str());
                    continue;
                }
                stats.Error.clear();
                result.Result->RequestedKey = pending.Key;
                result.Result->RequestedMaterials = pending.Materials;
                Retire(std::move(state.Graphs[index]));
                state.Graphs[index] = std::move(result.Result);
                stats.Ready = true;
                stats.Slots = static_cast<uint32_t>(state.Graphs[index]->Materials.size()) + 1u;
                stats.BackingBytes = state.Graphs[index]->BackingBytes;
                WriteGraphicsLog("VG mesh nodes: variant %u ready (slots %u, backing %llu bytes, %.1f ms)\n", index,
                                 stats.Slots, stats.BackingBytes, stats.BuildMilliseconds);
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
            state.Stats.Variants[index].Building = true;
            pending.Future = std::async(std::launch::async, Build, variant, std::move(slots), state.Desc);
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

        bool EnsureInputRing()
        {
            auto& state = Data();
            if (state.InputMapped)
            {
                return true;
            }
            const CD3DX12_HEAP_PROPERTIES heap(D3D12_HEAP_TYPE_UPLOAD);
            const CD3DX12_RESOURCE_DESC buffer =
                CD3DX12_RESOURCE_DESC::Buffer(UINT64(kInputFrames) * kInputsPerFrame * kInputStride);
            if (FAILED(GraphicsDevice::GetDevice()->CreateCommittedResource(
                    &heap, D3D12_HEAP_FLAG_NONE, &buffer, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                    IID_PPV_ARGS(&state.InputRing))))
            {
                return false;
            }
            state.InputRing->SetName(L"Virtual Geometry Mesh Nodes GPU Input");
            const D3D12_RANGE noRead{0, 0};
            if (FAILED(state.InputRing->Map(0, &noRead, reinterpret_cast<void**>(&state.InputMapped))))
            {
                state.InputRing.Reset();
                state.InputMapped = nullptr;
                return false;
            }
            return true;
        }
    } // namespace

    void Configure(const PipelineDesc& desc)
    {
        auto& state = Data();
        state.Desc = desc;
        state.Configured = desc.Root && desc.OpaquePixel && desc.VelocityPixel;
        // 設定が変わった（PSO の作り直し）ので、作成済みのグラフも作り直す
        for (uint32_t index = 0; index < kVariantCount; ++index)
        {
            Retire(std::move(state.Graphs[index]));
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
        if (!state.EnvironmentApplied)
        {
            state.EnvironmentApplied = true;
            char value[8]{};
            if (GetEnvironmentVariableA("DX12_VG_MESH_NODES", value, sizeof(value)) > 0)
            {
                state.Options.Enabled = atoi(value) != 0;
            }
        }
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
            stats.Reason = "無効（従来のマテリアルビンで描画）";
            return false;
        }
        if (!state.Configured)
        {
            stats.Reason = "メッシュシェーダーのパイプラインが未初期化";
            return false;
        }
        if (maxClusters > MaxClusters)
        {
            stats.Reason = "Max selected clusters が振り分けノードの上限（16,776,960）を超えています";
            return false;
        }

        // 不透明：専用 PSO の組が変わったら裏で作り直す（できるまでは今のグラフで描く。どの組でも結果は同じ）。
        // 起動直後は専用 PSO が次々にできるので、組が 30 フレーム変わらなくなってから作り直す
        std::vector<SlotSource> slots = DesiredSlots(specialized);
        std::vector<ID3DBlob*> desiredKey;
        for (const auto& slot : slots)
        {
            desiredKey.push_back(slot.Pixel.Get());
        }
        state.StableFrames = desiredKey == state.DesiredKey ? state.StableFrames + 1 : 0;
        state.DesiredKey = std::move(desiredKey);
        const auto& opaque = state.Graphs[Index(Variant::Opaque)];
        if (!opaque || (!SameRequest(*opaque, slots) && state.StableFrames >= 30))
        {
            RequestBuild(Variant::Opaque, std::move(slots));
        }
        if (!state.Graphs[Index(Variant::Velocity)])
        {
            RequestBuild(Variant::Velocity, {});
        }
        if (overdrawView && !state.Graphs[Index(Variant::Overdraw)])
        {
            RequestBuild(Variant::Overdraw, {});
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

    bool Ready(Variant variant)
    {
        const auto& state = Data();
        return state.Options.Enabled && state.Stats.Supported && state.Graphs[Index(variant)] != nullptr;
    }

    const std::vector<uint32_t>& SpecializedMaterials()
    {
        const auto& graph = Data().Graphs[Index(Variant::Opaque)];
        return graph ? graph->Materials : Data().EmptyMaterials;
    }

    bool DispatchPipline(ID3D12GraphicsCommandList* list, Variant variant, D3D12_GPU_VIRTUAL_ADDRESS gridRecord)
    {
        auto& state = Data();
        const auto& graph = state.Graphs[Index(variant)];
        if (!list || !graph || !gridRecord || !EnsureInputRing())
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
        const UINT frame = GraphicsDevice::GetFrameIndex() % kInputFrames;
        if (frame != state.InputFrame)
        {
            state.InputFrame = frame;
            state.InputCursor = 0;
        }
        if (state.InputCursor >= kInputsPerFrame)
        {
            ++state.Stats.FallbackDispatches;
            return false;
        }
        const UINT64 inputOffset = (UINT64(frame) * kInputsPerFrame + state.InputCursor++) * kInputStride;
        D3D12_NODE_GPU_INPUT input{};
        input.EntrypointIndex = graph->Entrypoint;
        input.NumRecords = 1;
        input.Records.StartAddress = gridRecord;
        input.Records.StrideInBytes = sizeof(uint32_t) * 3;
        memcpy(state.InputMapped + inputOffset, &input, sizeof(input));

        if (graph->Backing)
        {
            // 前の DispatchGraph が同じバッキングメモリを使い終えてから初期化する
            const D3D12_RESOURCE_BARRIER barrier = CD3DX12_RESOURCE_BARRIER::UAV(graph->Backing.Get());
            graphList->ResourceBarrier(1, &barrier);
        }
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
        D3D12_DISPATCH_GRAPH_DESC dispatch{};
        dispatch.Mode = D3D12_DISPATCH_MODE_NODE_GPU_INPUT;
        dispatch.NodeGPUInput = state.InputRing->GetGPUVirtualAddress() + inputOffset;
        graphList->DispatchGraph(&dispatch);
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
        ImGui::EndDisabled();
        ImGui::Text("This frame: %s", stats.ActiveThisFrame ? "mesh nodes (material bins skipped)" : "material bins");
        if (!stats.Reason.empty())
        {
            ImGui::TextDisabled("%s", stats.Reason.c_str());
        }
        const char* names[] = {"Opaque", "Velocity", "Overdraw"};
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
            if (pass.Name == "Nanite Mesh Nodes" || pass.Name == "Nanite Velocity Mesh Nodes" ||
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
        if (state.InputRing && state.InputMapped)
        {
            state.InputRing->Unmap(0, nullptr);
        }
        state.InputRing.Reset();
        state.InputMapped = nullptr;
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
