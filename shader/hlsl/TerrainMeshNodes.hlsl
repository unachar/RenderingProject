// =====================================================================================================
// チャンク地形（Plane タイル）の Work Graph（mesh nodes / Agility SDK 1.715.0-preview）
//  従来：増幅シェーダー（MeshVisibility.hlsl の ASMain）→ メッシュシェーダー（MSMain）。タイルごとに DispatchMesh を
//        ページ分割（65535 グループ）して発行していた
//  これ：DispatchGraph 1 回（タイルごと）
//        VGLaunch（チャンクごと）→ VGClassify（メッシュレットごとに視錐台・Hi-Z で判定）→ VGRaster（mesh node）
//  ・頂点は従来と同じ、コンピュート（VertexDeformationCS）が書いた変形済みの頂点バッファを読む。
//    画面・影・レイトレーシングで同じ頂点なので、細分化の違いによる自己遮蔽は起きない
//  ・ページ分割（65535）が要らない。メッシュレット数の上限は VG と同じ（131070 個 × 32 チャンク）
//  ・ノード名は VG・メッシュレット・GPU 駆動の Work Graph と同じ（C++ の作成処理を共用する）
// ルート引数・定数は MeshVisibility.hlsl と同じ（MeshShaderPipeline::BindMeshGeometry が設定する）
// =====================================================================================================
#define MESH_VISIBILITY_NODE
#include "MeshVisibility.hlsl"

#define TN_CLASSIFY_MAX_X 65535
#define TN_CLASSIFY_MAX_Y 2
#define TN_CHUNK_ITEMS (TN_CLASSIFY_MAX_X * TN_CLASSIFY_MAX_Y)
// 区画の数。C++ の VirtualGeometryMeshNodes::MaxSlots と一致させる（地形は区画 0 だけを使う）
#define TN_SLOT_ARRAY_SIZE 65

// CPU 入力レコード（C++ の VirtualGeometryMeshNodes::DispatchPipline と一致させる）
struct TNLaunchRecord
{
    uint Chunk;
    uint Capacity; // このタイルのメッシュレット数
};

struct TNClassifyRecord
{
    uint3 Grid : SV_DispatchGrid;
    uint Base;  // このチャンクの先頭のメッシュレット番号
    uint Count; // メッシュレット数
};

struct TNRasterRecord
{
    uint MeshletIndex;
};

[Shader("node")]
[NodeLaunch("broadcasting")]
[NodeDispatchGrid(1, 1, 1)]
[NumThreads(1, 1, 1)]
[NodeId("VGLaunch", 0)]
void VGLaunch(DispatchNodeInputRecord<TNLaunchRecord> input,
              [MaxRecords(1)] [NodeId("VGClassify", 0)] NodeOutput<TNClassifyRecord> classify)
{
    const uint count = input.Get().Capacity;
    const uint base = input.Get().Chunk * TN_CHUNK_ITEMS;
    const uint items = base < count ? min(count - base, (uint)TN_CHUNK_ITEMS) : 0u;
    GroupNodeOutputRecords<TNClassifyRecord> record = classify.GetGroupNodeOutputRecords(items != 0 ? 1 : 0);
    if (items != 0)
    {
        const uint x = min(items, (uint)TN_CLASSIFY_MAX_X);
        record.Get().Grid = uint3(x, (items + x - 1) / x, 1);
        record.Get().Base = base;
        record.Get().Count = count;
    }
    record.OutputComplete();
}

