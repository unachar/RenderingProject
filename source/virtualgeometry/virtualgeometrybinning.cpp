#include "pch.h"
#include "virtualgeometrybinning.h"
#include "graphicsdevice.h"
#include "graphicslog.h"
#include "gpuscene/gpuscene.h"
#include "renderprofiler.h"
#include "shaderpipelines.h"
#include "dxccompiler.h"
#include "envflags.h"
#include "persistentpsocache.h"
#include "materialgraphshader.h"
#include <algorithm>

namespace VirtualGeometryBinning
{
    namespace
    {
        struct Frame
        {
            GpuSceneBuffer Bins, Visible, Arguments, Counters;
            ComPtr<ID3D12Resource> DispatchArguments;
            D3D12_RESOURCE_STATES DispatchState = D3D12_RESOURCE_STATE_COMMON;
            bool TriedDispatchAllocation = false;
            ComPtr<ID3D12Resource> Readback;
            uint64_t Fence = 0;
            uint64_t Serial = 0;
            uint32_t SampleMask = 0;
        };

        struct State
        {
            Settings Options;
            Statistics Stats;
            std::string Reason;
            std::array<Frame, GpuSceneBuffer::FrameCount> Frames;
            std::array<uint64_t, 3> SampleSerial{};
            ComPtr<ID3D12RootSignature> Root;
            ComPtr<ID3D12PipelineState> Reset, Count, Prefix, Scatter;
            ComPtr<ID3D12PipelineState> ResetIndirect;
            ComPtr<ID3D12CommandSignature> DispatchSignature;
            // 専用 PSO のビンを分ける Prefix（VG_SPECIALIZED_BINNING。実行時コンパイル、失敗時は分けない）
            ComPtr<ID3D12PipelineState> SpecializedPrefix;
            std::vector<uint32_t> RequestedSpecialized, Specialized, SpecializedTableScratch;
            // GPU マテリアル番号 → k + 1（0 = 対象外）。このフレームだけ有効な一時アップロード
            D3D12_GPU_VIRTUAL_ADDRESS SpecializedTable = 0;
            uint32_t FrameIndex = 0;
            uint32_t Capacity = 1;
            uint32_t ExactBins = 1;
            uint32_t Materials = 0;
            uint64_t Serial = 0;
            bool Available = false, Failed = false;
        };

        State& Data()
        {
            static State state;
            return state;
        }

        Frame& Current()
        {
            return Data().Frames.at(Data().FrameIndex);
        }

        void Check(HRESULT result)
        {
            if (FAILED(result))
            {
                throw std::runtime_error("Virtual Geometry material bin allocation/pipeline failed");
            }
        }

        void InitializeIndirect(ID3D12Device* device, State& state)
        {
            // Extra transitions/ExecuteIndirect cost can outweigh sparse
            // dispatch savings. Keep the measured baseline as the default.
            static const bool requested = ReadEnvironmentFlagOnce("DX12_VG_INDIRECT_BIN_DISPATCH");
            if (!requested)
            {
                return;
            }

            const auto initialize = [&]() {
                ComPtr<ID3DBlob> shader;
                if (FAILED(D3DReadFileToBlob(L"shader/hlsl/build/VirtualGeometryBinsResetIndirectCS.cso", &shader)))
                {
                    return false;
                }
                D3D12_COMPUTE_PIPELINE_STATE_DESC pso{};
                pso.pRootSignature = state.Root.Get();
                pso.CS = {shader->GetBufferPointer(), shader->GetBufferSize()};
                ComPtr<ID3D12PipelineState> reset;
                if (FAILED(PersistentPsoCache::Compute(device, pso, reset)))
                {
                    return false;
                }
                D3D12_INDIRECT_ARGUMENT_DESC argument{};
                argument.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH;
                D3D12_COMMAND_SIGNATURE_DESC desc{};
                desc.ByteStride = sizeof(D3D12_DISPATCH_ARGUMENTS);
                desc.NumArgumentDescs = 1;
                desc.pArgumentDescs = &argument;
                if (FAILED(device->CreateCommandSignature(&desc, nullptr, IID_PPV_ARGS(&state.DispatchSignature))))
                {
                    return false;
                }
                state.ResetIndirect = std::move(reset);
                return true;
            };
            WriteGraphicsLog(initialize() ? "Native material bins: indirect count/scatter available\n"
                                          : "Native material bins: indirect reset/signature unavailable; using direct dispatch\n");
        }

