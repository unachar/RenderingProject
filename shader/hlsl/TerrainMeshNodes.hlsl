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
// カリングはすべてグラフの中（GPU）で判定する：
//  ・VGLaunch：タイル単位（GPU のオブジェクトカリングの述語を読む。SetPredication は使わない）
//  ・VGClassify：1 スレッド = メッシュレット 1 個（64 個 / グループ）。境界（キャッシュ済み、または三角形から求める）を
//    視錐台・Hi-Z（2 段階のオクルージョン）で判定し、見えるものだけ mesh node へ送る
//  ・VGRaster：三角形ごとに視錐台・背面・微小三角形（画素の中心を覆わない）を判定し、残る三角形だけを詰めて出力する
// ルート引数・定数は MeshVisibility.hlsl と同じ（MeshShaderPipeline::BindMeshGeometry が設定する）
// =====================================================================================================
#define MESH_VISIBILITY_NODE
#include "MeshVisibility.hlsl"
#include "MeshNodeCulling.hlsli"

// NVIDIA のプレビュードライバー対策：計算ノードの「最大グループ数 × 出力レコード数」を 131072 以下にする
// （詳細は VirtualGeometryMeshNodes.hlsl）。64 スレッド × 2048 グループ = 131072 個 / チャンク
#define TN_CLASSIFY_THREADS 64
#define TN_CLASSIFY_MAX_GROUPS 2048
// チャンクの大きさは C++ の VirtualGeometryMeshNodes::ChunkClusters と一致させる
#define TN_CHUNK_ITEMS (65535 * 2)
// 区画の数。C++ の VirtualGeometryMeshNodes::MaxSlots と一致させる（地形は区画 0 だけを使う）
#define TN_SLOT_ARRAY_SIZE 65

// GPU のオブジェクトカリング（GpuObjectCulling）の、このタイルの述語（uint64、0 = 見えない）。
// C++ がルート 9（インスタンス用の枠）に述語のアドレスを結び付け、レコードの Flags のビット 0 を立てる
ByteAddressBuffer TNPredicate : register(t0, space2);

// CPU 入力レコード（C++ の VirtualGeometryMeshNodes::DispatchPipline と一致させる）
struct TNLaunchRecord
{
    uint Chunk;
    uint Capacity; // このタイルのメッシュレット数
    uint Flags;    // ビット 0 = TNPredicate を読む
};

struct TNClassifyRecord
{
    uint3 Grid : SV_DispatchGrid;
    uint Base; // このチャンクの先頭のメッシュレット番号
    uint End;  // このチャンクの終わり（含まない）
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
    uint count = input.Get().Capacity;
    // タイル単位のカリング：GPU のオブジェクトカリングで見えないタイルは、メッシュレットの判定ごと省く
    // （以前は SetPredication で DispatchGraph を条件付きにしていた）
    if ((input.Get().Flags & 1u) != 0u && all(TNPredicate.Load2(0) == 0u))
    {
        count = 0;
    }
    const uint base = input.Get().Chunk * TN_CHUNK_ITEMS;
    const uint items = base < count ? min(count - base, (uint)TN_CHUNK_ITEMS) : 0u;
    GroupNodeOutputRecords<TNClassifyRecord> record = classify.GetGroupNodeOutputRecords(items != 0 ? 1 : 0);
    if (items != 0)
    {
        record.Get().Grid = uint3((items + TN_CLASSIFY_THREADS - 1) / TN_CLASSIFY_THREADS, 1, 1);
        record.Get().Base = base;
        record.Get().End = base + items;
    }
    record.OutputComplete();
}

// メッシュレットの境界（ローカル空間）。MeshIndexMode >= 3 はキャッシュ済みの境界、それ以外は三角形から求める
void TNMeshletBounds(uint meshlet, out float3 low, out float3 high)
{
    if (MeshIndexMode >= 3u)
    {
        // キャッシュ済みの境界は、使わないインデックスの位置に結び付く
        const uint address = meshlet * MeshletBoundsStride;
        low = asfloat(MeshIndices.Load3(address));
        high = asfloat(MeshIndices.Load3(address + 16u));
        return;
    }
    low = MeshletBoundsLimit;
    high = -MeshletBoundsLimit;
    const uint first = meshlet * MeshletElementCount;
    [loop] for (uint corner = 0; corner < MeshletElementCount; corner += 3u)
    {
        if (first + corner + 2u >= MeshIndexCount)
        {
            break;
        }
        [unroll] for (uint k = 0; k < 3; ++k)
        {
            const float3 position = MeshVertices[LoadMeshIndex(first + corner + k)].Position;
            low = min(low, position);
            high = max(high, position);
        }
    }
}

