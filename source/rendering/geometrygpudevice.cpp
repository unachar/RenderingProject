#include "pch.h"
#include "geometrygpudevice.h"
#include "envflags.h"
#include "geometrynodes/geometrygpu.h"
#include "graphicsdevice.h"
#include "graphicslog.h"
#include "procedural/noise.h"
#include <d3dcompiler.h>
#include <filesystem>
#include <mutex>

using namespace GeoNodes;

namespace
{
    constexpr uint32_t kMaxSrvs = 8, kMaxUavs = 4, kConstantRing = 256 * 1024;
    std::string g_Status = "使っていません（DX12_GEOMETRY_GPU=1 で有効）";

    class Buffer final : public GpuBuffer
    {
      public:
        ComPtr<ID3D12Resource> Resource;
        D3D12_RESOURCE_STATES State = D3D12_RESOURCE_STATE_COMMON;
        uint64_t Submission = 0; // State が有効な提出番号。提出が終わるとバッファは COMMON に戻る
    };

    class Device final : public GpuDevice
    {
      public:
        ~Device() override
        {
            if (m_Fence)
                Submit(true);
            if (m_Event)
                CloseHandle(m_Event);
        }

        bool Create(ID3D12Device* device, std::string& error)
        {
            m_Device = device;
            D3D12_COMMAND_QUEUE_DESC queue{};
            queue.Type = D3D12_COMMAND_LIST_TYPE_COMPUTE;
            m_Event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            if (!m_Event || FAILED(device->CreateCommandQueue(&queue, IID_PPV_ARGS(&m_Queue))) ||
                FAILED(device->CreateCommandAllocator(queue.Type, IID_PPV_ARGS(&m_Allocator))) ||
                FAILED(device->CreateCommandList(0, queue.Type, m_Allocator.Get(), nullptr, IID_PPV_ARGS(&m_List))) ||
                FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&m_Fence))))
                return error = "Compute キューを作れません", false;
            m_Queue->SetName(L"Geometry Graph Compute");

            CD3DX12_ROOT_PARAMETER parameters[1 + kMaxSrvs + kMaxUavs];
            parameters[0].InitAsConstantBufferView(0);
            for (uint32_t i = 0; i < kMaxSrvs; ++i)
                parameters[1 + i].InitAsShaderResourceView(i);
            for (uint32_t i = 0; i < kMaxUavs; ++i)
                parameters[1 + kMaxSrvs + i].InitAsUnorderedAccessView(i);
            const CD3DX12_ROOT_SIGNATURE_DESC description(_countof(parameters), parameters);
            ComPtr<ID3DBlob> blob, message;
            if (FAILED(D3D12SerializeRootSignature(&description, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &message)) ||
                FAILED(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&m_Root))))
                return error = "ルートシグネチャを作れません", false;
            for (size_t k = 0; k < m_Pipelines.size(); ++k)
            {
                const GpuKernelInfo& info = KernelInfo(static_cast<GpuKernel>(k));
                const std::string file = std::string("shader/hlsl/build/") + info.File + ".cso";
                ComPtr<ID3DBlob> code;
                if (info.Srvs > kMaxSrvs || info.Uavs > kMaxUavs || FAILED(D3DReadFileToBlob(std::filesystem::path(file).c_str(), &code)))
                    return error = "シェーダーがありません: " + file, false;
                D3D12_COMPUTE_PIPELINE_STATE_DESC pipeline{};
                pipeline.pRootSignature = m_Root.Get();
                pipeline.CS = {code->GetBufferPointer(), code->GetBufferSize()};
                if (FAILED(device->CreateComputePipelineState(&pipeline, IID_PPV_ARGS(&m_Pipelines[k]))))
                    return error = "パイプラインを作れません: " + file, false;
            }
            m_Constants = CreateResource(D3D12_HEAP_TYPE_UPLOAD, kConstantRing, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ);
            const CD3DX12_RANGE noRead(0, 0);
            return m_Constants && SUCCEEDED(m_Constants->Map(0, &noRead, reinterpret_cast<void**>(&m_MappedConstants)));
        }

        GpuBufferPtr CreateBuffer(size_t bytes, uint32_t stride, const void* data) override
        {
            const std::lock_guard lock(m_Lock);
            auto buffer = std::make_shared<Buffer>();
            buffer->Bytes = bytes, buffer->Stride = stride;
            const UINT64 size = (std::max<UINT64>(bytes, 4) + 3) & ~UINT64{3};
            // 新しいコミット済みリソースは 0 で埋められている
            buffer->Resource = CreateResource(D3D12_HEAP_TYPE_DEFAULT, size, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
            if (!buffer->Resource)
                return nullptr;
            if (data && bytes)
            {
                const auto upload = CreateResource(D3D12_HEAP_TYPE_UPLOAD, size, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ);
                void* mapped = nullptr;
                const CD3DX12_RANGE noRead(0, 0);
                if (!upload || FAILED(upload->Map(0, &noRead, &mapped)))
                    return nullptr;
                memcpy(mapped, data, bytes);
                upload->Unmap(0, nullptr);
                Transition(*buffer, D3D12_RESOURCE_STATE_COPY_DEST);
                FlushBarriers();
                m_List->CopyBufferRegion(buffer->Resource.Get(), 0, upload.Get(), 0, bytes);
                m_Pending.push_back(upload);
            }
            return buffer;
        }

        bool Run(GpuKernel kernel, const std::vector<GpuBufferPtr>& srvs, const std::vector<GpuBufferPtr>& uavs, const void* constants, uint32_t constantBytes,
                      uint32_t x, uint32_t y, uint32_t z) override
        {
            const std::lock_guard lock(m_Lock);
            const uint32_t aligned = (constantBytes + 255) & ~255u;
            if (m_Lost || aligned > kConstantRing || (std::max)({x, y, z}) > D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION)
                return false;
            if (m_ConstantCursor + aligned > kConstantRing && !Submit(true)) // 使い切ったら、終わるのを待って先頭へ戻す
                return false;
            for (const auto& b : srvs)
                if (b)
                    Transition(static_cast<Buffer&>(*b), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE), Keep(b);
            for (const auto& b : uavs)
                if (b)
                    Transition(static_cast<Buffer&>(*b), D3D12_RESOURCE_STATE_UNORDERED_ACCESS), Keep(b);
            FlushBarriers();
            memcpy(m_MappedConstants + m_ConstantCursor, constants, constantBytes);
            m_List->SetComputeRootSignature(m_Root.Get());
            m_List->SetPipelineState(m_Pipelines[static_cast<size_t>(kernel)].Get());
            m_List->SetComputeRootConstantBufferView(0, m_Constants->GetGPUVirtualAddress() + m_ConstantCursor);
            m_ConstantCursor += aligned;
            // 使わないスロットにも有効なアドレスを入れておく（未設定のルート記述子を残さない）
            const auto address = [&](const std::vector<GpuBufferPtr>& list, size_t i) {
                const auto& b = i < list.size() && list[i] ? list[i] : (uavs.empty() ? srvs.front() : uavs.front());
                return static_cast<Buffer&>(*b).Resource->GetGPUVirtualAddress();
            };
            const GpuKernelInfo& info = KernelInfo(kernel);
            for (uint32_t i = 0; i < info.Srvs; ++i)
                m_List->SetComputeRootShaderResourceView(1 + i, address(srvs, i));
            for (uint32_t i = 0; i < info.Uavs; ++i)
                m_List->SetComputeRootUnorderedAccessView(1 + kMaxSrvs + i, address(uavs, i));
            (m_List->Dispatch)(x, y, z); // 計測用のマクロ（描画スレッド専用）を避ける
            return true;
        }

        bool Read(const GpuBufferPtr& source, size_t offset, size_t bytes, void* out) override
        {
            const std::lock_guard lock(m_Lock);
            if (!source || bytes == 0 || offset + bytes > source->Bytes)
                return false;
            if (!m_Readback || m_Readback->GetDesc().Width < bytes)
                m_Readback = CreateResource(D3D12_HEAP_TYPE_READBACK, (std::max<UINT64>)(bytes, 65536), D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
            if (!m_Readback)
                return false;
            auto& buffer = static_cast<Buffer&>(*source);
            Transition(buffer, D3D12_RESOURCE_STATE_COPY_SOURCE);
            FlushBarriers();
            m_List->CopyBufferRegion(m_Readback.Get(), 0, buffer.Resource.Get(), offset, bytes);
            Keep(source);
            if (!Submit(true))
                return false;
            void* mapped = nullptr;
            const CD3DX12_RANGE range(0, bytes), noWrite(0, 0);
            if (FAILED(m_Readback->Map(0, &range, &mapped)))
                return false;
            memcpy(out, mapped, bytes);
            m_Readback->Unmap(0, &noWrite);
            return true;
        }

        size_t MemoryBudget() const override { return 512ull * 1024 * 1024; } // 4 GB の GPU でも描画を圧迫しない量

      private:
        ComPtr<ID3D12Resource> CreateResource(D3D12_HEAP_TYPE type, UINT64 bytes, D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES state) const
        {
            const auto heap = CD3DX12_HEAP_PROPERTIES(type);
            const auto description = CD3DX12_RESOURCE_DESC::Buffer(bytes, flags);
            ComPtr<ID3D12Resource> out;
            if (FAILED(m_Device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &description, state, nullptr, IID_PPV_ARGS(&out))))
                return nullptr;
            return out;
        }
        void Transition(Buffer& b, D3D12_RESOURCE_STATES state)
        {
            const auto current = b.Submission == m_Submission ? b.State : D3D12_RESOURCE_STATE_COMMON;
            if (current == state)
            {
                if (state == D3D12_RESOURCE_STATE_UNORDERED_ACCESS)
                    m_Barriers.push_back(CD3DX12_RESOURCE_BARRIER::UAV(b.Resource.Get()));
            }
            else if (current != D3D12_RESOURCE_STATE_COMMON) // COMMON のバッファは、使うだけで必要な状態に昇格する
                m_Barriers.push_back(CD3DX12_RESOURCE_BARRIER::Transition(b.Resource.Get(), current, state));
            b.State = state, b.Submission = m_Submission;
        }
        void FlushBarriers()
        {
            if (!m_Barriers.empty())
                m_List->ResourceBarrier(static_cast<UINT>(m_Barriers.size()), m_Barriers.data());
            m_Barriers.clear();
        }
        void Keep(const GpuBufferPtr& b) { m_Used.push_back(b); }
        bool Submit(bool)
        {
            FlushBarriers();
            if (m_Lost || FAILED(m_List->Close()))
                return m_Lost = true, false;
            ID3D12CommandList* lists[] = {m_List.Get()};
            m_Queue->ExecuteCommandLists(1, lists);
            const UINT64 value = ++m_FenceValue;
            if (FAILED(m_Queue->Signal(m_Fence.Get(), value)) || FAILED(m_Fence->SetEventOnCompletion(value, m_Event)) ||
                WaitForSingleObject(m_Event, 20000) != WAIT_OBJECT_0 || FAILED(m_Device->GetDeviceRemovedReason()))
                return m_Lost = true, false; // 以後は CPU で計算する
            m_Used.clear(), m_Pending.clear(), m_ConstantCursor = 0, ++m_Submission;
            m_Lost = FAILED(m_Allocator->Reset()) || FAILED(m_List->Reset(m_Allocator.Get(), nullptr));
            return !m_Lost;
        }

        ComPtr<ID3D12Device> m_Device;
        ComPtr<ID3D12CommandQueue> m_Queue;
        ComPtr<ID3D12CommandAllocator> m_Allocator;
        ComPtr<ID3D12GraphicsCommandList> m_List;
        ComPtr<ID3D12Fence> m_Fence;
        ComPtr<ID3D12RootSignature> m_Root;
        std::array<ComPtr<ID3D12PipelineState>, static_cast<size_t>(GpuKernel::Count)> m_Pipelines;
        ComPtr<ID3D12Resource> m_Constants, m_Readback;
        uint8_t* m_MappedConstants = nullptr;
        uint32_t m_ConstantCursor = 0;
        std::vector<D3D12_RESOURCE_BARRIER> m_Barriers;
        std::vector<GpuBufferPtr> m_Used;
        std::vector<ComPtr<ID3D12Resource>> m_Pending;
        HANDLE m_Event = nullptr;
        UINT64 m_FenceValue = 0, m_Submission = 1;
        bool m_Lost = false;
        std::mutex m_Lock;
    };

    // 実際の GPU で小さなノイズを計算し、CPU と一致するかを見る。合わなければ使わない
    bool SelfTest(Device& device, std::string& error)
    {
        const FieldPtr field = Fields::Op(GEO_OP_NOISE, SocketType::Float, {Fields::Position()},
                                          {static_cast<float>(ProcStudio::Basis::Perlin), static_cast<float>(ProcStudio::FractalType::FBm), 5, 7, 2, 0.5f, 1});
        std::vector<Float3> positions;
        for (int i = 0; i < 4096; ++i)
            positions.push_back({static_cast<float>(i % 64) * 0.173f, static_cast<float>(i / 64) * 0.211f, static_cast<float>(i % 7) * 0.31f});
        PointCloud cloud;
        cloud.Positions.Set(std::vector<Float3>(positions));
        const std::vector<float> expected = EvaluateAs<float>(FieldContext::On(cloud), field);
        ProgramBuilder builder;
        FieldCompiler compiler(builder, ProgramBuilder::kNone);
        const Program program = builder.Finish({compiler.Compile(field)});
        std::vector<std::vector<Float4>> actual;
        if (!GpuEvaluateField(device, program, positions, nullptr, {}, actual) || actual.empty() || actual[0].size() != expected.size())
            return error = "GPU での試し計算に失敗しました", false;
        for (size_t i = 0; i < expected.size(); ++i)
            if (!(std::fabs(actual[0][i].x - expected[i]) < 1e-3f))
                return error = "GPU の計算結果が CPU と一致しません", false;
        return true;
    }
}

void GeometryGpuDevice::InitializeIfRequested()
{
    static bool tried = false;
    if (tried || !GraphicsDevice::GetDevice())
        return;
    tried = true;
    if (!ReadEnvironmentFlagOnce("DX12_GEOMETRY_GPU"))
        return;
    auto device = std::make_shared<Device>();
    std::string error;
    if (device->Create(GraphicsDevice::GetDevice(), error) && SelfTest(*device, error))
    {
        SetFieldAccelerator(std::move(device));
        g_Status = "GPU で評価しています";
    }
    else
        g_Status = error;
    WriteGraphicsLog("Geometry graph GPU evaluation: %s\n", g_Status.c_str());
}

void GeometryGpuDevice::Shutdown()
{
    SetFieldAccelerator(nullptr);
}

const std::string& GeometryGpuDevice::Status()
{
    return g_Status;
}