        void Initialize()
        {
            auto& state = Data();
            if (state.Scatter)
            {
                return;
            }
            CD3DX12_ROOT_PARAMETER parameters[8];
            parameters[0].InitAsShaderResourceView(0);
            parameters[1].InitAsShaderResourceView(1);
            for (uint32_t index = 0; index < 4; ++index)
            {
                parameters[2 + index].InitAsUnorderedAccessView(index);
            }
            parameters[6].InitAsConstants(4, 0);
            parameters[7].InitAsShaderResourceView(2); // 専用 PSO のマテリアル表（t2）
            CD3DX12_ROOT_SIGNATURE_DESC description(8, parameters);
            ComPtr<ID3DBlob> blob, error;
            Check(D3D12SerializeRootSignature(&description, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &error));
            auto* device = GraphicsDevice::GetDevice();
            Check(PersistentPsoCache::CreateRootSignature(device, 0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                              IID_PPV_ARGS(&state.Root)));
            auto pipeline = [&](const char* path, ComPtr<ID3D12PipelineState>& output) {
                ComPtr<ID3DBlob> shader;
                ShaderDescription input{};
                input.csoPath = path;
                input.ppBlob = shader.GetAddressOf();
                if (!ShaderPipelines::LoadShaderBlob(input))
                {
                    throw std::runtime_error(path);
                }
                D3D12_COMPUTE_PIPELINE_STATE_DESC desc{};
                desc.pRootSignature = state.Root.Get();
                desc.CS = {shader->GetBufferPointer(), shader->GetBufferSize()};
                Check(PersistentPsoCache::Compute(device, desc, output));
            };
            pipeline("shader/hlsl/build/VirtualGeometryBinsResetCS.cso", state.Reset);
            pipeline("shader/hlsl/build/VirtualGeometryBinsCountCS.cso", state.Count);
            pipeline("shader/hlsl/build/VirtualGeometryBinsPrefixCS.cso", state.Prefix);
            pipeline("shader/hlsl/build/VirtualGeometryBinsScatterCS.cso", state.Scatter);
            InitializeIndirect(device, state);
            const bool useSm610 = GraphicsDevice::GetFeatureCapabilities().ShaderModel610;
            if (useSm610)
            {
                ComPtr<ID3DBlob> sm610Shader, sm610Errors;
                const D3D_SHADER_MACRO sm610Defines[] = {{"USE_SM610", "1"}, {nullptr, nullptr}};
                const HRESULT sm610Compiled = DxcCompileFromFileCompat(
                    L"shader/hlsl/VirtualGeometryBinningCS.hlsl", sm610Defines, D3D_COMPILE_STANDARD_FILE_INCLUDE,
                    "Prefix", "cs_6_10", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &sm610Shader, &sm610Errors);
                if (SUCCEEDED(sm610Compiled) && sm610Shader)
                {
                    D3D12_COMPUTE_PIPELINE_STATE_DESC sm610Desc{};
                    sm610Desc.pRootSignature = state.Root.Get();
                    sm610Desc.CS = {sm610Shader->GetBufferPointer(), sm610Shader->GetBufferSize()};
                    ComPtr<ID3D12PipelineState> sm610Prefix;
                    if (SUCCEEDED(PersistentPsoCache::Compute(device, sm610Desc, sm610Prefix)))
                    {
                        state.Prefix = std::move(sm610Prefix);
                        WriteGraphicsLog("Native material bins: Prefix upgraded to SM 6.10 Group Wave Index scan\n");
                    }
                }
            }
            {
                auto compileSpecialized = [&](bool sm610) -> bool {
                    ComPtr<ID3DBlob> shader, errors;
                    const D3D_SHADER_MACRO defines610[] = {
                        {"VG_SPECIALIZED_BINNING", "1"}, {"USE_SM610", "1"}, {nullptr, nullptr}};
                    const D3D_SHADER_MACRO defines65[] = {{"VG_SPECIALIZED_BINNING", "1"}, {nullptr, nullptr}};
                    const HRESULT compiled = DxcCompileFromFileCompat(
                        L"shader/hlsl/VirtualGeometryBinningCS.hlsl", sm610 ? defines610 : defines65,
                        D3D_COMPILE_STANDARD_FILE_INCLUDE, "Prefix", sm610 ? "cs_6_10" : "cs_6_5",
                        D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &shader, &errors);
                    if (FAILED(compiled) || !shader)
                    {
                        if (!sm610)
                        {
                            WriteGraphicsLog("Native material bins: specialized prefix unavailable: %s\n",
                                             errors ? static_cast<const char*>(errors->GetBufferPointer()) : "");
                        }
                        return false;
                    }
                    D3D12_COMPUTE_PIPELINE_STATE_DESC desc{};
                    desc.pRootSignature = state.Root.Get();
                    desc.CS = {shader->GetBufferPointer(), shader->GetBufferSize()};
                    if (FAILED(PersistentPsoCache::Compute(device, desc, state.SpecializedPrefix)))
                    {
                        state.SpecializedPrefix.Reset();
                        return false;
                    }
                    return true;
                };
                if (!useSm610 || !compileSpecialized(true))
                {
                    compileSpecialized(false);
                }
            }
        }

