#include "pch.h"
#include "rendergraph.h"

#include <algorithm>
#include <memory>
#include <numeric>
#include <span>

namespace
{
    bool IsWriteAccess(RenderGraph::Access access)
    {
        return access == RenderGraph::Access::Write || access == RenderGraph::Access::ReadWrite;
    }

    RenderGraph::Access MergeAccess(RenderGraph::Access left, RenderGraph::Access right)
    {
        if (left == right)
        {
            return left;
        }
        return RenderGraph::Access::ReadWrite;
    }
} // 名前空間

RenderGraph::PassBuilder& RenderGraph::PassBuilder::Read(ResourceHandle resource, D3D12_RESOURCE_STATES state)
{
    return Use(resource, state, Access::Read);
}

RenderGraph::PassBuilder& RenderGraph::PassBuilder::Write(ResourceHandle resource, D3D12_RESOURCE_STATES state)
{
    return Use(resource, state, Access::Write);
}

RenderGraph::PassBuilder& RenderGraph::PassBuilder::ReadWrite(ResourceHandle resource, D3D12_RESOURCE_STATES state)
{
    return Use(resource, state, Access::ReadWrite);
}

RenderGraph::PassBuilder& RenderGraph::PassBuilder::Use(ResourceHandle resource, D3D12_RESOURCE_STATES state,
                                                        Access access)
{
    m_Graph.AddUsage(m_PassIndex, resource, state, access);
    return *this;
}

RenderGraph::ResourceHandle RenderGraph::CreateLogicalResource(const char* name)
{
    ImportedResource resource{};
    resource.Name = name;
    resource.AutomaticBarriers = false;
    return ImportResource(resource);
}

RenderGraph::ResourceHandle RenderGraph::ImportResource(const ImportedResource& resource)
{
    ResourceRecord record{};
    if (resource.Name)
    {
        record.Name = resource.Name;
    }
    else
    {
        record.Name = "Unnamed Resource";
    }
    record.Resource = resource.Resource;
    record.InitialState = resource.InitialState;
    record.FinalState = resource.FinalState;
    record.HasFinalState = resource.HasFinalState;
    record.AutomaticBarriers = resource.AutomaticBarriers && resource.Resource != nullptr;
    record.Subresource = resource.Subresource;

    const ResourceHandle handle{static_cast<uint32_t>(m_Resources.size())};
    m_Resources.push_back(move(record));
    m_IsCompiled = false;
    return handle;
}

RenderGraph::ResourceHandle RenderGraph::FindImportedResource(ID3D12Resource* resource) const
{
    if (!resource)
    {
        return {};
    }
    for (uint32_t i = 0; i < m_Resources.size(); ++i)
    {
        if (m_Resources[i].Resource == resource &&
            m_Resources[i].Subresource == D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES)
        {
            return {i};
        }
    }
    return {};
}

void RenderGraph::AddPass(const char* name, const SetupCallback& setup, ExecuteCallback execute,
                          size_t usageCapacity)
{
    PassRecord pass{};
    if (name)
    {
        pass.Name = name;
    }
    else
    {
        pass.Name = "Unnamed Pass";
    }
    pass.Execute = std::move(execute);
    if (usageCapacity)
    {
        pass.Usages.reserve(usageCapacity);
    }

    const uint32_t passIndex = static_cast<uint32_t>(m_Passes.size());
    m_Passes.push_back(move(pass));
    m_IsCompiled = false;

    if (setup)
    {
        PassBuilder builder(*this, passIndex);
        setup(builder);
    }
}

void RenderGraph::AddUsage(uint32_t passIndex, ResourceHandle resource, D3D12_RESOURCE_STATES state, Access access)
{
    if (passIndex >= m_Passes.size())
    {
        Fail("RenderGraph pass builder referenced an invalid pass.");
        return;
    }
    if (!resource.IsValid() || resource.Index >= m_Resources.size())
    {
        Fail("RenderGraph pass '" + m_Passes[passIndex].Name + "' referenced an invalid resource.");
        return;
    }

    // Even a builder retained past compilation can change declarations between recordings.
    if (m_IsCompiled)
    {
        m_BarrierPlan.reset();
    }
    auto& usages = m_Passes[passIndex].Usages;
    auto& record = m_Resources[resource.Index];
    // The common case is a single setup callback declaring each input once.
    // A retained builder can still revisit an older pass after a nested AddPass.
    Usage* existing = nullptr;
    if (record.LastPass == passIndex)
    {
        existing = &usages[record.LastUsage];
    }
    else if (record.LastPass != UINT_MAX && record.LastPass > passIndex)
    {
        for (auto& usage : usages)
        {
            if (usage.Resource.Index == resource.Index)
            {
                existing = &usage;
                break;
            }
        }
    }
    if (existing)
    {
        if (existing->State != state)
        {
            Fail("RenderGraph pass '" + m_Passes[passIndex].Name + "' uses resource '" +
                 m_Resources[resource.Index].Name + "' in multiple states.");
            return;
        }
        existing->AccessMode = MergeAccess(existing->AccessMode, access);
        return;
    }

    if (record.LastPass == UINT_MAX || record.LastPass < passIndex)
    {
        record.LastPass = passIndex;
        record.LastUsage = static_cast<uint32_t>(usages.size());
    }
    usages.push_back({resource, state, access});
}

