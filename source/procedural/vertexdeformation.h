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
    // 非チャンクの Nanite ディスプレイスメントメッシュについて、DXR BLAS と画面の細分化格子を一致させるための
    // 最大辺分割レベル（0〜7、VirtualGeometryMS の 2^L 分割に対応）を返す。対象外なら false
    static bool GetNativeDisplacementMaxLevel(EntityID entity, uint32_t& outLevel);
    static void ResetHistory(EntityID entity);
    static void Shutdown();
    static UINT GetDispatchCount();
};

