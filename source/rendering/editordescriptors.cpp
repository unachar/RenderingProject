#include "pch.h"
#include "editordescriptors.h"
#include "editordescriptorpool.h"
#include "frameconstants.h"
#include "graphicsdevice.h"

namespace
{
    EditorDescriptorPool pool(RendererState::g_kTHUMBNAIL_DESCRIPTOR_COUNT);
}

EditorDescriptorLease::~EditorDescriptorLease()
{
    if (!m_Owned)
        return;
    if (m_Referenced)
        EditorDescriptors::Retire(Index);
    else
        EditorDescriptors::ReleaseUnsubmitted(Index);
}

std::shared_ptr<EditorDescriptorLease> EditorDescriptors::Allocate()
{
    return AllocateImpl(true);
}

std::shared_ptr<EditorDescriptorLease> EditorDescriptors::AllocateUnsubmitted()
{
    return AllocateImpl(false);
}

std::shared_ptr<EditorDescriptorLease> EditorDescriptors::AllocateImpl(bool referenced)
{
    const auto heap = FrameConstants::GetCbvHeap();
    if (!heap)
        return {};
    const auto slot = pool.Allocate();
    if (!slot)
    {
        return {};
    }
    std::shared_ptr<EditorDescriptorLease> lease;
    try { lease = std::make_shared<EditorDescriptorLease>(); }
    catch (...) { pool.ReleaseUnsubmitted(*slot); throw; }
    lease->Index = RendererState::g_kTHUMBNAIL_DESCRIPTOR_START + *slot;
    lease->m_Owned = true;
    lease->m_Referenced = referenced;
    lease->Cpu = CD3DX12_CPU_DESCRIPTOR_HANDLE(heap->GetCPUDescriptorHandleForHeapStart(), lease->Index,
                                               FrameConstants::GetCbvIncrementSize());
    lease->Gpu = CD3DX12_GPU_DESCRIPTOR_HANDLE(heap->GetGPUDescriptorHandleForHeapStart(), lease->Index,
                                               FrameConstants::GetCbvIncrementSize());
    return lease;
}

void EditorDescriptors::ReleaseUnsubmitted(UINT index)
{
    pool.ReleaseUnsubmitted(index - RendererState::g_kTHUMBNAIL_DESCRIPTOR_START);
}

void EditorDescriptors::Retire(UINT index)
{
    pool.Retire(index - RendererState::g_kTHUMBNAIL_DESCRIPTOR_START, GraphicsDevice::GetPendingSubmissionFence());
}

void EditorDescriptors::Collect()
{
    pool.Collect(GraphicsDevice::GetCompletedFence());
}

UINT EditorDescriptors::Available()
{
    return pool.Available();
}

void EditorDescriptors::Shutdown()
{
    pool = EditorDescriptorPool(RendererState::g_kTHUMBNAIL_DESCRIPTOR_COUNT);
}
