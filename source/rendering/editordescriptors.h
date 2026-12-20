#pragma once
#include "main.h"
#include <memory>

struct EditorDescriptorLease
{
    UINT Index = 0;
    D3D12_CPU_DESCRIPTOR_HANDLE Cpu{};
    D3D12_GPU_DESCRIPTOR_HANDLE Gpu{};
    ~EditorDescriptorLease();
    void MarkReferenced() noexcept { m_Referenced = true; }

  private:
    friend class EditorDescriptors;
    bool m_Owned = false;
    bool m_Referenced = true;
};

class EditorDescriptors
{
  public:
    static std::shared_ptr<EditorDescriptorLease> Allocate();
    // Private and never recorded initially. MarkReferenced at recording
    // before releasing the lease; otherwise it returns the slot immediately.
    static std::shared_ptr<EditorDescriptorLease> AllocateUnsubmitted();
    static void Retire(UINT index);
    static void Collect();
    static UINT Available();
    static void Shutdown();

  private:
    friend struct EditorDescriptorLease;
    static std::shared_ptr<EditorDescriptorLease> AllocateImpl(bool referenced);
    static void ReleaseUnsubmitted(UINT index);
};
