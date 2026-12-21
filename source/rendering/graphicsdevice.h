#pragma once
#include "rendererstate.h"
#include "renderfeature.h"

class GraphicsDevice : protected RendererState
{
  public:
    static bool Init(HWND hwnd);
    static void Uninit();

    static UINT GetWidth()
    {
        return m_Width;
    }

    static UINT GetHeight()
    {
        return m_Height;
    }

    static UINT GetOutputWidth()
    {
        if (m_OutputWidth > 0)
        {
            return m_OutputWidth;
        }
        return m_Width;
    }

    static UINT GetOutputHeight()
    {
        if (m_OutputHeight > 0)
        {
            return m_OutputHeight;
        }
        return m_Height;
    }

    static ID3D12Resource* GetDepthStencilResource()
    {
        return m_DepthStencilBuffer.Get();
    }

    static UINT GetSceneWidth()
    {
        return m_SceneWidth;
    }

    static const XMFLOAT4X4& GetPreviousViewMatrix()
    {
        return m_PrevViewMatrix;
    }

    static const XMFLOAT4X4& GetPreviousProjectionMatrix()
    {
        return m_PrevProjMatrix;
    }

    static UINT GetSceneHeight()
    {
        return m_SceneHeight;
    }

    static UINT GetFrameIndex()
    {
        return m_FrameIndex;
    }

    static float GetSceneAspectRatio()
    {
        float h = static_cast<float>(GetSceneHeight());
        if (h <= 0.0f)
        {
            return 1.0f;
        }
        return static_cast<float>(GetSceneWidth()) / h;
    }

    static ID3D12Device* GetDevice()
    {
        return m_Device.Get();
    }

    static ID3D12GraphicsCommandList* GetCommandList()
    {
        return m_CommandList.Get();
    }

    static bool CheckDeviceHealth(HRESULT operationResult, const char* operation);
    // デバイスが削除された（TDR など）。以降の D3D12 呼び出しはすべて失敗する
    static bool IsDeviceRemoved();
    static bool WaitForGpuIdle();
    static void SubmitForExternalCompute();
    static bool GpuBasedValidationEnabled();
    static const RenderFeature::Capabilities& GetFeatureCapabilities();

    static ID3D12CommandQueue* GetCommandQueue()
    {
        return m_CommandQueue.Get();
    }

    static UINT64 GetPendingSubmissionFence()
    {
        return m_QueueTimeline.PendingSubmission();
    }

    static UINT64 GetCompletedFence()
    {
        return m_QueueTimeline.CompletedSubmission();
    }

    static UINT64 GetIdleSignalCount()
    {
        return m_QueueTimeline.DrainCount();
    }

    static ID3D12Resource* GetBackBuffer(UINT index)
    {
        return index < g_kFRAME_COUNT ? m_RenderTargets[index].Get() : nullptr;
    }
};

