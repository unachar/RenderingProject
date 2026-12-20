#pragma once
#include "rendergraph.h"
#include "gpuscene/gpuscenebuffer.h"
#include <array>
#include <vector>

namespace MeshShaderRenderer
{
    struct Settings
    {
        bool Enabled = true, Frustum = true, Cone = true, Occlusion = true, Clusters = true;
        bool Colors = false, DebugReadback = false;
        bool MeshletBounds = false, ClusterBounds = false, ConeAxes = false;
        float Bias = 0.001f;
        uint32_t MaxMeshlets = 2000000;
    };

    Settings& GetSettings();
    const std::vector<std::array<uint32_t, 4>>& DebugRecords();
    void QuerySupport(ID3D12Device* device);
    bool PreparePipelines();
    bool Supported();
    bool IsActive();
    // VRS Tier 2（メッシュシェーダーが三角形ごとに画素レートを出せる）に対応しているか
    bool CoarseShadingSupported();
    bool NativeReady();
    // ディスプレイスメント付きプリミティブの有無を見ない判定（Nanite で描けるかの事前判定に使う）
    bool NativePipelineReady();
    void Prepare(RenderGraph& graph, RenderGraph::ResourceHandle instances, RenderGraph::ResourceHandle objects,
                 RenderGraph::ResourceHandle count, RenderGraph::ResourceHandle commands,
                 ID3D12Resource* objectResource, ID3D12Resource* countResource, ID3D12Resource* commandsResource,
                 uint32_t capacity, uint32_t maxPossibleObjects, uint32_t meshes);
    bool Draw(ID3D12GraphicsCommandList* commands, GpuSceneBuffer& globalVertices);
    bool DrawSecondPass(ID3D12GraphicsCommandList* commands, GpuSceneBuffer& globalVertices);
    bool DrawVelocity(ID3D12GraphicsCommandList* commands, GpuSceneBuffer& globalVertices);
    void DrawDebug();
    void EndFrame();
    ID3D12Resource* VisibleBuffer();
    ID3D12Resource* StatisticsBuffer();

    struct NativeRoutingSample
    {
        uint32_t SelectedClusters = 0, LeafClusters = 0, SuccessfulInstances = 0;
        std::string Error;
    };

    // 同期的な検証キャプチャ。通常の描画では呼ばない。
    NativeRoutingSample CaptureNativeRouting();
    void Shutdown();
} // 名前空間 MeshShaderRenderer

