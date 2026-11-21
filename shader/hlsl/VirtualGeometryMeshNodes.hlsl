// =====================================================================================================
// Virtual Geometry の Work Graph（mesh nodes / Agility SDK 1.715.0-preview）
//  従来の経路：トラバーサル → マテリアルビン（Reset / Count / Prefix / Scatter の 4 パス）→ ビンごとに ExecuteIndirect
//  この経路  ：トラバーサル → VGClassify（クラスターごとにテッセレーションとマテリアルの区画を決める）
//              → VGRaster[区画]（mesh node。区画ごとに別のピクセルシェーダーを持つ）
//  ・入力レコード = トラバーサルが書く DispatchMesh 引数（uint3）。GPU 入力（NODE_GPU_INPUT）で読むので CPU は件数を知らなくてよい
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

// トラバーサルの DispatchMesh 引数（x = min(件数, 65535)、y = 切り上げ、z = 1）をそのまま使う
struct VGClassifyRecord
{
    uint3 Grid : SV_DispatchGrid;
};

groupshared uint VGClassifyLevel;

// 1 グループ = 可視クラスター 1 個（増幅シェーダーと同じ割り当て）
[Shader("node")]
[NodeLaunch("broadcasting")]
[NodeMaxDispatchGrid(65535, 256, 1)]
[NumThreads(32, 1, 1)]
[NodeId("VGClassify", 0)]
void VGClassify(DispatchNodeInputRecord<VGClassifyRecord> input, uint3 group : SV_GroupID, uint lane : SV_GroupIndex,
                [MaxRecords(1)] [NodeId("VGRaster")] [NodeArraySize(VG_SLOT_ARRAY_SIZE)] [AllowSparseNodes]
                NodeOutputArray<VGRasterRecord> raster)
{
    const uint count = Statistics.Load(4);
    const uint localIndex = group.x + group.y * min(count, 65535u);
    const bool active = localIndex < count;
    if (lane == 0)
    {
        VGClassifyLevel = 0;
    }
    GroupMemoryBarrierWithGroupSync();
    VisibleVirtualCluster item = (VisibleVirtualCluster)0;
    uint triangleCount = 0;
    if (active)
    {
        item = Visible[localIndex];
        const VirtualGeometryGPUCluster cluster = Clusters[item.ClusterIndex];
        triangleCount = cluster.TriangleCount;
        const uint level = NativeLaneSubdivision(item, cluster, lane, 32);
        if (level != 0)
        {
            InterlockedMax(VGClassifyLevel, level);
        }
    }
    GroupMemoryBarrierWithGroupSync();
    const uint level = VGClassifyLevel;
    uint meshGroups = 0;
    if (active)
    {
        meshGroups = level != 0 ? triangleCount * DisplacementPatchCount(level) : 1u;
    }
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
