#pragma once

#include <d3d12.h>
#include "transientarena.h"
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

class RenderGraph
{
  public:
    enum class Queue
    {
        Graphics,
        Compute
    };

    struct ResourceHandle
    {
        static constexpr uint32_t InvalidIndex = UINT32_MAX;
        uint32_t Index = InvalidIndex;

        bool IsValid() const
        {
            return Index != InvalidIndex;
        }
    };

    enum class Access : uint8_t
    {
        Read,
        Write,
        ReadWrite
    };

    struct ImportedResource
    {
        const char* Name = nullptr;
        ID3D12Resource* Resource = nullptr;
        D3D12_RESOURCE_STATES InitialState = D3D12_RESOURCE_STATE_COMMON;
        D3D12_RESOURCE_STATES FinalState = D3D12_RESOURCE_STATE_COMMON;
        bool HasFinalState = false;
        bool AutomaticBarriers = true;
        UINT Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    };

    class PassBuilder
    {
      public:
        PassBuilder& Read(ResourceHandle resource, D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON);
        PassBuilder& Write(ResourceHandle resource, D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON);
        PassBuilder& ReadWrite(ResourceHandle resource, D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON);

      private:
        friend class RenderGraph;

        PassBuilder(RenderGraph& graph, uint32_t passIndex) : m_Graph(graph), m_PassIndex(passIndex) {}

        PassBuilder& Use(ResourceHandle resource, D3D12_RESOURCE_STATES state, Access access);

        RenderGraph& m_Graph;
        uint32_t m_PassIndex;
    };

    using SetupCallback = function<void(PassBuilder&)>;
    using ExecuteCallback = function<void(ID3D12GraphicsCommandList*)>;

    ResourceHandle CreateLogicalResource(const char* name);

    ResourceHandle ImportResource(const ImportedResource& resource);
    ResourceHandle FindImportedResource(ID3D12Resource* resource) const;

    // Capacity hints only: resources and usages are still registered in the same order.
    void ReserveResources(size_t capacity)
    {
        m_Resources.reserve(capacity);
    }

    void AddPass(const char* name, const SetupCallback& setup, ExecuteCallback execute,
                 size_t usageCapacity = 0);

    void SetLastPassQueue(Queue queue)
    {
        if (!m_Passes.empty())
        {
            m_Passes.back().QueueType = queue;
        }
    }

    ResourceHandle CreateTransientResource(const char* name, const D3D12_RESOURCE_DESC& desc,
                                           D3D12_RESOURCE_STATES initial = D3D12_RESOURCE_STATE_COMMON);
    bool AllocateTransients(ID3D12Device* device, TransientArena& arena);

    ID3D12Resource* GetResource(ResourceHandle handle) const
    {
        return handle.Index < m_Resources.size() ? m_Resources[handle.Index].Resource : nullptr;
    }

    // 結果がどこにも使われないパスを Compile で取り除く。グラフごとに明示して使う
    // （外から取り込んだリソースへ書くパス、書き込みを宣言していないパス、Export した結果を作るパスは必ず残る）
    void EnableCulling()
    {
        m_Culling = true;
        m_IsCompiled = false;
    }
    // 一時リソースの中身を、グラフの外（GetResource）で使うことを宣言する
    void Export(ResourceHandle resource)
    {
        if (resource.Index < m_Resources.size())
        {
            m_Resources[resource.Index].Exported = true;
            m_IsCompiled = false;
        }
    }
    size_t GetCulledPassCount() const
    {
        return m_IsCompiled ? m_Passes.size() - m_ExecutionOrder.size() : 0;
    }

    // 可視化（rendergraphinspector.h）用。設定されていなければ、実行時の費用は判定 1 回だけ
    void SetName(const char* name)
    {
        m_Name = name;
    }
    using Observer = void (*)(const RenderGraph& graph, const uint32_t* barriersPerPass);
    inline static Observer s_Observer = nullptr;

    bool Compile();
    // For graphs replayed with the same imports. Transients still use runtime barrier tracking.
    // As with Execute(), finish declaring passes and usages before recording command lists.
    bool CompileForRepeatedExecution();
    bool Execute(ID3D12GraphicsCommandList* commandList);
    void Reset();

    const string& GetLastError() const
    {
        return m_LastError;
    }

    size_t GetPassCount() const
    {
        return m_Passes.size();
    }

    const vector<uint32_t>& GetExecutionOrder() const
    {
        return m_ExecutionOrder;
    }

  private:
    friend class RenderGraphQueueExecutor;
    friend class RenderGraphInspector;
    TransientArena* m_Arena = nullptr;

    struct Usage
    {
        ResourceHandle Resource;
        D3D12_RESOURCE_STATES State = D3D12_RESOURCE_STATE_COMMON;
        Access AccessMode = Access::Read;
    };

    struct ResourceRecord
    {
        uint32_t LastPass = UINT_MAX;
        uint32_t LastUsage = 0;
        UINT TransientIndex = UINT_MAX; // Stable until Reset, unlike the compact arena index.
        UINT ArenaIndex = UINT_MAX;
        string Name;
        ID3D12Resource* Resource = nullptr;
        D3D12_RESOURCE_STATES InitialState = D3D12_RESOURCE_STATE_COMMON;
        D3D12_RESOURCE_STATES FinalState = D3D12_RESOURCE_STATE_COMMON;
        bool HasFinalState = false;
        bool AutomaticBarriers = true;
        bool Exported = false;
        UINT Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;

        bool IsTransient() const
        {
            return TransientIndex != UINT_MAX;
        }
    };

    // Imported and logical resources never need a creation descriptor.
    struct TransientRecord
    {
        D3D12_RESOURCE_DESC Desc{};
        UINT First = UINT_MAX;
        UINT Last = 0;
    };

    struct PassRecord
    {
        Queue QueueType = Queue::Graphics;
        string Name;
        vector<Usage> Usages;
        ExecuteCallback Execute;
    };

    struct BarrierPlan
    {
        vector<D3D12_RESOURCE_BARRIER> Barriers;
        vector<size_t> Ends; // One range per pass plus the final-state batch.
        bool RequiresList = false;
    };
    // Shared immutable storage keeps ordinary RenderGraph copy semantics.
    std::shared_ptr<const BarrierPlan> m_BarrierPlan;

    template <typename Visitor>
    void VisitBarrierBatches(ID3D12GraphicsCommandList* commandList, Visitor&& visit);
    bool RequiresBarrierCommandList() const;
    void CullUnusedPasses();

    void AddUsage(uint32_t passIndex, ResourceHandle resource, D3D12_RESOURCE_STATES state, Access access);
    bool Fail(const string& message);

    vector<ResourceRecord> m_Resources;
    vector<TransientRecord> m_Transients;
    vector<PassRecord> m_Passes;
    vector<uint32_t> m_ExecutionOrder;
    string m_LastError;
    bool m_IsCompiled = false;
    bool m_Culling = false;
    const char* m_Name = "Render Graph";
    uint32_t m_MaxPassUsages = 0;
};
