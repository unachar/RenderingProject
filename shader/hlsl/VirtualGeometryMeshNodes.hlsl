// =====================================================================================================
// Virtual Geometry の Work Graph（mesh nodes / Agility SDK 1.715.0-preview）
//  従来の経路：トラバーサル → マテリアルビン（Reset / Count / Prefix / Scatter の 4 パス）→ ビンごとに ExecuteIndirect
//  この経路  ：トラバーサル → VGLaunch（チャンクごと）→ VGClassify（クラスターごとにテッセレーションと
//              マテリアルの区画を決める）→ VGRaster[区画]（mesh node。区画ごとに別のピクセルシェーダーを持つ）
//  ・入力レコード = チャンク番号（CPU 入力）。可視クラスター数は GPU が読むので、CPU は件数を知らなくてよい
//  ・区画 0 = 汎用のピクセルシェーダー、区画 k + 1 = 専用 PSO（MaterialGraphSpecialization）の k 番目のマテリアル
//  ・区画の表（VG_SLOT_MATERIALS）は C++ がコンパイル時に埋め込む（専用 PSO の組が変わったら作り直す）
// ライブラリ（lib_6_9）としてプレビュー版 DXC でコンパイルする。VIRTUAL_GEOMETRY_VELOCITY を定義すると Velocity 版
// =====================================================================================================
#define VIRTUAL_GEOMETRY_MESH_NODE
#include "VirtualGeometryMS.hlsl"

#ifndef VG_SLOT_COUNT
#define VG_SLOT_COUNT 0
#endif
// 区画の数（汎用 + 専用 PSO の上限 64）。C++ の VirtualGeometryMeshNodes::MaxSlots と一致させる
#define VG_SLOT_ARRAY_SIZE 65

uint VGMaterialSlot(uint material)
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

// NVIDIA のプレビュードライバー（RTX 3050 Laptop / Agility SDK 1.715.0-preview で確認）は、計算ノードが宣言する
// 「最大グループ数 × 出力レコード数の上限」が大きい（約 52 万以上）と CreateStateObject 中に内部エラーを起こし、
// デバイスを削除する（DXGI_ERROR_DRIVER_INTERNAL_ERROR）。65535 x 2 グループ × 1 レコードまでは作成できる。
// そこでクラスターを 131070 個ずつの「チャンク」に分け、CPU 入力でチャンク番号のレコードを渡す。
// 各 VGLaunch が GPU 上の実際の件数を読み、クラスターがあるチャンクだけ VGClassify を起動する
#define VG_CLASSIFY_MAX_X 65535
#define VG_CLASSIFY_MAX_Y 2
#define VG_CHUNK_CLUSTERS (VG_CLASSIFY_MAX_X * VG_CLASSIFY_MAX_Y)

// CPU 入力レコード（C++ の VirtualGeometryMeshNodes::Dispatch と一致させる）
struct VGLaunchRecord
{
    uint Chunk;
};

struct VGClassifyRecord
{
    uint3 Grid : SV_DispatchGrid;
    uint Base; // このチャンクの先頭の可視クラスター番号
};

// エントリー：固定グリッド（1 グループ・1 スレッド）。可変グリッドのエントリーも同じ内部エラーになる
[Shader("node")]
[NodeLaunch("broadcasting")]
[NodeDispatchGrid(1, 1, 1)]
[NumThreads(1, 1, 1)]
[NodeId("VGLaunch", 0)]
void VGLaunch(DispatchNodeInputRecord<VGLaunchRecord> input,
              [MaxRecords(1)] [NodeId("VGClassify", 0)] NodeOutput<VGClassifyRecord> classify)
{
    const uint count = Statistics.Load(4);
    const uint base = input.Get().Chunk * VG_CHUNK_CLUSTERS;
    const uint clusters = base < count ? min(count - base, (uint)VG_CHUNK_CLUSTERS) : 0u;
    GroupNodeOutputRecords<VGClassifyRecord> record = classify.GetGroupNodeOutputRecords(clusters != 0 ? 1 : 0);
    if (clusters != 0)
    {
        const uint x = min(clusters, (uint)VG_CLASSIFY_MAX_X);
        record.Get().Grid = uint3(x, (clusters + x - 1) / x, 1);
        record.Get().Base = base;
    }
    record.OutputComplete();
}

groupshared uint VGClassifyLevel;

// 1 グループ = 可視クラスター 1 個（増幅シェーダーと同じ 32 レーンで三角形を分担）
[Shader("node")]
[NodeLaunch("broadcasting")]
[NodeMaxDispatchGrid(VG_CLASSIFY_MAX_X, VG_CLASSIFY_MAX_Y, 1)]
[NumThreads(32, 1, 1)]
[NodeId("VGClassify", 0)]
void VGClassify(DispatchNodeInputRecord<VGClassifyRecord> input, uint3 group : SV_GroupID, uint lane : SV_GroupIndex,
                [MaxRecords(1)] [NodeId("VGRaster")] [NodeArraySize(VG_SLOT_ARRAY_SIZE)] [AllowSparseNodes]
                NodeOutputArray<VGRasterRecord> raster)
{
    const uint count = Statistics.Load(4);
    const uint localIndex = input.Get().Base + group.x + group.y * input.Get().Grid.x;
    const bool active = localIndex < count;
    VisibleVirtualCluster item = (VisibleVirtualCluster)0;
    uint triangleCount = 0u;
    bool emitVelocity = true;
    uint laneLevel = 0u;
    if (active)
    {
        item = Visible[localIndex];
        const VirtualGeometryGPUCluster cluster = Clusters[item.ClusterIndex];
        triangleCount = cluster.TriangleCount;
#ifdef VIRTUAL_GEOMETRY_VELOCITY
        const GPUInstanceData velocityInstance = Instances[item.InstanceIndex];
        const float4 velocityDisplacement = LoadSceneDisplacement(Materials, item.MaterialIndex);
        emitVelocity = NativeClusterNeedsVelocity(velocityInstance, velocityDisplacement);
#else
        // 深度出力の有無で PS を分けて 2 回描くとき（グラフを 2 つ発行）、このパスの対象外のマテリアルは描かない
        emitVelocity = NativeMaterialInDepthFilter(item.MaterialIndex);
#endif
        if (emitVelocity)
        {
            laneLevel = NativeLaneSubdivision(item, cluster, lane, 32);
        }
    }
    // 32 スレッド = 1 ウェーブ以上の環境では WaveActiveMax だけで完結させ、グループ同期と共有アトミックを省く。
    uint level = WaveActiveMax(laneLevel);
    if (WaveGetLaneCount() < 32u)
    {
        if (lane == 0u)
        {
            VGClassifyLevel = 0u;
        }
        GroupMemoryBarrierWithGroupSync();
        if (WaveIsFirstLane() && level != 0u)
        {
            InterlockedMax(VGClassifyLevel, level);
        }
        GroupMemoryBarrierWithGroupSync();
        level = VGClassifyLevel;
    }
    const uint meshGroups = (active && emitVelocity) ? DisplacementMeshGroupCount(triangleCount, level) : 0u;
    // 区画・件数はグループ内で一様（クラスターが 1 個なので）
    const uint slot = active ? VGMaterialSlot(item.MaterialIndex) : 0u;
    GroupNodeOutputRecords<VGRasterRecord> record = raster[slot].GetGroupNodeOutputRecords(meshGroups != 0 ? 1 : 0);
    if (meshGroups != 0 && lane == 0)
    {
        record.Get().DispatchGrid = meshGroups;
        record.Get().VisibleIndex = localIndex;
        record.Get().Subdivision = level;
    }
    record.OutputComplete();
}