bool RenderGraph::Compile()
{
    if (!m_LastError.empty())
    {
        return false;
    }

    m_BarrierPlan.reset();
    m_ExecutionOrder.clear();
    m_MaxPassUsages = 0;
    for (const auto& pass : m_Passes)
    {
        if (!pass.Execute)
        {
            return Fail("RenderGraph pass '" + pass.Name + "' has no execute callback.");
        }
        m_MaxPassUsages = (std::max)(m_MaxPassUsages, static_cast<uint32_t>(pass.Usages.size()));
    }

    // AddUsage validates handles and merges duplicate uses within a pass.
    // All RAW, WAR and WAW edges point from an earlier registration to a later one.
    // The stable lowest-index-first order is therefore always registration order.
    m_ExecutionOrder.resize(m_Passes.size());
    std::iota(m_ExecutionOrder.begin(), m_ExecutionOrder.end(), 0u);

    if (m_Culling)
    {
        CullUnusedPasses();
    }

    m_IsCompiled = true;
    return true;
}

void RenderGraph::CullUnusedPasses()
{
    // 後ろから見て、生きているパスが読む一時リソースを作るパスだけを残す。
    // 一部だけを書くパスもあり得るので、Write の前にある書き込みも残す（消し過ぎない側に倒す）。
    vector<uint8_t> needed(m_Resources.size());
    for (size_t i = 0; i < m_Resources.size(); ++i)
    {
        needed[i] = m_Resources[i].Exported;
    }
    vector<uint32_t> alive;
    alive.reserve(m_Passes.size());
    for (size_t index = m_Passes.size(); index-- > 0;)
    {
        const auto& usages = m_Passes[index].Usages;
        bool writes = false;
        bool keep = false;
        for (const auto& usage : usages)
        {
            if (IsWriteAccess(usage.AccessMode))
            {
                writes = true;
                keep |= !m_Resources[usage.Resource.Index].IsTransient() || needed[usage.Resource.Index];
            }
        }
        if (writes && !keep)
        {
            continue;
        }
        for (const auto& usage : usages)
        {
            needed[usage.Resource.Index] |= usage.AccessMode != Access::Write;
        }
        alive.push_back(static_cast<uint32_t>(index));
    }
    m_ExecutionOrder.assign(alive.rbegin(), alive.rend());
}

bool RenderGraph::RequiresBarrierCommandList() const
{
    return std::any_of(m_Resources.begin(), m_Resources.end(), [](const ResourceRecord& resource) {
        return resource.Resource && resource.AutomaticBarriers;
    });
}

bool RenderGraph::CompileForRepeatedExecution()
{
    if (!Compile())
    {
        return false;
    }
    if (!m_Transients.empty())
    {
        // Their pointers and alias activations are established by AllocateTransients, not Compile.
        return true;
    }

    auto plan = std::make_shared<BarrierPlan>();
    plan->RequiresList = RequiresBarrierCommandList();
    plan->Ends.reserve(m_ExecutionOrder.size() + 1);
    VisitBarrierBatches(nullptr, [&](const auto& barriers, PassRecord*) {
        plan->Barriers.insert(plan->Barriers.end(), barriers.begin(), barriers.end());
        plan->Ends.push_back(plan->Barriers.size());
    });
    m_BarrierPlan = std::move(plan);
    return true;
}