// 1 グループ = メッシュレット 1 個（増幅シェーダーと同じ 64 レーンで境界を求め、視錐台・Hi-Z で判定する）。
// 見えるなら mesh node へ 1 レコードを送る
[Shader("node")]
[NodeLaunch("broadcasting")]
[NodeMaxDispatchGrid(TN_CLASSIFY_MAX_X, TN_CLASSIFY_MAX_Y, 1)]
[NumThreads(64, 1, 1)]
[NodeId("VGClassify", 0)]
void VGClassify(DispatchNodeInputRecord<TNClassifyRecord> input, uint3 group : SV_GroupID,
                uint threadIndex : SV_GroupIndex,
                [MaxRecords(1)] [NodeId("VGRaster")] [NodeArraySize(TN_SLOT_ARRAY_SIZE)] [AllowSparseNodes]
                NodeOutputArray<TNRasterRecord> raster)
{
    // グループ内で一様（グループ番号だけで決まる）なので、以降のバリアは全レーンが通る
    const uint local = input.Get().Base + group.x + group.y * input.Get().Grid.x;
    const bool active = local < input.Get().Count;
    const uint meshlet = MeshletBase + local;
    if (threadIndex == 0)
    {
        MeshletVisible = 0u;
    }
    GroupMemoryBarrierWithGroupSync();
    if (active)
    {
        if (MeshIndexMode >= 3u)
        {
            if (threadIndex == 0)
            {
                // キャッシュ済みの境界は、使わないインデックスの位置に結び付く
                const uint address = meshlet * MeshletBoundsStride;
                CullMeshlet(meshlet, asfloat(MeshIndices.Load3(address)), asfloat(MeshIndices.Load3(address + 16u)));
            }
        }
        else
        {
            const uint firstIndex = meshlet * MeshletElementCount + threadIndex * 3u;
            float3 low = MeshletBoundsLimit;
            float3 high = -MeshletBoundsLimit;
            if (firstIndex + 2u < MeshIndexCount)
            {
                [unroll] for (uint corner = 0; corner < 3; ++corner)
                {
                    const float3 position = MeshVertices[LoadMeshIndex(firstIndex + corner)].Position;
                    low = min(low, position);
                    high = max(high, position);
                }
            }
            ReduceMeshletBounds(threadIndex, low, high);
            if (threadIndex == 0)
            {
                CullMeshlet(meshlet, MeshletMinimum[0], MeshletMaximum[0]);
            }
        }
    }
    GroupMemoryBarrierWithGroupSync();
    const bool visible = active && MeshletVisible != 0u;
    GroupNodeOutputRecords<TNRasterRecord> record = raster[0].GetGroupNodeOutputRecords(visible ? 1 : 0);
    if (visible && threadIndex == 0)
    {
        record.Get().MeshletIndex = meshlet;
    }
    record.OutputComplete();
}

// 1 レコード = 見えるメッシュレット 1 個（頂点は三角形ごとに 3 つ。MeshVisibility.hlsl の MSMain と同じ出力）
[Shader("node")]
[NodeLaunch("mesh")]
[NodeDispatchGrid(1, 1, 1)]
[NumThreads(64, 1, 1)]
[OutputTopology("triangle")]
[NodeId("VGRaster", 0)]
void VGRasterNode(DispatchNodeInputRecord<TNRasterRecord> nodeInput, uint threadIndex : SV_GroupIndex,
                  out vertices PSInput3D outputVertices[MeshletElementCount],
                  out indices uint3 outputTriangles[MeshletTriangleCount])
{
    const uint firstIndex = nodeInput.Get().MeshletIndex * MeshletElementCount;
    const uint indexLimit = MeshIndexLimit();
    const uint remainingIndices = firstIndex < indexLimit ? indexLimit - firstIndex : 0u;
    const uint primitiveCount = min(remainingIndices / 3u, MeshletTriangleCount);
    SetMeshOutputCounts(primitiveCount * 3u, primitiveCount);
    if (threadIndex >= primitiveCount)
    {
        return;
    }
    const uint outputBase = threadIndex * 3u;
    outputVertices[outputBase + 0u] = BuildMeshVertex(LoadMeshIndex(firstIndex + outputBase + 0u));
    outputVertices[outputBase + 1u] = BuildMeshVertex(LoadMeshIndex(firstIndex + outputBase + 1u));
    outputVertices[outputBase + 2u] = BuildMeshVertex(LoadMeshIndex(firstIndex + outputBase + 2u));
    outputTriangles[threadIndex] = uint3(outputBase, outputBase + 1u, outputBase + 2u);
}
