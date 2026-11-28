#include "pch.h"
#include "computesolver.h"

#include "graphicsdevice.h"
#include "science/gpu/transportreference.h"

#include <chrono>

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

        std::string CreatePipeline(ID3D12Device* device)
        {
            Pipeline& pipeline = State();
            if (pipeline.State)
            {
                return {};
            }
            D3D12_ROOT_PARAMETER parameters[4]{};
            parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
            parameters[0].Constants = {0, 0, sizeof(TransportConstants) / 4};
            parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
            parameters[1].Descriptor = {0, 0};
            parameters[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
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
                FAILED(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                                   IID_PPV_ARGS(&pipeline.Root))))
            {
                return "ルートシグネチャを作れません";
            }
            ComPtr<ID3DBlob> shader;
            if (FAILED(D3DReadFileToBlob(kShaderPath, &shader)))
            {
                return "ScienceTransportCS.cso を読めません";
            }
            D3D12_COMPUTE_PIPELINE_STATE_DESC pso{};
            pso.pRootSignature = pipeline.Root.Get();
            pso.CS = {shader->GetBufferPointer(), shader->GetBufferSize()};
            if (FAILED(device->CreateComputePipelineState(&pso, IID_PPV_ARGS(&pipeline.State))))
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
        if (std::string error = CreatePipeline(device); !error.empty())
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

    void ComputeSolver::Shutdown()
    {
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