bool RenderGraph::Execute(ID3D12GraphicsCommandList* commandList)
{
    if (!m_IsCompiled)
    {
        return Fail("RenderGraph::Execute called before a successful Compile.");
    }
    if (!commandList && (m_BarrierPlan ? m_BarrierPlan->RequiresList : RequiresBarrierCommandList()))
    {
        return Fail("RenderGraph automatic barriers require a command list.");
    }
    const Observer observer = s_Observer;
    vector<uint32_t> barrierCounts;
    if (observer)
    {
        barrierCounts.reserve(m_ExecutionOrder.size() + 1);
    }

    if (m_BarrierPlan)
    {
        // Every execution still records fresh commands and starts from the declared initial states.
        const auto plan = m_BarrierPlan;
        size_t first = 0;
        auto emit = [&](size_t end) {
            if (first != end)
            {
                commandList->ResourceBarrier(static_cast<UINT>(end - first), plan->Barriers.data() + first);
                first = end;
            }
        };
        for (size_t i = 0; i < m_ExecutionOrder.size(); ++i)
        {
            if (observer)
            {
                barrierCounts.push_back(static_cast<uint32_t>(plan->Ends[i] - first));
            }
            emit(plan->Ends[i]);
            m_Passes[m_ExecutionOrder[i]].Execute(commandList);
        }
        if (observer)
        {
            barrierCounts.push_back(static_cast<uint32_t>(plan->Ends.back() - first));
        }
        emit(plan->Ends.back());
    }
    else
    {
        VisitBarrierBatches(commandList, [&](const auto& barriers, PassRecord* pass) {
            if (observer)
            {
                barrierCounts.push_back(static_cast<uint32_t>(barriers.size()));
            }
            if (!barriers.empty())
            {
                commandList->ResourceBarrier(static_cast<UINT>(barriers.size()), barriers.data());
            }
            if (pass)
            {
                pass->Execute(commandList);
            }
        });
    }
    if (observer)
    {
        observer(*this, barrierCounts.data());
    }
    return true;
}

template <typename Visitor>
void RenderGraph::VisitBarrierBatches(ID3D12GraphicsCommandList* commandList, Visitor&& visit)
{
    struct ResourceState
    {
        D3D12_RESOURCE_STATES State;
        bool PreviousUav;
        bool PreviousWrite;
    };

    // Keep state local to each Execute, including reentrant calls. Spill only larger graphs.
    constexpr size_t InlineResources = 16;
    ResourceState localStates[InlineResources];
    std::unique_ptr<ResourceState[]> extraStates;
    if (m_Resources.size() > InlineResources)
    {
        extraStates = std::make_unique_for_overwrite<ResourceState[]>(m_Resources.size());
    }
    auto* states = extraStates ? extraStates.get() : localStates;
    uint32_t automaticCount = 0;
    for (size_t i = 0; i < m_Resources.size(); ++i)
    {
        const auto& resource = m_Resources[i];
        states[i] = {resource.InitialState, false, false};
        automaticCount += resource.Resource != nullptr && resource.AutomaticBarriers;
    }

    // A merged pass, and also the entire final-state batch, can emit at most
    // one barrier per declared resource. Keep small batches local to this execution.
    constexpr size_t InlineBarriers = 16;
    D3D12_RESOURCE_BARRIER inlineBarriers[InlineBarriers];
    size_t inlineCount = 0;
    const bool fitsInline = m_Resources.size() <= InlineBarriers;
    vector<D3D12_RESOURCE_BARRIER> overflow;
    if (!fitsInline)
    {
        // A hint, not a cap: the final batch can span several passes.
        overflow.reserve((std::min)(automaticCount, m_MaxPassUsages));
    }
    auto append = [&](const D3D12_RESOURCE_BARRIER& barrier) {
        if (fitsInline)
        {
            inlineBarriers[inlineCount++] = barrier;
        }
        else
        {
            overflow.push_back(barrier);
        }
    };
    auto flush = [&](PassRecord* pass) {
        const std::span<const D3D12_RESOURCE_BARRIER> batch =
            fitsInline ? std::span<const D3D12_RESOURCE_BARRIER>(inlineBarriers, inlineCount) :
                         std::span<const D3D12_RESOURCE_BARRIER>(overflow);
        visit(batch, pass);
        inlineCount = 0;
        overflow.clear();
    };

    for (const uint32_t passIndex : m_ExecutionOrder)
    {
        PassRecord& pass = m_Passes[passIndex];
        if (m_Arena)
        {
            for (const auto& usage : pass.Usages)
            {
                const auto& resource = m_Resources[usage.Resource.Index];
                if (resource.IsTransient())
                {
                    m_Arena->Activate(resource.ArenaIndex, commandList);
                }
            }
        }

        for (const Usage& usage : pass.Usages)
        {
            const uint32_t resourceIndex = usage.Resource.Index;
            const ResourceRecord& resource = m_Resources[resourceIndex];
            if (!resource.Resource || !resource.AutomaticBarriers)
            {
                continue;
            }

            auto& previous = states[resourceIndex];
            const bool uav = (usage.State & D3D12_RESOURCE_STATE_UNORDERED_ACCESS) != 0;
            const bool write = uav && IsWriteAccess(usage.AccessMode);
            if (previous.State != usage.State)
            {
                append(CD3DX12_RESOURCE_BARRIER::Transition(resource.Resource, previous.State, usage.State,
                                                            resource.Subresource));
            }
            else if (uav && previous.PreviousUav && (previous.PreviousWrite || write))
            {
                append(CD3DX12_RESOURCE_BARRIER::UAV(resource.Resource));
            }
            previous = {usage.State, uav, write};
        }

        flush(&pass);
    }

    for (uint32_t resourceIndex = 0; resourceIndex < m_Resources.size(); ++resourceIndex)
    {
        const ResourceRecord& resource = m_Resources[resourceIndex];
        if (!resource.Resource || !resource.AutomaticBarriers || !resource.HasFinalState ||
            states[resourceIndex].State == resource.FinalState)
        {
            continue;
        }
        append(CD3DX12_RESOURCE_BARRIER::Transition(resource.Resource, states[resourceIndex].State,
                                                    resource.FinalState, resource.Subresource));
    }
    flush(nullptr);
}

