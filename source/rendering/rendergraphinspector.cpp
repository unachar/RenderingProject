#include "pch.h"
#include "rendergraphinspector.h"
#include <algorithm>
#include <mutex>

namespace
{
    std::mutex g_Lock;
    std::vector<RenderGraphSnapshot> g_Recording, g_Finished;

    std::string StateName(D3D12_RESOURCE_STATES state)
    {
        static constexpr std::pair<D3D12_RESOURCE_STATES, const char*> kNames[] = {
            {D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER, "頂点・定数"}, {D3D12_RESOURCE_STATE_INDEX_BUFFER, "インデックス"},
            {D3D12_RESOURCE_STATE_RENDER_TARGET, "RTV"}, {D3D12_RESOURCE_STATE_UNORDERED_ACCESS, "UAV"},
            {D3D12_RESOURCE_STATE_DEPTH_WRITE, "深度（書）"}, {D3D12_RESOURCE_STATE_DEPTH_READ, "深度（読）"},
            {D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, "SRV"}, {D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, "SRV（PS）"},
            {D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT, "間接引数"}, {D3D12_RESOURCE_STATE_COPY_DEST, "コピー先"},
            {D3D12_RESOURCE_STATE_COPY_SOURCE, "コピー元"}};
        std::string text;
        for (const auto& [bit, name] : kNames)
        {
            if (state & bit)
            {
                text += (text.empty() ? "" : " + ") + std::string(name);
            }
        }
        return text.empty() ? "COMMON" : text;
    }
}

void RenderGraphInspector::SetEnabled(bool enabled)
{
    RenderGraph::s_Observer = enabled ? &RenderGraphInspector::Capture : nullptr;
}

void RenderGraphInspector::EndFrame()
{
    if (!RenderGraph::s_Observer)
    {
        return;
    }
    const std::lock_guard<std::mutex> lock(g_Lock);
    g_Finished = std::exchange(g_Recording, {});
}

std::vector<RenderGraphSnapshot> RenderGraphInspector::Take()
{
    const std::lock_guard<std::mutex> lock(g_Lock);
    return g_Finished;
}

void RenderGraphInspector::Capture(const RenderGraph& graph, const uint32_t* barriersPerPass)
{
    RenderGraphSnapshot out;
    out.Name = graph.m_Name ? graph.m_Name : "Render Graph";
    for (const auto& resource : graph.m_Resources)
    {
        RenderGraphSnapshot::Resource r;
        r.Name = resource.Name;
        r.Transient = resource.IsTransient();
        if (resource.Resource)
        {
            const auto desc = resource.Resource->GetDesc();
            ComPtr<ID3D12Device> device;
            if (desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER)
            {
                r.Bytes = desc.Width;
            }
            else if (SUCCEEDED(resource.Resource->GetDevice(IID_PPV_ARGS(&device))))
            {
                r.Bytes = device->GetResourceAllocationInfo(0, 1, &desc).SizeInBytes;
            }
        }
        out.Resources.push_back(std::move(r));
    }
    size_t executed = 0;
    for (uint32_t index = 0; index < graph.m_Passes.size(); ++index)
    {
        const auto& source = graph.m_Passes[index];
        RenderGraphSnapshot::Pass pass;
        pass.Name = source.Name;
        pass.Compute = source.QueueType == RenderGraph::Queue::Compute;
        pass.Culled = executed >= graph.m_ExecutionOrder.size() || graph.m_ExecutionOrder[executed] != index;
        if (!pass.Culled)
        {
            pass.Barriers = barriersPerPass[executed++];
        }
        for (const auto& usage : source.Usages)
        {
            pass.Uses.push_back({usage.Resource.Index, usage.AccessMode != RenderGraph::Access::Write,
                                 usage.AccessMode != RenderGraph::Access::Read, StateName(usage.State)});
            if (!pass.Culled)
            {
                auto& r = out.Resources[usage.Resource.Index];
                r.First = (std::min)(r.First, index);
                r.Last = (std::max)(r.Last, index);
            }
        }
        out.Passes.push_back(std::move(pass));
    }
    out.FinalBarriers = barriersPerPass[executed];
    if (graph.m_Arena)
    {
        out.TransientBytes = graph.m_Arena->AllocationBytes();
        out.SavedBytes = graph.m_Arena->SavedBytes();
    }
    const std::lock_guard<std::mutex> lock(g_Lock);
    if (g_Recording.size() < 32)
    {
        g_Recording.push_back(std::move(out));
    }
}
