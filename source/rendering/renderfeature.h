#pragma once

#include <cmath>
#include <cstdint>

// ハードウェア対応の有無だけを示す。GPU コマンドを記録する前に各機能でシェーダーの可用性と
// 実行時リソースの準備完了を確認する必要がある。
namespace RenderFeature
{
    struct Capabilities
    {
        bool MeshShader = false;
        bool Raytracing = false;
        bool SamplerFeedback = false;
        bool ReservedResources = false;
        bool BindlessResources = false;
        // SM6.2 のネイティブ 16bit 演算（-enable-16bit-types）。Requirements には含めない（各シェーダーが自動で退避）。
        bool Native16BitShaderOps = false;
        uint32_t LinearAlgebraTier = 0;
        // Work Graphs（Tier 1.0 以上）と Mesh Nodes（Tier 1.1 以上。Agility SDK 1.715.0-preview で確認）。
        // 判定のみで、Requirements / Evaluate の対象には含めない。
        bool WorkGraphs = false;
        bool MeshNodes = false;
        // Shader Model 6.10 および Agility SDK 1.722+ の拡張機能。各パスが対応有無で自動切り替え・フォールバックする。
        bool ShaderModel610 = false;
        bool ExplicitPsdbs = false;
        bool UavOfDepthStencil = false;
        uint32_t MaxGroupSharedMemoryCS = 32768;
        uint32_t MaxGroupSharedMemoryAS = 32768;
        uint32_t MaxGroupSharedMemoryMS = 28672;
        bool RaytracingClusters = false;
        // DXR 1.2（Raytracing Tier 1.2）+ SM 6.9：Shader Execution Reordering（MaybeReorderThread / HitObject）。
        bool ShaderExecutionReordering = false;
    };

    struct Requirements
    {
        bool MeshShader = false;
        bool Raytracing = false;
        bool SamplerFeedback = false;
        bool ReservedResources = false;
    };

    struct Budget
    {
        // ゼロは設定上の上限なしを表すが、確保失敗を無視する意味ではない。
        uint64_t GpuMemoryBytes = 0;
        uint64_t UploadBytesPerFrame = 0;
        double GpuTimeMs = 0.0;
    };

    struct Usage
    {
        uint64_t GpuMemoryBytes = 0;
        uint64_t UploadBytes = 0;
        double GpuTimeMs = 0.0;
    };

    enum class Status
    {
        Disabled,
        Ready,
        UnsupportedHardware,
        BudgetExceeded,
        InvalidMeasurement
    };

    inline Status Evaluate(bool enabled, const Capabilities& caps, const Requirements& requirements,
                           const Budget& budget, const Usage& usage)
    {
        if (!enabled)
        {
            return Status::Disabled;
        }
        if ((requirements.MeshShader && !caps.MeshShader) || (requirements.Raytracing && !caps.Raytracing) ||
            (requirements.SamplerFeedback && !caps.SamplerFeedback) ||
            (requirements.ReservedResources && !caps.ReservedResources))
        {
            return Status::UnsupportedHardware;
        }
        if (!std::isfinite(usage.GpuTimeMs) || usage.GpuTimeMs < 0.0 || !std::isfinite(budget.GpuTimeMs) ||
            budget.GpuTimeMs < 0.0)
        {
            return Status::InvalidMeasurement;
        }
        if ((budget.GpuMemoryBytes != 0 && usage.GpuMemoryBytes > budget.GpuMemoryBytes) ||
            (budget.UploadBytesPerFrame != 0 && usage.UploadBytes > budget.UploadBytesPerFrame) ||
            (budget.GpuTimeMs > 0.0 && usage.GpuTimeMs > budget.GpuTimeMs))
        {
            return Status::BudgetExceeded;
        }
        return Status::Ready;
    }
} // 名前空間 RenderFeature