void RenderGraph::Reset()
{
    m_BarrierPlan.reset();
    m_Arena = nullptr;
    m_Resources.clear();
    m_Transients.clear();
    m_Passes.clear();
    m_ExecutionOrder.clear();
    m_MaxPassUsages = 0;
    m_LastError.clear();
    m_IsCompiled = false;
    m_Culling = false;
}

bool RenderGraph::Fail(const string& message)
{
    m_LastError = message;
    m_IsCompiled = false;
    Debug::Log("ERROR: %s\n", message.c_str());
    return false;
}

RenderGraph::ResourceHandle RenderGraph::CreateTransientResource(const char* name, const D3D12_RESOURCE_DESC& desc,
                                                                 D3D12_RESOURCE_STATES initial)
{
    const auto transientIndex = static_cast<UINT>(m_Transients.size());
    m_Transients.push_back({desc});
    ResourceHandle handle;
    try
    {
        handle = CreateLogicalResource(name);
    }
    catch (...)
    {
        m_Transients.pop_back();
        throw;
    }
    auto& resource = m_Resources[handle.Index];
    resource.TransientIndex = transientIndex;
    resource.AutomaticBarriers = true;
    resource.InitialState = initial;
    return handle;
}

bool RenderGraph::AllocateTransients(ID3D12Device* device, TransientArena& arena)
{
    if (!m_IsCompiled)
    {
        return Fail("Compile before allocating transients");
    }
    std::vector<TransientArena::Request> requests;
    for (auto& resource : m_Resources)
    {
        resource.ArenaIndex = UINT_MAX;
    }
    if (!m_Transients.empty())
    {
        for (auto& transient : m_Transients)
        {
            transient.First = UINT_MAX;
        }

        // Walk merged usages once in execution order, not once per transient.
        UINT readBeforeWrite = UINT_MAX;
        for (UINT order = 0; order < m_ExecutionOrder.size(); ++order)
        {
            for (const auto& usage : m_Passes[m_ExecutionOrder[order]].Usages)
            {
                const auto& resource = m_Resources[usage.Resource.Index];
                if (!resource.IsTransient())
                {
                    continue;
                }
                auto& transient = m_Transients[resource.TransientIndex];
                if (transient.First == UINT_MAX)
                {
                    transient.First = order;
                    if (usage.AccessMode == Access::Read)
                    {
                        readBeforeWrite = (std::min)(readBeforeWrite, usage.Resource.Index);
                    }
                }
                transient.Last = order;
            }
        }
        // Keep request appends, arena indices and error reporting in declaration order,
        // including the intermediate index state if a request allocation throws.
        for (UINT resourceIndex = 0; resourceIndex < m_Resources.size(); ++resourceIndex)
        {
            auto& resource = m_Resources[resourceIndex];
            if (!resource.IsTransient())
            {
                continue;
            }
            const auto& transient = m_Transients[resource.TransientIndex];
            if (transient.First == UINT_MAX)
            {
                continue;
            }
            if (resourceIndex == readBeforeWrite)
            {
                return Fail("Transient resource must be written before reading: " + resource.Name);
            }
            resource.ArenaIndex = UINT(requests.size());
            requests.push_back({transient.Desc, resource.InitialState, transient.First, transient.Last});
        }
    }
    if (!arena.Build(device, requests))
    {
        return Fail("Transient arena allocation failed");
    }
    for (auto& resource : m_Resources)
    {
        if (resource.IsTransient() && resource.ArenaIndex != UINT_MAX)
        {
            resource.Resource = arena.Get(resource.ArenaIndex);
        }
    }
    m_Arena = &arena;
    return true;
}
