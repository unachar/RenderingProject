#pragma once
#include <windows.h>
#include <d3d12.h>
#include <dxgi.h>
#include <wrl/client.h>
#include <atomic>
#include <mutex>

// A queue drain completes only the work submitted so far. It must not complete
// the token reserved by an open command list for readbacks and deferred frees.
class GraphicsQueueTimeline final
{
  public:
    HRESULT Initialize(ID3D12Device* device)
    {
        Reset();
        HRESULT hr = device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&m_Submissions));
        if (FAILED(hr))
        {
            return hr;
        }
        hr = device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&m_Drains));
        if (FAILED(hr))
        {
            return hr;
        }
        m_Event = CreateEvent(nullptr, FALSE, FALSE, nullptr);
        if (!m_Event)
        {
            return HRESULT_FROM_WIN32(GetLastError());
        }
        return S_OK;
    }

    void Reset()
    {
        if (m_Event)
        {
            CloseHandle(m_Event);
            m_Event = nullptr;
        }
        m_Submissions.Reset();
        m_Drains.Reset();
        m_LastSubmission = 0;
        m_DrainCount = 0;
    }

    ~GraphicsQueueTimeline()
    {
        Reset();
    }

    UINT64 PendingSubmission() const
    {
        return m_LastSubmission.load(std::memory_order_relaxed) + 1;
    }

    UINT64 CompletedSubmission() const
    {
        if (!m_Submissions)
        {
            return 0;
        }
        const UINT64 completed = m_Submissions->GetCompletedValue();
        // Device removal is not successful completion of a pending readback.
        if (completed == UINT64_MAX)
        {
            return 0;
        }
        return completed;
    }

    UINT64 DrainCount() const
    {
        return m_DrainCount.load(std::memory_order_relaxed);
    }

    // The render thread alone submits frames. Never publish a failed signal.
    HRESULT SignalFrame(ID3D12CommandQueue* queue, UINT64& slot)
    {
        if (!queue || !m_Submissions)
        {
            return E_POINTER;
        }
        const UINT64 value = PendingSubmission();
        const HRESULT hr = queue->Signal(m_Submissions.Get(), value);
        if (SUCCEEDED(hr))
        {
            m_LastSubmission.store(value, std::memory_order_relaxed);
            slot = value;
        }
        return hr;
    }

    HRESULT WaitForFrame(ID3D12Device* device, UINT64 value)
    {
        if (!device || !m_Submissions || !m_Event || value >= PendingSubmission())
        {
            return E_INVALIDARG;
        }
        const UINT64 completed = m_Submissions->GetCompletedValue();
        if (completed == UINT64_MAX)
        {
            return DXGI_ERROR_DEVICE_REMOVED;
        }
        if (completed >= value)
        {
            return S_OK;
        }
        std::lock_guard lock(m_WaitLock);
        return Wait(device, m_Submissions.Get(), value);
    }

    HRESULT Drain(ID3D12Device* device, ID3D12CommandQueue* queue)
    {
        if (!device || !queue || !m_Drains || !m_Event)
        {
            return E_POINTER;
        }
        std::lock_guard lock(m_WaitLock);
        const UINT64 value = DrainCount() + 1;
        const HRESULT hr = queue->Signal(m_Drains.Get(), value);
        if (FAILED(hr))
        {
            return hr;
        }
        m_DrainCount.store(value, std::memory_order_relaxed);
        return Wait(device, m_Drains.Get(), value);
    }

  private:
    HRESULT Wait(ID3D12Device* device, ID3D12Fence* fence, UINT64 value)
    {
        const HRESULT armed = fence->SetEventOnCompletion(value, m_Event);
        if (FAILED(armed))
        {
            return armed; // No event was registered, so waiting could block forever.
        }
        for (;;)
        {
            const DWORD result = WaitForSingleObject(m_Event, 500);
            if (result == WAIT_FAILED)
            {
                return HRESULT_FROM_WIN32(GetLastError());
            }
            const UINT64 completed = fence->GetCompletedValue();
            if (completed == UINT64_MAX)
            {
                return DXGI_ERROR_DEVICE_REMOVED;
            }
            if (completed >= value)
            {
                return S_OK;
            }
            // A long frame is not completion. Stop only on a confirmed error.
            const HRESULT reason = device->GetDeviceRemovedReason();
            if (FAILED(reason))
            {
                return reason;
            }
        }
    }

    Microsoft::WRL::ComPtr<ID3D12Fence> m_Submissions;
    Microsoft::WRL::ComPtr<ID3D12Fence> m_Drains;
    std::atomic<UINT64> m_LastSubmission{0};
    std::atomic<UINT64> m_DrainCount{0};
    std::mutex m_WaitLock;
    HANDLE m_Event = nullptr;
};