// 1 スレッド = メッシュレット 1 個。見えるなら mesh node へ 1 レコードを送る
// （以前は 64 レーンで 1 個を判定し、キャッシュ済みの境界では 63 レーンが遊んでいた）
[Shader("node")]
[NodeLaunch("broadcasting")]
[NodeMaxDispatchGrid(TN_CLASSIFY_MAX_GROUPS, 1, 1)]
[NumThreads(TN_CLASSIFY_THREADS, 1, 1)]
[NodeId("VGClassify", 0)]
void VGClassify(DispatchNodeInputRecord<TNClassifyRecord> input, uint3 group : SV_GroupID,
                uint threadIndex : SV_GroupIndex,
                [MaxRecords(TN_CLASSIFY_THREADS)] [NodeId("VGRaster")] [NodeArraySize(TN_SLOT_ARRAY_SIZE)]
                [AllowSparseNodes] NodeOutputArray<TNRasterRecord> raster)
{
    const uint local = input.Get().Base + group.x * TN_CLASSIFY_THREADS + threadIndex;
    const uint meshlet = MeshletBase + local;
    const float4x4 localToClip = mul(mul(World, View), Projection);
    const float4x4 previousLocalToClip = mul(PreviousWorld, PreviousViewProjection);
    bool visible = false;
    if (local < input.Get().End)
    {
        float3 low, high;
        TNMeshletBounds(meshlet, low, high);
        visible = MeshBoundsVisibleWithMatrices((low + high) * 0.5f, max((high - low) * 0.5f, 0.0001f), localToClip,
                                                previousLocalToClip);
    }
    // 見えるものをグループ内で詰め、グループ単位のレコード（動作実績のある形）でまとめて送る
    uint slot, total;
    MeshNodeCompactGroup(visible, threadIndex, TN_CLASSIFY_THREADS, slot, total);
    GroupNodeOutputRecords<TNRasterRecord> records = raster[0].GetGroupNodeOutputRecords(total);
    if (visible)
    {
        records.Get(slot).MeshletIndex = meshlet;
    }
    records.OutputComplete();
}

float4 TNClipPosition(uint index, float4x4 localToClip)
{
    return mul(float4(MeshVertices[index].Position, 1.0f), localToClip);
}

// 1 レコード = 見えるメッシュレット 1 個（頂点は三角形ごとに 3 つ。MeshVisibility.hlsl の MSMain と同じ出力）。
// 視錐台・背面・微小三角形で捨てた三角形は出力しない（残りを三角形番号の順に詰める）。
// MeshNodeCompactGroup をまたぐ生レジスタを uint3 だけに抑えて占有率を保ちつつ、合成行列で乗算を減らす。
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
    const uint meshletIndex = nodeInput.Get().MeshletIndex;
    const uint firstIndex = meshletIndex * MeshletElementCount;
    const uint indexLimit = MeshIndexLimit();
    const uint remainingIndices = firstIndex < indexLimit ? indexLimit - firstIndex : 0u;
    const uint primitiveCount = min(remainingIndices / 3u, MeshletTriangleCount);
    const uint inputBase = firstIndex + threadIndex * 3u;
    const float4x4 worldView = mul(World, View);
    const float4x4 localToClip = mul(worldView, Projection);
    uint3 corners = uint3(0u, 0u, 0u);
    bool keep = false;
    if (threadIndex < primitiveCount)
    {
        corners = uint3(LoadMeshIndex(inputBase), LoadMeshIndex(inputBase + 1u), LoadMeshIndex(inputBase + 2u));
        keep = !MeshNodeTriangleCulled(TNClipPosition(corners.x, localToClip), TNClipPosition(corners.y, localToClip),
                                       TNClipPosition(corners.z, localToClip), ViewportSize, MESH_NODE_CULL_BACK != 0);
    }
    uint slot, total;
    MeshNodeCompactGroup(keep, threadIndex, 64u, slot, total);
    SetMeshOutputCounts(total * 3u, total);
    if (keep)
    {
        const uint outputBase = slot * 3u;
        outputVertices[outputBase + 0u] = BuildMeshVertexFast(corners.x, meshletIndex, worldView, localToClip);
        outputVertices[outputBase + 1u] = BuildMeshVertexFast(corners.y, meshletIndex, worldView, localToClip);
        outputVertices[outputBase + 2u] = BuildMeshVertexFast(corners.z, meshletIndex, worldView, localToClip);
        outputTriangles[slot] = uint3(outputBase, outputBase + 1u, outputBase + 2u);
    }
}