        RenderGraph::ResourceHandle Import(RenderGraph& graph, const char* name, GpuSceneBuffer& buffer,
                                           D3D12_RESOURCE_STATES final)
        {
            auto existing = graph.FindImportedResource(buffer.Resource());
            if (existing.IsValid())
            {
                return existing;
            }
            RenderGraph::ImportedResource resource{};
            resource.Name = name;
            resource.Resource = buffer.Resource();
            resource.InitialState = buffer.State;
            resource.FinalState = final;
            resource.HasFinalState = true;
            buffer.State = final;
            return graph.ImportResource(resource);
        }

        void Bind(ID3D12GraphicsCommandList* commands, VirtualGeometryTraversal::RasterPhase phase)
        {
            auto& state = Data();
            auto& frame = Current();
            commands->SetComputeRootSignature(state.Root.Get());
            commands->SetComputeRootShaderResourceView(
                0, VirtualGeometryTraversal::VisibleBuffer(phase).Resource()->GetGPUVirtualAddress());
            commands->SetComputeRootShaderResourceView(
                1, VirtualGeometryTraversal::CounterBuffer(phase).Resource()->GetGPUVirtualAddress() +
                       VirtualGeometryTraversal::CounterOffset(phase));
            GpuSceneBuffer* outputs[] = {&frame.Bins, &frame.Visible, &frame.Arguments, &frame.Counters};
            for (uint32_t index = 0; index < 4; ++index)
            {
                commands->SetComputeRootUnorderedAccessView(2 + index,
                                                            outputs[index]->Resource()->GetGPUVirtualAddress());
            }
            const uint32_t constants[] = {state.Capacity, state.ExactBins, state.Materials, 0};
            commands->SetComputeRoot32BitConstants(6, 4, constants, 0);
            // 表を読むのは専用 PSO のビンを分ける Prefix だけ。それ以外のパスにも有効なアドレスを渡しておく
            if (state.SpecializedTable != 0)
            {
                commands->SetComputeRootShaderResourceView(7, state.SpecializedTable);
            }
            else
            {
                commands->SetComputeRootShaderResourceView(
                    7, VirtualGeometryTraversal::CounterBuffer(phase).Resource()->GetGPUVirtualAddress());
            }
        }

        void Poll()
        {
            auto& state = Data();
            uint64_t completed = GraphicsDevice::GetCompletedFence();
            for (auto& frame : state.Frames)
            {
                if (!frame.Fence || frame.Fence > completed)
                {
                    continue;
                }
                D3D12_RANGE range{0, 96};
                void* mapped = nullptr;
                Check(frame.Readback->Map(0, &range, &mapped));
                const auto* values = static_cast<const uint32_t*>(mapped);
                for (uint32_t phase = 0; phase < 3; ++phase)
                {
                    if ((frame.SampleMask & (1u << phase)) == 0 || frame.Serial <= state.SampleSerial[phase])
                    {
                        continue;
                    }
                    auto& sample = state.Stats.Phases[phase];
                    sample.ActiveBins = values[phase * 8];
                    sample.Clusters = values[phase * 8 + 1];
                    sample.OverflowClusters = values[phase * 8 + 2];
                    sample.InvalidMaterials = values[phase * 8 + 3];
                    sample.RejectedClusters = values[phase * 8 + 4] + values[phase * 8 + 6];
                    sample.HasSample = true;
                    if (sample.OverflowClusters && Data().Options.MaxMaterialBins < 65535u)
                    {
                        Data().Options.MaxMaterialBins = std::min(65535u, Data().Options.MaxMaterialBins * 2);
                    }
                    state.SampleSerial[phase] = frame.Serial;
                }
                D3D12_RANGE noWrite{0, 0};
                frame.Readback->Unmap(0, &noWrite);
                frame.Fence = 0;
            }
        }
    }

