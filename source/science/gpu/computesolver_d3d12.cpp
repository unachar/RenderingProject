#include "pch.h"
#include "computesolver.h"

#include "graphicsdevice.h"
#include "graphicslog.h"
#include "science/gpu/transportreference.h"
#include "science/physics/electromagnetics.h"
#include "science/core/unitsystem.h"

#include <chrono>
#include <future>
#include "persistentpsocache.h"

namespace Science
{
    namespace
    {
        constexpr wchar_t kShaderPath[] = L"shader/hlsl/build/ScienceTransportCS.cso";
        constexpr UINT kThreadGroup = 4;

        struct TransportConstants
        {
            UINT SizeX, SizeY, SizeZ;
            UINT Mode;
            float TimeStep;
            float CellMeters;
            float Diffusivity;
            float Padding;
        };
        static_assert(sizeof(TransportConstants) == 32);

        struct Pipeline
        {
            ComPtr<ID3D12RootSignature> Root;
            ComPtr<ID3D12PipelineState> State;
            ComPtr<ID3D12CommandQueue> Queue;
            ComPtr<ID3D12Fence> Fence;
            UINT64 FenceValue = 0;
        };

        Pipeline& State()
        {
            static Pipeline pipeline;
            return pipeline;
        }

        std::future<GpuTransportComparison>& ComparisonJob()
        {
            static std::future<GpuTransportComparison> job;
            return job;
        }

