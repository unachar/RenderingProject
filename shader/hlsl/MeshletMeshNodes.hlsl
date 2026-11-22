// =====================================================================================================
// メッシュレット経路の Work Graph（mesh nodes / Agility SDK 1.715.0-preview）
//  従来：MeshletCullingCS → BuildMeshDispatchCS（1 スレッドで DispatchMesh 引数を作る）→ ExecuteIndirect
//  これ：MeshletCullingCS（可視リストと件数を書く）→ DispatchGraph 1 回
//        MLLaunch（チャンクごと）→ VGClassify（メッシュレットごとに可視を確認）→ VGRaster（mesh node）
//  ・BuildMeshDispatchCS が不要。DispatchMesh の y 次元（65535 分割）の計算も要らない
//  ・可視件数は GPU が読む（CPU は知らなくてよい）。容量（Capacity）を超えた件数は GPU 側で切る
//  ・ノード名は VG の Work Graph と同じ（VGLaunch / VGClassify / VGRaster）で、C++ の作成処理を共用する
//  ・マテリアルごとの専用 PSO は VG と同じ区画配列（VGRaster[区画]）で描く。メッシュレットの並べ替え
//    （MaterialGraphPartitionCS の 4 パス）も区画ごとの ExecuteIndirect も要らない
// MESHLET_VELOCITY を定義すると Velocity 版
// =====================================================================================================
#define MESHLET_MESH_NODE
#include "MeshletMS.hlsl"

// NVIDIA のプレビュードライバー対策：計算ノードの「最大グループ数 × 出力レコード数」を 131072 以下にする
// （詳細は VirtualGeometryMeshNodes.hlsl）。メッシュレットを 131070 個ずつのチャンクで処理し、
// 振り分けノードは 1 スレッド = メッシュレット 1 個（64 スレッド × 最大 2048 グループ）
#define ML_CLASSIFY_THREADS 64
#define ML_CLASSIFY_MAX_GROUPS 2048
// チャンクの大きさは C++ の VirtualGeometryMeshNodes::ChunkClusters と一致させる
#define ML_CHUNK_ITEMS (65535 * 2)

// CPU 入力レコード（C++ の VirtualGeometryMeshNodes::DispatchPipline と一致させる）
struct MLLaunchRecord
{
    uint Chunk;
    uint Capacity; // 可視リストの容量（カリングの Statistics[1] はこれを超えて数えることがある）
};

struct MLClassifyRecord
{
    uint3 Grid : SV_DispatchGrid;
    uint Base; // このチャンクの先頭の可視番号
    uint End;  // このチャンクの終わり（含まない。容量で切った後）
};

[Shader("node")]
[NodeLaunch("broadcasting")]
[NodeDispatchGrid(1, 1, 1)]
[NumThreads(1, 1, 1)]
[NodeId("VGLaunch", 0)]
void VGLaunch(DispatchNodeInputRecord<MLLaunchRecord> input,
              [MaxRecords(1)] [NodeId("VGClassify", 0)] NodeOutput<MLClassifyRecord> classify)
{
    const uint count = min(Statistics.Load(4), input.Get().Capacity);
    const uint base = input.Get().Chunk * ML_CHUNK_ITEMS;
    const uint items = base < count ? min(count - base, (uint)ML_CHUNK_ITEMS) : 0u;
    GroupNodeOutputRecords<MLClassifyRecord> record = classify.GetGroupNodeOutputRecords(items != 0 ? 1 : 0);
    if (items != 0)
    {
        record.Get().Grid = uint3((items + ML_CLASSIFY_THREADS - 1) / ML_CLASSIFY_THREADS, 1, 1);
        record.Get().Base = base;
        record.Get().End = base + items;
    }
    record.OutputComplete();
}

#ifndef VG_SLOT_COUNT
#define VG_SLOT_COUNT 0
#endif
// 区画の数（汎用 + 専用 PSO の上限 64）。C++ の VirtualGeometryMeshNodes::MaxSlots と一致させる
#define ML_SLOT_ARRAY_SIZE 65

// マテリアル → 区画。0 = 汎用のピクセルシェーダー、k + 1 = 専用 PSO の k 番目のマテリアル
// （表 VG_SLOT_MATERIALS は C++ がコンパイル時に埋め込む。専用 PSO の組が変わったら作り直す）
uint MLMaterialSlot(uint material)
{
#if VG_SLOT_COUNT > 0
    const uint materials[VG_SLOT_COUNT] = {VG_SLOT_MATERIALS};
    [loop] for (uint index = 0; index < VG_SLOT_COUNT; ++index)
    {
        if (materials[index] == material)
        {
            return index + 1;
        }
    }
#endif
    return 0;
}

// 1 スレッド = メッシュレット 1 個（64 個 / グループ。以前は 1 スレッドのグループで 1 個ずつ処理していた）。
// 可視なら、マテリアルの区画の mesh node へ 1 レコードを送る
// （従来のマテリアル区画への並べ替え MaterialGraphPartitionCS と、区画ごとの ExecuteIndirect の代わり）
[Shader("node")]
[NodeLaunch("broadcasting")]
[NodeMaxDispatchGrid(ML_CLASSIFY_MAX_GROUPS, 1, 1)]
[NumThreads(ML_CLASSIFY_THREADS, 1, 1)]
[NodeId("VGClassify", 0)]
void VGClassify(DispatchNodeInputRecord<MLClassifyRecord> input, uint3 group : SV_GroupID, uint lane : SV_GroupIndex,
                [MaxRecords(ML_CLASSIFY_THREADS)] [NodeId("VGRaster")] [NodeArraySize(ML_SLOT_ARRAY_SIZE)]
                [AllowSparseNodes] NodeOutputArray<MLRasterRecord> raster)
{
    const uint index = input.Get().Base + group.x * ML_CLASSIFY_THREADS + lane;
    bool active = index < input.Get().End;
#ifdef MESHLET_VELOCITY
    if (active)
    {
        const GPUInstanceData velocityInstance = Instances[Visible[index].x];
        bool moving = (velocityInstance.Flags & 8u) != 0u;
        [unroll] for (uint row = 0u; row < 4u; ++row)
        {
            if (any(velocityInstance.World[row] != velocityInstance.PreviousWorld[row]))
            {
                moving = true;
            }
        }
        active = moving;
    }
#endif
    uint slot = 0;
#if VG_SLOT_COUNT > 0
    if (active)
    {
        slot = MLMaterialSlot(Instances[Visible[index].x].MaterialIndex);
    }
#endif
    // 送るものをグループ内で詰め、グループ単位のレコード（動作実績のある形）でまとめて送る。
    // 区画（専用 PSO）があるときは、区画ごとにグループ内で一様なループで送る
#if VG_SLOT_COUNT > 0
    for (uint target = 0; target <= VG_SLOT_COUNT; ++target)
    {
        const bool mine = active && slot == target;
        uint position, total;
        MeshNodeCompact(mine, lane, position, total);
        if (total != 0)
        {
            GroupNodeOutputRecords<MLRasterRecord> records = raster[target].GetGroupNodeOutputRecords(total);
            if (mine)
            {
                records.Get(position).VisibleIndex = index;
            }
            records.OutputComplete();
        }
    }
#else
    uint position, total;
    MeshNodeCompact(active, lane, position, total);
    GroupNodeOutputRecords<MLRasterRecord> records = raster[0].GetGroupNodeOutputRecords(total);
    if (active)
    {
        records.Get(position).VisibleIndex = index;
    }
    records.OutputComplete();
#endif
}