    Settings& GetSettings()
    {
        return Data().Options;
    }

    const Statistics& GetStatistics()
    {
        return Data().Stats;
    }

    const std::string& UnavailableReason()
    {
        return Data().Reason;
    }

    bool Active()
    {
        return Data().Available;
    }

    GpuSceneBuffer& VisibleBuffer()
    {
        return Current().Visible;
    }

    GpuSceneBuffer& ArgumentBuffer()
    {
        return Current().Arguments;
    }

    GpuSceneBuffer& CounterBuffer()
    {
        return Current().Counters;
    }

    uint32_t MaximumCommands()
    {
        return Data().ExactBins + 1;
    }

    void SetSpecializedMaterials(const std::vector<uint32_t>& materials)
    {
        Data().RequestedSpecialized = materials;
    }

    const std::vector<uint32_t>& SpecializedMaterials()
    {
        return Data().Specialized;
    }

    uint64_t SpecializedCommandOffset(uint32_t index)
    {
        return static_cast<uint64_t>(Data().ExactBins + 1 + index) * sizeof(IndirectCommand);
    }

    void BeginFrame(bool rasterAvailable, const char* bypassReason)
    {
        auto& state = Data();
        state.Available = false;
        state.Specialized.clear();
        state.SpecializedTable = 0;
        state.FrameIndex = GraphicsDevice::GetFrameIndex();
        ++state.Serial;
        Poll();
        if (!state.Options.Enabled)
        {
            state.Failed = false;
            state.Reason = "Disabled";
            return;
        }
        if (!rasterAvailable)
        {
            state.Reason = bypassReason ? bypassReason : "Binned raster shaders unavailable; using original dispatch";
            return;
        }
        if (state.Failed || !VirtualGeometryTraversal::Active() || !VirtualGeometryTraversal::GetSettings().Enabled)
        {
            return;
        }
        try
        {
            Initialize();
            auto& frame = Current();
            state.Options.MaxMaterialBins = std::clamp(state.Options.MaxMaterialBins, 1u, 65535u);
            state.Materials = GpuScene::Statistics().Materials;
            state.ExactBins = std::min(std::max(1u, state.Materials), state.Options.MaxMaterialBins);
            // 各フェーズのカットは、事前に容量を確保した完全な常駐カットの部分集合になる。
            state.Capacity = std::min(4000000u, VirtualGeometryTraversal::VisibleBuffer().Capacity());
            auto ensure = [&](GpuSceneBuffer& buffer, uint32_t count, uint32_t stride) {
                buffer.BeginFrame(state.FrameIndex);
                buffer.Ensure(GraphicsDevice::GetDevice(), count, stride, state.FrameIndex, L"Native material bins",
                              true);
            };
            ensure(frame.Bins, state.ExactBins + 1, 16);
            ensure(frame.Visible, state.Capacity, 16);
            ensure(frame.Arguments, state.ExactBins + 1 + MaxSpecializedMaterials, sizeof(IndirectCommand));
            // 専用 PSO で描くマテリアル（正確なビンを持つものだけ、最大 MaxSpecializedMaterials 個）
            if (state.SpecializedPrefix)
            {
                for (const uint32_t material : state.RequestedSpecialized)
                {
                    if (material < state.ExactBins && state.Specialized.size() < MaxSpecializedMaterials &&
                        std::find(state.Specialized.begin(), state.Specialized.end(), material) ==
                            state.Specialized.end())
                    {
                        state.Specialized.push_back(material);
                    }
                }
                if (!state.Specialized.empty())
                {
                    state.SpecializedTableScratch.assign(state.ExactBins, 0u);
                    for (uint32_t index = 0; index < state.Specialized.size(); ++index)
                    {
                        state.SpecializedTableScratch[state.Specialized[index]] = index + 1u;
                    }
                    state.SpecializedTable = MaterialGraphSpecialization::UploadTable(state.SpecializedTableScratch);
                    if (state.SpecializedTable == 0)
                    {
                        state.Specialized.clear(); // 表を置けない：分けずに従来どおり
                    }
                }
            }
            ensure(frame.Counters, 8, 4);
            if (state.ResetIndirect && state.DispatchSignature && !frame.TriedDispatchAllocation)
            {
                frame.TriedDispatchAllocation = true;
                auto heap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_DEFAULT);
                auto desc = CD3DX12_RESOURCE_DESC::Buffer(sizeof(D3D12_DISPATCH_ARGUMENTS),
                                                          D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
                if (FAILED(GraphicsDevice::GetDevice()->CreateCommittedResource(
                        &heap, D3D12_HEAP_FLAG_NONE, &desc, frame.DispatchState, nullptr,
                        IID_PPV_ARGS(&frame.DispatchArguments))))
                {
                    WriteGraphicsLog("Native material bins: arguments allocation failed; using direct dispatch\n");
                }
                else
                {
                    frame.DispatchArguments->SetName(L"Native material bin dispatch arguments");
                }
            }
            if (!frame.Readback)
            {
                auto heap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_READBACK);
                auto description = CD3DX12_RESOURCE_DESC::Buffer(96);
                Check(GraphicsDevice::GetDevice()->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &description,
                                                                           D3D12FixBufferState(&heap, &description, D3D12_RESOURCE_STATE_COPY_DEST), nullptr,
                                                                           IID_PPV_ARGS(&frame.Readback)));
            }
            frame.SampleMask = 0;
            state.Stats.BufferBytes = 0;
            for (const auto& item : state.Frames)
            {
                state.Stats.BufferBytes += item.Bins.MemoryBytes() + item.Visible.MemoryBytes() +
                                           item.Arguments.MemoryBytes() + item.Counters.MemoryBytes() +
                                           (item.Readback ? 96 : 0) +
                                           (item.DispatchArguments ? sizeof(D3D12_DISPATCH_ARGUMENTS) : 0);
            }
            state.Reason.clear();
            state.Available = true;
            if (!VirtualGeometryTraversal::TwoPassActive())
            {
                state.Stats.Phases[1] = {};
            }
            RenderProfiler::GeometryBinningStatistics sample{};
            for (uint32_t phase = 0; phase < 3; ++phase)
            {
                const auto& latest = state.Stats.Phases[phase];
                sample.ActiveBins[phase] = latest.ActiveBins;
                sample.Clusters[phase] = latest.Clusters;
                sample.OverflowClusters[phase] = latest.OverflowClusters;
                sample.InvalidMaterials[phase] = latest.InvalidMaterials;
                sample.HasSample[phase] = latest.HasSample;
            }
            sample.BufferBytes = state.Stats.BufferBytes;
            RenderProfiler::RecordGeometryBinning(sample);
        }
        catch (const std::exception& error)
        {
            state.Failed = true;
            state.Reason = error.what();
            WriteGraphicsLog("Native material binning unavailable; using original dispatch: %s\n", error.what());
        }
    }

    void Prepare(RenderGraph& graph, VirtualGeometryTraversal::RasterPhase phase)
    {
        if (!Active())
        {
            return;
        }
        auto& frame = Current();
        auto input = Import(graph, "Native bin input", VirtualGeometryTraversal::VisibleBuffer(phase),
                            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        auto count = Import(graph, "Native bin input count", VirtualGeometryTraversal::CounterBuffer(phase),
                            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        auto bins = Import(graph, "Native material ranges", frame.Bins, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        auto sorted = Import(graph, "Native material sorted clusters", frame.Visible,
                             D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        auto args = Import(graph, "Native material commands", frame.Arguments, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
        auto stats =
            Import(graph, "Native material bin counters", frame.Counters, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
        auto* dispatchBuffer = frame.DispatchArguments.Get();
        RenderGraph::ResourceHandle dispatchArgs;
        if (dispatchBuffer)
        {
            RenderGraph::ImportedResource resource{};
            resource.Name = "Native material bin dispatch arguments";
            resource.Resource = dispatchBuffer;
            resource.InitialState = frame.DispatchState;
            resource.HasFinalState = true;
            resource.FinalState = D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT;
            dispatchArgs = graph.ImportResource(resource);
            frame.DispatchState = resource.FinalState;
        }
        auto dispatchClusters = [dispatchBuffer](ID3D12GraphicsCommandList* list) {
            if (dispatchBuffer)
            {
                list->ExecuteIndirect(Data().DispatchSignature.Get(), 1, dispatchBuffer, 0, nullptr, 0);
            }
            else
            {
                list->Dispatch((Data().Capacity + 63) / 64, 1, 1);
            }
        };
        graph.AddPass(
            "Native material bin reset",
            [=](RenderGraph::PassBuilder& b) {
                b.Write(bins, D3D12_RESOURCE_STATE_UNORDERED_ACCESS)
                    .Write(stats, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                if (dispatchBuffer)
                {
                    b.Read(count, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)
                        .Write(dispatchArgs, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                }
            },
            [=](ID3D12GraphicsCommandList* list) {
                Bind(list, phase);
                if (dispatchBuffer)
                {
                    list->SetComputeRootUnorderedAccessView(4, dispatchBuffer->GetGPUVirtualAddress());
                    list->SetPipelineState(Data().ResetIndirect.Get());
                }
                else
                {
                    list->SetPipelineState(Data().Reset.Get());
                }
                list->Dispatch((std::max(8u, Data().ExactBins + 1) + 63) / 64, 1, 1);
            });
        graph.AddPass(
            "Native material bin count",
            [=](RenderGraph::PassBuilder& b) {
                b.Read(input, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)
                    .Read(count, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)
                    .ReadWrite(bins, D3D12_RESOURCE_STATE_UNORDERED_ACCESS)
                    .ReadWrite(stats, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                if (dispatchBuffer)
                {
                    b.Read(dispatchArgs, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
                }
            },
            [=](ID3D12GraphicsCommandList* list) {
                RenderProfiler::ScopedEvent profile("Native material bin count", list);
                Bind(list, phase);
                list->SetPipelineState(Data().Count.Get());
                dispatchClusters(list);
            });
        graph.AddPass(
            "Native material bin prefix and commands",
            [=](RenderGraph::PassBuilder& b) {
                b.ReadWrite(bins, D3D12_RESOURCE_STATE_UNORDERED_ACCESS)
                    .ReadWrite(stats, D3D12_RESOURCE_STATE_UNORDERED_ACCESS)
                    .Write(args, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            },
            [=](ID3D12GraphicsCommandList* list) {
                RenderProfiler::ScopedEvent profile("Native material bin prefix", list);
                Bind(list, phase);
                list->SetPipelineState(Data().Specialized.empty() ? Data().Prefix.Get()
                                                                  : Data().SpecializedPrefix.Get());
                list->Dispatch(1, 1, 1);
            });
        graph.AddPass(
            "Native material bin scatter",
            [=](RenderGraph::PassBuilder& b) {
                b.Read(input, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)
                    .Read(count, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)
                    .ReadWrite(bins, D3D12_RESOURCE_STATE_UNORDERED_ACCESS)
                    .Write(sorted, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                if (dispatchBuffer)
                {
                    b.Read(dispatchArgs, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
                }
            },
            [=](ID3D12GraphicsCommandList* list) {
                RenderProfiler::ScopedEvent profile("Native material bin scatter", list);
                Bind(list, phase);
                list->SetPipelineState(Data().Scatter.Get());
                dispatchClusters(list);
            });
        auto* target = &frame;
        uint32_t phaseIndex = uint32_t(phase);
        uint64_t serial = Data().Serial;
        graph.AddPass(
            "Native material bin feedback",
            [=](RenderGraph::PassBuilder& b) {
                b.Read(stats, D3D12_RESOURCE_STATE_COPY_SOURCE);
            },
            [=](ID3D12GraphicsCommandList* list) {
                list->CopyBufferRegion(target->Readback.Get(), uint64_t(phaseIndex) * 32, target->Counters.Resource(),
                                       0, 32);
                target->Fence = GraphicsDevice::GetPendingSubmissionFence();
                target->Serial = serial;
                target->SampleMask |= 1u << phaseIndex;
            });
    }

    void Shutdown()
    {
        Data() = {};
    }
} // 名前空間 VirtualGeometryBinning の終わり。