        std::string CreatePipeline(ID3D12Device* device, Pipeline& pipeline, const wchar_t* shaderPath,
                                   bool hasReadout = false)
        {
            if (pipeline.State && pipeline.Queue && pipeline.Fence)
            {
                return {};
            }
            D3D12_ROOT_PARAMETER parameters[4]{};
            parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
            parameters[0].Constants = {0, 0, sizeof(TransportConstants) / 4};
            parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
            parameters[1].Descriptor = {0, 0};
            parameters[2].ParameterType = hasReadout ? D3D12_ROOT_PARAMETER_TYPE_UAV : D3D12_ROOT_PARAMETER_TYPE_SRV;
            parameters[2].Descriptor = {1, 0};
            parameters[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
            parameters[3].Descriptor = {0, 0};
            for (auto& parameter : parameters)
            {
                parameter.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            }
            D3D12_ROOT_SIGNATURE_DESC desc{};
            desc.NumParameters = 4;
            desc.pParameters = parameters;
            ComPtr<ID3DBlob> blob, errors;
            if (FAILED(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &errors)) ||
                FAILED(PersistentPsoCache::CreateRootSignature(device, 0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                                   IID_PPV_ARGS(&pipeline.Root))))
            {
                return "ルートシグネチャを作れません";
            }
            ComPtr<ID3DBlob> shader;
            if (FAILED(D3DReadFileToBlob(shaderPath, &shader)))
            {
                return "科学計算シェーダーを読めません";
            }
            D3D12_COMPUTE_PIPELINE_STATE_DESC pso{};
            pso.pRootSignature = pipeline.Root.Get();
            pso.CS = {shader->GetBufferPointer(), shader->GetBufferSize()};
            if (FAILED(PersistentPsoCache::Compute(device, pso, pipeline.State)))
            {
                return "計算パイプラインを作れません";
            }
            // 描画のキューとは別の計算キュー（Async Compute）
            D3D12_COMMAND_QUEUE_DESC queue{};
            queue.Type = D3D12_COMMAND_LIST_TYPE_COMPUTE;
            if (FAILED(device->CreateCommandQueue(&queue, IID_PPV_ARGS(&pipeline.Queue))) ||
                FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&pipeline.Fence))))
            {
                return "計算キューを作れません";
            }
            pipeline.Queue->SetName(L"Science Compute Queue");
            return {};
        }

        ComPtr<ID3D12Resource> CreateBuffer(ID3D12Device* device, UINT64 bytes, D3D12_HEAP_TYPE heapType,
                                            D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES state)
        {
            D3D12_HEAP_PROPERTIES heap{};
            heap.Type = heapType;
            D3D12_RESOURCE_DESC desc{};
            desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
            desc.Width = bytes;
            desc.Height = 1;
            desc.DepthOrArraySize = 1;
            desc.MipLevels = 1;
            desc.SampleDesc.Count = 1;
            desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
            desc.Flags = flags;
            ComPtr<ID3D12Resource> buffer;
            if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, state, nullptr,
                                                       IID_PPV_ARGS(&buffer))))
            {
                return nullptr;
            }
            return buffer;
        }

        D3D12_RESOURCE_BARRIER Transition(ID3D12Resource* resource, D3D12_RESOURCE_STATES before,
                                          D3D12_RESOURCE_STATES after)
        {
            D3D12_RESOURCE_BARRIER barrier{};
            barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            barrier.Transition.pResource = resource;
            barrier.Transition.StateBefore = before;
            barrier.Transition.StateAfter = after;
            barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            return barrier;
        }

        constexpr UINT ElectricSide = ComputeSolver::ElectricGridSide;
        constexpr UINT ElectricGroups = ElectricSide / 8;
        constexpr UINT PreviewSide = ElectricSide / 2;
        constexpr size_t PreviewValues = PreviewSide * PreviewSide;
        constexpr size_t EnergyValues = ElectricGroups * ElectricGroups;
        constexpr UINT64 ReadoutBytes = (PreviewValues + EnergyValues) * sizeof(float);
        static_assert(ElectricSide % 8 == 0);

        struct ElectricConstants
        {
            UINT Width, SourceIndex, Reset, Preview;
            float SourceAmplitude, HScale, EScale, Padding;
        };
        static_assert(sizeof(ElectricConstants) == sizeof(TransportConstants));

        // Used only by the field solver's worker. Resources survive between batches and remain on the GPU.
        struct ElectricPipeline
        {
            Pipeline Compute;
            ComPtr<ID3D12CommandAllocator> Allocator;
            ComPtr<ID3D12GraphicsCommandList> List;
            std::array<ComPtr<ID3D12Resource>, 2> Fields;
            ComPtr<ID3D12Resource> Readout;
            ComPtr<ID3D12Resource> Readback;
            UINT Current = 0;
            double Seconds = 0.0;
            double Energy = 0.0;
            std::shared_ptr<const FieldSlice> Latest;
            bool Initialized = false;
            bool Validated = false;
        };

        ElectricPipeline& ElectricState()
        {
            static ElectricPipeline state;
            return state;
        }

        bool InitializeElectric(ID3D12Device* device, ElectricPipeline& state)
        {
            if (state.List)
            {
                return true;
            }
            if (!device ||
                !CreatePipeline(device, state.Compute, L"shader/hlsl/build/ScienceElectromagneticsCS.cso", true).empty())
            {
                return false;
            }
            for (auto& field : state.Fields)
            {
                field = CreateBuffer(device, ElectricSide * ElectricSide * 3 * sizeof(float), D3D12_HEAP_TYPE_DEFAULT,
                                     D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
            }
            state.Readout = CreateBuffer(device, ReadoutBytes, D3D12_HEAP_TYPE_DEFAULT,
                                         D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
            state.Readback = CreateBuffer(device, ReadoutBytes, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_FLAG_NONE,
                                          D3D12_RESOURCE_STATE_COPY_DEST);
            if (!state.Fields[0] || !state.Fields[1] || !state.Readout || !state.Readback ||
                FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_COMPUTE, IID_PPV_ARGS(&state.Allocator))) ||
                FAILED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_COMPUTE, state.Allocator.Get(),
                                                 state.Compute.State.Get(), IID_PPV_ARGS(&state.List))))
            {
                return false;
            }
            return SUCCEEDED(state.List->Close());
        }

        bool ElectricMatchesCpu(const FieldSlice& preview, double energy, int steps, double cellMeters, double omega,
                                double startSeconds)
        {
            ElectromagneticField reference(ElectricSide, ElectricSide, cellMeters);
            for (int i = 0; i < steps; ++i)
            {
                reference.AddSoftSource(ElectricSide / 3, ElectricSide / 2,
                                        std::sin(omega * (startSeconds + reference.TimeSeconds())));
                reference.Step();
            }
            double peak = 0.0;
            double error = 0.0;
            for (UINT y = 0; y < PreviewSide; ++y)
            {
                for (UINT x = 0; x < PreviewSide; ++x)
                {
                    const double expected = reference.ElectricField(2 * x + 1, 2 * y + 1);
                    peak = std::max(peak, std::abs(expected));
                    error = std::max(error, std::abs(preview.At(x, y) - expected));
                }
            }
            const double referenceEnergy = reference.Energy();
            const double energyError = std::abs(energy - referenceEnergy) / std::max(referenceEnergy, 1.0e-30);
            const bool passed = error <= std::max(peak, 1.0e-6) * 2.0e-4 && energyError <= 2.0e-4;
            WriteGraphicsLog("Science FDTD GPU/CPU %s: steps=%d, max field error=%.3e, relative energy error=%.3e\n",
                             passed ? "PASS" : "FAIL", steps, error, energyError);
            return passed;
        }
    }

    bool ComputeSolver::AdvanceElectricField(int steps, double cellMeters, double frequencyHz, bool reset,
                                             std::shared_ptr<const FieldSlice>& preview, double& seconds, double& energy)
    {
        static const bool forceCpu = [] {
            char value[8]{};
            return GetEnvironmentVariableA("DX12_SCIENCE_CPU_FIELD", value, sizeof(value)) && atoi(value) != 0;
        }();
        if (forceCpu)
        {
            return false;
        }
        ElectricPipeline& state = ElectricState();
        if (reset)
        {
            state.Initialized = false;
            state.Seconds = 0.0;
            state.Energy = 0.0;
            state.Latest.reset();
        }
        if (steps == 0 && state.Latest)
        {
            preview = state.Latest;
            seconds = state.Seconds;
            energy = state.Energy;
            return true;
        }
        auto output = std::make_shared<FieldSlice>();
        output->Name = "電場 E_z";
        output->Unit = "V/m";
        output->Width = PreviewSide;
        output->Height = PreviewSide;
        output->Signed = true;
        if (steps == 0)
        {
            output->Values.resize(PreviewValues);
            state.Latest = std::move(output);
            preview = state.Latest;
            seconds = energy = 0.0;
            return true;
        }
        if (!InitializeElectric(GraphicsDevice::GetDevice(), state) || FAILED(state.Allocator->Reset()) ||
            FAILED(state.List->Reset(state.Allocator.Get(), state.Compute.State.Get())))
        {
            return false;
        }

        auto* list = state.List.Get();
        constexpr auto common = D3D12_RESOURCE_STATE_COMMON;
        constexpr auto shaderRead = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        constexpr auto unordered = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        constexpr auto copySource = D3D12_RESOURCE_STATE_COPY_SOURCE;
        UINT current = state.Current;
        const auto begin = std::array{Transition(state.Fields[current].Get(), common, shaderRead),
                                      Transition(state.Fields[1 - current].Get(), common, unordered),
                                      Transition(state.Readout.Get(), common, unordered)};
        list->ResourceBarrier(static_cast<UINT>(begin.size()), begin.data());
        list->SetComputeRootSignature(state.Compute.Root.Get());
        list->SetComputeRootUnorderedAccessView(2, state.Readout->GetGPUVirtualAddress());

        constexpr double lightSpeed = ElectromagneticField::SpeedOfLight;
        const double timeStep = 0.5 * cellMeters / lightSpeed;
        const double omega = 2.0 * Units::Pi * frequencyHz;
        double elapsed = state.Seconds;
        ElectricConstants constants{ElectricSide, ElectricSide / 2 * ElectricSide + ElectricSide / 3, 0, 0, 0.0f,
                                    static_cast<float>(timeStep / (ElectromagneticField::VacuumPermeability * cellMeters)),
                                    static_cast<float>(timeStep / (ElectromagneticField::VacuumPermittivity * cellMeters)),
                                    0.0f};
        const auto dispatch = [&] {
            list->SetComputeRoot32BitConstants(0, sizeof(constants) / 4, &constants, 0);
            list->SetComputeRootShaderResourceView(1, state.Fields[current]->GetGPUVirtualAddress());
            list->SetComputeRootUnorderedAccessView(3, state.Fields[1 - current]->GetGPUVirtualAddress());
            list->Dispatch(ElectricGroups, ElectricGroups, 1);
        };
        for (int i = 0; i < steps; ++i)
        {
            constants.Reset = !state.Initialized && i == 0;
            constants.SourceAmplitude = static_cast<float>(std::sin(omega * elapsed));
            dispatch();
            const auto swap = std::array{Transition(state.Fields[current].Get(), shaderRead, unordered),
                                         Transition(state.Fields[1 - current].Get(), unordered, shaderRead)};
            list->ResourceBarrier(static_cast<UINT>(swap.size()), swap.data());
            current = 1 - current;
            elapsed += timeStep;
        }
        constants.Preview = 1;
        dispatch();
        const auto beforeCopy = Transition(state.Readout.Get(), unordered, copySource);
        list->ResourceBarrier(1, &beforeCopy);
        list->CopyBufferRegion(state.Readback.Get(), 0, state.Readout.Get(), 0, ReadoutBytes);
        const auto finish = std::array{Transition(state.Fields[current].Get(), shaderRead, common),
                                       Transition(state.Fields[1 - current].Get(), unordered, common),
                                       Transition(state.Readout.Get(), copySource, common)};
        list->ResourceBarrier(static_cast<UINT>(finish.size()), finish.data());
        if (FAILED(list->Close()))
        {
            return false;
        }

        HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!event)
        {
            return false;
        }
        ID3D12CommandList* lists[] = {list};
        state.Compute.Queue->ExecuteCommandLists(1, lists);
        const UINT64 fence = ++state.Compute.FenceValue;
        const bool completed = SUCCEEDED(state.Compute.Queue->Signal(state.Compute.Fence.Get(), fence)) &&
                               SUCCEEDED(state.Compute.Fence->SetEventOnCompletion(fence, event)) &&
                               WaitForSingleObject(event, INFINITE) == WAIT_OBJECT_0 &&
                               state.Compute.Fence->GetCompletedValue() != UINT64_MAX;
        CloseHandle(event);
        if (!completed)
        {
            return false;
        }

        const D3D12_RANGE readRange{0, ReadoutBytes};
        void* mapped = nullptr;
        if (FAILED(state.Readback->Map(0, &readRange, &mapped)))
        {
            return false;
        }
        const auto* values = static_cast<const float*>(mapped);
        output->Values.assign(values, values + PreviewValues);
        double sum = 0.0;
        for (size_t i = 0; i < EnergyValues; ++i)
        {
            sum += values[PreviewValues + i];
        }
        const D3D12_RANGE noWrite{0, 0};
        state.Readback->Unmap(0, &noWrite);
        energy = 0.5 * sum * cellMeters * cellMeters;
        if (!std::isfinite(energy) || std::any_of(output->Values.begin(), output->Values.end(),
                                                 [](float value) { return !std::isfinite(value); }))
        {
            return false;
        }
        if (!state.Validated && energy > 0.0)
        {
            if (!ElectricMatchesCpu(*output, energy, steps, cellMeters, omega, state.Seconds))
            {
                return false;
            }
            state.Validated = true;
        }
        state.Current = current;
        state.Seconds = elapsed;
        state.Energy = energy;
        state.Latest = std::move(output);
        state.Initialized = true;
        seconds = elapsed;
        preview = state.Latest;
        return true;
    }

    GpuTransportComparison ComputeSolver::RunTransportComparison()
    {
        GpuTransportComparison result;
        ID3D12Device* device = GraphicsDevice::GetDevice();
        if (!device)
        {
            result.Error = "GPU デバイスがありません";
            return result;
        }
        if (std::string error = CreatePipeline(device, State(), kShaderPath); !error.empty())
        {
            result.Error = error;
            return result;
        }
        Pipeline& pipeline = State();
        const TransportProblem problem = TransportProblem::Make();
        const size_t count = problem.Grid.Count();
        const UINT64 fieldBytes = count * sizeof(float);
        const UINT64 velocityBytes = count * sizeof(float) * 3;

        const auto uav = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        ComPtr<ID3D12Resource> fields[2] = {
            CreateBuffer(device, fieldBytes, D3D12_HEAP_TYPE_DEFAULT, uav, D3D12_RESOURCE_STATE_COMMON),
            CreateBuffer(device, fieldBytes, D3D12_HEAP_TYPE_DEFAULT, uav, D3D12_RESOURCE_STATE_COMMON)};
        ComPtr<ID3D12Resource> velocity =
            CreateBuffer(device, velocityBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COMMON);
        ComPtr<ID3D12Resource> upload = CreateBuffer(device, fieldBytes + velocityBytes, D3D12_HEAP_TYPE_UPLOAD,
                                                     D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ);
        ComPtr<ID3D12Resource> readback = CreateBuffer(device, fieldBytes + 2 * sizeof(UINT64), D3D12_HEAP_TYPE_READBACK,
                                                       D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
        if (!fields[0] || !fields[1] || !velocity || !upload || !readback)
        {
            result.Error = "バッファを作れません";
            return result;
        }
        {
            void* mapped = nullptr;
            if (FAILED(upload->Map(0, nullptr, &mapped)))
            {
                result.Error = "アップロード用バッファを書き込めません";
                return result;
            }
            std::memcpy(mapped, problem.Initial.data(), fieldBytes);
            std::memcpy(static_cast<char*>(mapped) + fieldBytes, problem.Velocity.data(), velocityBytes);
            upload->Unmap(0, nullptr);
        }

        D3D12_QUERY_HEAP_DESC queryDesc{};
        queryDesc.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
        queryDesc.Count = 2;
        ComPtr<ID3D12QueryHeap> queries;
        device->CreateQueryHeap(&queryDesc, IID_PPV_ARGS(&queries));

        ComPtr<ID3D12CommandAllocator> allocator;
        ComPtr<ID3D12GraphicsCommandList> list;
        if (FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_COMPUTE, IID_PPV_ARGS(&allocator))) ||
            FAILED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_COMPUTE, allocator.Get(), nullptr,
                                             IID_PPV_ARGS(&list))))
        {
            result.Error = "コマンドリストを作れません";
            return result;
        }

        list->CopyBufferRegion(fields[0].Get(), 0, upload.Get(), 0, fieldBytes);
        list->CopyBufferRegion(velocity.Get(), 0, upload.Get(), fieldBytes, velocityBytes);
        const auto shaderRead = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        const auto unordered = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        D3D12_RESOURCE_BARRIER setup[] = {
            Transition(fields[0].Get(), D3D12_RESOURCE_STATE_COPY_DEST, shaderRead),
            Transition(velocity.Get(), D3D12_RESOURCE_STATE_COPY_DEST, shaderRead),
            Transition(fields[1].Get(), D3D12_RESOURCE_STATE_COMMON, unordered)};
        list->ResourceBarrier(3, setup);

        list->SetComputeRootSignature(pipeline.Root.Get());
        list->SetPipelineState(pipeline.State.Get());
        list->SetComputeRootShaderResourceView(2, velocity->GetGPUVirtualAddress());
        if (queries)
        {
            list->EndQuery(queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0);
        }
        const auto& grid = problem.Grid;
        const UINT groupsX = (grid.SizeX + kThreadGroup - 1) / kThreadGroup;
        const UINT groupsY = (grid.SizeY + kThreadGroup - 1) / kThreadGroup;
        const UINT groupsZ = (grid.SizeZ + kThreadGroup - 1) / kThreadGroup;
        int current = 0; // 読む側
        for (int step = 0; step < problem.Steps; ++step)
        {
            for (UINT mode = 0; mode < 2; ++mode)
            {
                const TransportConstants constants{static_cast<UINT>(grid.SizeX), static_cast<UINT>(grid.SizeY),
                                                   static_cast<UINT>(grid.SizeZ),    mode,
                                                   problem.TimeStep,                 grid.CellMeters,
                                                   problem.Diffusivity,              0.0f};
                list->SetComputeRoot32BitConstants(0, sizeof(constants) / 4, &constants, 0);
                list->SetComputeRootShaderResourceView(1, fields[current]->GetGPUVirtualAddress());
                list->SetComputeRootUnorderedAccessView(3, fields[1 - current]->GetGPUVirtualAddress());
                list->Dispatch(groupsX, groupsY, groupsZ);
                // 書いた側を次の入力に、読んだ側を次の出力にする。
                D3D12_RESOURCE_BARRIER swap[] = {Transition(fields[1 - current].Get(), unordered, shaderRead),
                                                 Transition(fields[current].Get(), shaderRead, unordered)};
                list->ResourceBarrier(2, swap);
                current = 1 - current;
            }
        }
        if (queries)
        {
            list->EndQuery(queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 1);
            list->ResolveQueryData(queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0, 2, readback.Get(), fieldBytes);
        }
        D3D12_RESOURCE_BARRIER copy = Transition(fields[current].Get(), shaderRead, D3D12_RESOURCE_STATE_COPY_SOURCE);
        list->ResourceBarrier(1, &copy);
        list->CopyBufferRegion(readback.Get(), 0, fields[current].Get(), 0, fieldBytes);
        if (FAILED(list->Close()))
        {
            result.Error = "コマンドリストを閉じられません";
            return result;
        }
        ID3D12CommandList* lists[] = {list.Get()};
        pipeline.Queue->ExecuteCommandLists(1, lists);
        const UINT64 fence = ++pipeline.FenceValue;
        pipeline.Queue->Signal(pipeline.Fence.Get(), fence);
        if (pipeline.Fence->GetCompletedValue() < fence)
        {
            HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            pipeline.Fence->SetEventOnCompletion(fence, event);
            WaitForSingleObject(event, 10000);
            CloseHandle(event);
        }
        if (pipeline.Fence->GetCompletedValue() < fence)
        {
            result.Error = "GPU の完了を待ちきれませんでした";
            return result;
        }

        const auto cpuStart = std::chrono::steady_clock::now();
        const std::vector<float> reference = problem.SolveOnCpu();
        result.CpuMilliseconds =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - cpuStart).count();

        void* mapped = nullptr;
        if (FAILED(readback->Map(0, nullptr, &mapped)))
        {
            result.Error = "結果を読み出せません";
            return result;
        }
        const float* gpu = static_cast<const float*>(mapped);
        for (size_t index = 0; index < count; ++index)
        {
            result.MaxAbsoluteDifference =
                std::max(result.MaxAbsoluteDifference, std::fabs(double(gpu[index]) - double(reference[index])));
            result.MaxValue = std::max(result.MaxValue, double(reference[index]));
            result.GpuTotal += gpu[index];
            result.CpuTotal += reference[index];
        }
        if (queries)
        {
            UINT64 timestamps[2];
            std::memcpy(timestamps, static_cast<const char*>(mapped) + fieldBytes, sizeof(timestamps));
            UINT64 frequency = 0;
            if (SUCCEEDED(pipeline.Queue->GetTimestampFrequency(&frequency)) && frequency > 0)
            {
                result.GpuMilliseconds = 1000.0 * double(timestamps[1] - timestamps[0]) / double(frequency);
            }
        }
        readback->Unmap(0, nullptr);
        result.Ran = true;
        result.Steps = problem.Steps;
        result.Cells = static_cast<int>(count);
        return result;
    }

    void ComputeSolver::RequestTransportComparison()
    {
        auto& job = ComparisonJob();
        if (!job.valid())
        {
            job = std::async(std::launch::async, &ComputeSolver::RunTransportComparison);
        }
    }

    bool ComputeSolver::TransportComparisonPending()
    {
        return ComparisonJob().valid();
    }

    bool ComputeSolver::PollTransportComparison(GpuTransportComparison& result)
    {
        auto& job = ComparisonJob();
        if (!job.valid() || job.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
        {
            return false;
        }
        try
        {
            result = job.get();
        }
        catch (const std::exception& error)
        {
            result = {};
            result.Ran = true;
            result.Error = error.what();
        }
        return true;
    }

    void ComputeSolver::Shutdown()
    {
        // The worker owns the compute queue, fence and readback until it finishes.
        ComparisonJob() = {};
        ElectricState() = {};
        Pipeline& pipeline = State();
        if (pipeline.Queue && pipeline.Fence)
        {
            const UINT64 fence = ++pipeline.FenceValue;
            pipeline.Queue->Signal(pipeline.Fence.Get(), fence);
            if (pipeline.Fence->GetCompletedValue() < fence)
            {
                HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
                pipeline.Fence->SetEventOnCompletion(fence, event);
                WaitForSingleObject(event, 5000);
                CloseHandle(event);
            }
        }
        pipeline = Pipeline{};
    }
}
