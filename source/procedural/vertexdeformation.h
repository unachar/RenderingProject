#pragma once
#include "pch.h"
#include "ecs.h"

struct VertexDeformationView
{
    ID3D12Resource* CurrentResource = nullptr;
    ID3D12Resource* PreviousResource = nullptr;
    D3D12_GPU_VIRTUAL_ADDRESS MeshletBounds = 0;
    D3D12_VERTEX_BUFFER_VIEW CurrentView{};
    D3D12_VERTEX_BUFFER_VIEW PreviousView{};
    uint64_t GeometryRevision = 0;
    uint64_t SharedGeneration = 0; // Nonzero only for immutable, frame-shared geometry.
    // チャンク Plane のプール。0 以外なら、同じプールのタイルは PoolMeshletBase を変えるだけで 1 回の ExecuteIndirect にまとめて描ける。
    D3D12_GPU_VIRTUAL_ADDRESS PoolVertices = 0;
    D3D12_GPU_VIRTUAL_ADDRESS PoolBounds = 0;
    UINT PoolMeshletBase = 0;
};

class VertexDeformation
{
  public:
    static bool PreparePipeline();
    static bool HasDisplacedPlane();
    static bool CanTileDisplacedPlane(EntityID entity);
    static bool IsRequested(EntityID entity);
    // ディスプレイスメントをリアルタイム計算（マテリアルグラフの式を頂点ごとに評価）で作るか。
    // 画面のテッセレーション（Nanite）は高さマップを読むので、これが true のものは頂点の変形で描く
    static bool UsesRealtimeDisplacement(EntityID entity);
    // 安全なフレームアロケーターのリセット後、ジオメトリの各パスより前に一度だけ呼ぶ。
    static void PrepareFrame(ID3D12GraphicsCommandList* commandList, UINT frameIndex);
    static bool TryResolveMesh(EntityID entity, VertexDeformationView& output);
    static bool TryResolveStaticMesh(EntityID entity, UINT meshIndex, VertexDeformationView& output,
                                     int outlineMode = -1);
    static bool TryGetLocalBounds(EntityID entity, XMFLOAT3& center, XMFLOAT3& extents);
    // ピクセル単位の細部法線のパラメーター（ConstantBuffer3D::DisplacementDetail0 / 1）。無効なら false
    static bool GetPixelDetail(EntityID entity, XMFLOAT4& detail0, XMFLOAT4& detail1);
    // チャンク Plane（タイル / 所有者）を Nanite のメッシュシェーダーで描くときの高さマップの UV オフセット
    // （ワールド連続。六角タイリングで隣のタイルと同じ高さになる）。チャンクの対象でなければ false
    static bool GetChunkPlaneUvOffset(EntityID entity, XMFLOAT2& offset);
    static void ResetHistory(EntityID entity);
    static void Shutdown();
    static UINT GetDispatchCount();
};

