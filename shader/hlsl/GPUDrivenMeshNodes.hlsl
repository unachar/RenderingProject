// =====================================================================================================
// GPU 駆動 Opaque の Work Graph（mesh nodes / Agility SDK 1.715.0-preview）
//  従来：GPUDrivenCompactCS → GenerateIndirectCommandsCS（24 バイトの DrawIndexed コマンド列）→ ExecuteIndirect
//  これ：GPUDrivenCompactCS（可視リストと件数）→ DispatchGraph 1 回
//        GDLaunch（チャンクごと）→ VGClassify（可視インスタンス 1 件ごとに三角形数を決める）→ VGRaster（mesh node）
//  ・コマンド列を作らずに、可視リストを直接読んでラスタへ流す（頂点シェーダー経路は従来のフォールバックとして残る）
//  ・mesh node は三角形 84 枚ずつ（1 グループ）を、グローバル頂点・インデックスバッファから直接読んで描く
//  ・三角形のカリングはグラフの中（GPU）で判定する：mesh node が三角形ごとに視錐台・背面（CULL_BACK の PSO だけ）・
//    微小三角形（画素の中心を覆わない）を判定し、残る三角形だけを詰めて頂点属性を出力する
// ノード名は VG・メッシュレットの Work Graph と同じ（C++ の作成処理を共用する）
// =====================================================================================================
#define SHADER_3D
#define SHADER_GPU_DRIVEN
#include "common.hlsl"
#include "GPUDrivenOpaque.hlsli"
#include "MeshNodeCulling.hlsli"

StructuredBuffer<uint4> GDVisible : register(t40);  // x = インスタンス、y = メッシュ
ByteAddressBuffer GDCount : register(t41);          // 0 = 可視件数
StructuredBuffer<uint4> GDGeometry : register(t42); // x = 開始インデックス、y = インデックス数、z = ベース頂点
ByteAddressBuffer GDVertices : register(t43);       // StaticModelVertex（48 バイト）
StructuredBuffer<uint> GDIndices : register(t44);

#ifdef GD_VELOCITY
// 速度版：GPUDrivenVelocityVS と同じ出力（現在・前フレームのクリップ座標）
struct GDVertex
{
    float4 Position : SV_POSITION;
    float4 CurrentClip : TEXCOORD0;
    float4 PreviousClip : TEXCOORD1;
};
#else
#define GDVertex PSInput3D
#endif

#ifdef GD_VISIBILITY
struct GDPrimitive
{
    uint PrimitiveID : SV_PrimitiveID;
};
#define GD_PRIMITIVE_PARAM , out primitives GDPrimitive outputPrimitives[84]
#else
#define GD_PRIMITIVE_PARAM
#endif

#define GD_TRIANGLES_PER_GROUP 84
// NVIDIA のプレビュードライバー対策：計算ノードの「最大グループ数 × 出力レコード数」を 131072 以下にする
// （詳細は VirtualGeometryMeshNodes.hlsl）。64 スレッド × 2048 グループ = 131072 件 / チャンク
#define GD_CLASSIFY_THREADS 64
#define GD_CLASSIFY_MAX_GROUPS 2048
// チャンクの大きさは C++ の VirtualGeometryMeshNodes::ChunkClusters と一致させる
#define GD_CHUNK_ITEMS (65535 * 2)
// 1 レコードの最大グループ数（84 x 32768 = 約 275 万三角形まで。超えた分は描かない）
#define GD_MAX_GROUPS 32768

struct GDLaunchRecord
{
    uint Chunk;
    uint Capacity; // 可視リストの容量（Compact は容量を超えて数えない）
};

struct GDClassifyRecord
{
    uint3 Grid : SV_DispatchGrid;
    uint Base; // このチャンクの先頭の可視番号
    uint End;  // このチャンクの終わり（含まない）
};

struct GDRasterRecord
{
    uint DispatchGrid : SV_DispatchGrid;
    uint InstanceID;
    uint StartIndex;
    int BaseVertex;
    uint TriangleCount;
};

[Shader("node")]
[NodeLaunch("broadcasting")]
[NodeDispatchGrid(1, 1, 1)]
[NumThreads(1, 1, 1)]
[NodeId("VGLaunch", 0)]
void GDLaunch(DispatchNodeInputRecord<GDLaunchRecord> input,
              [MaxRecords(1)] [NodeId("VGClassify", 0)] NodeOutput<GDClassifyRecord> classify)
{
    const uint count = min(GDCount.Load(0), input.Get().Capacity);
    const uint base = input.Get().Chunk * GD_CHUNK_ITEMS;
    const uint items = base < count ? min(count - base, (uint)GD_CHUNK_ITEMS) : 0u;
    GroupNodeOutputRecords<GDClassifyRecord> record = classify.GetGroupNodeOutputRecords(items != 0 ? 1 : 0);
    if (items != 0)
    {
        record.Get().Grid = uint3((items + GD_CLASSIFY_THREADS - 1) / GD_CLASSIFY_THREADS, 1, 1);
        record.Get().Base = base;
        record.Get().End = base + items;
    }
    record.OutputComplete();
}

#ifndef VG_SLOT_COUNT
#define VG_SLOT_COUNT 0
#endif
// 区画の数（汎用 + 専用 PSO の上限 64）。C++ の VirtualGeometryMeshNodes::MaxSlots と一致させる
#define GD_SLOT_ARRAY_SIZE 65

// マテリアル → 区画。0 = 汎用のピクセルシェーダー、k + 1 = 専用 PSO の k 番目のマテリアル
// （表 VG_SLOT_MATERIALS は C++ がコンパイル時に埋め込む。専用 PSO の組が変わったら作り直す）
uint GDMaterialSlot(uint material)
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

// 1 スレッド = 可視インスタンス 1 件（64 件 / グループ。以前は 1 スレッドのグループで 1 件ずつ処理していた）。
// マテリアルの区画（専用 PSO の mesh node）へレコードを送る
// （従来のコマンドの振り分け MaterialGraphPartitionCS と、区画ごとの ExecuteIndirect の代わり）
[Shader("node")]
[NodeLaunch("broadcasting")]
[NodeMaxDispatchGrid(GD_CLASSIFY_MAX_GROUPS, 1, 1)]
[NumThreads(GD_CLASSIFY_THREADS, 1, 1)]
[NodeId("VGClassify", 0)]
void VGClassify(DispatchNodeInputRecord<GDClassifyRecord> input, uint3 group : SV_GroupID, uint lane : SV_GroupIndex,
                [MaxRecords(GD_CLASSIFY_THREADS)] [NodeId("VGRaster")] [NodeArraySize(GD_SLOT_ARRAY_SIZE)]
                [AllowSparseNodes] NodeOutputArray<GDRasterRecord> raster)
{
    const uint index = input.Get().Base + group.x * GD_CLASSIFY_THREADS + lane;
    uint groups = 0;
    uint4 visible = 0;
    uint4 mesh = 0;
    uint triangles = 0;
    if (index < input.Get().End)
    {
        visible = GDVisible[index];
        mesh = GDGeometry[visible.y];
        triangles = mesh.y / 3u;
        groups = min((triangles + GD_TRIANGLES_PER_GROUP - 1) / GD_TRIANGLES_PER_GROUP, (uint)GD_MAX_GROUPS);
        triangles = min(triangles, groups * GD_TRIANGLES_PER_GROUP);
    }
    uint slot = 0;
#if VG_SLOT_COUNT > 0
    if (groups != 0)
    {
        slot = GDMaterialSlot(gSceneInstances[visible.x].MaterialIndex);
    }
#endif
    GDRasterRecord output;
    output.DispatchGrid = groups;
    output.InstanceID = visible.x;
    output.StartIndex = mesh.x;
    output.BaseVertex = (int)mesh.z;
    output.TriangleCount = triangles;
    // 送るものをグループ内で詰め、グループ単位のレコード（動作実績のある形）でまとめて送る。
    // 区画（専用 PSO）があるときは、このグループ内に実際に存在する区画だけをビットマスクで巡回する。
#if VG_SLOT_COUNT > 0
    uint3 activeMask;
    MeshNodeGatherActiveSlots(groups != 0u, slot, lane, activeMask);
    [unroll] for (uint wordIndex = 0u; wordIndex < 3u; ++wordIndex)
    {
        uint bits = activeMask[wordIndex];
        while (bits != 0u)
        {
            const uint bitIndex = firstbitlow(bits);
            bits &= bits - 1u;
            const uint target = (wordIndex << 5u) + bitIndex;
            const bool mine = groups != 0u && slot == target;
            uint position, total;
            MeshNodeCompactGroup(mine, lane, GD_CLASSIFY_THREADS, position, total);
            if (total != 0u)
            {
                GroupNodeOutputRecords<GDRasterRecord> records = raster[target].GetGroupNodeOutputRecords(total);
                if (mine)
                {
                    records.Get(position) = output;
                }
                records.OutputComplete();
            }
        }
    }
#else
    uint position, total;
    MeshNodeCompactGroup(groups != 0u, lane, GD_CLASSIFY_THREADS, position, total);
    GroupNodeOutputRecords<GDRasterRecord> records = raster[0].GetGroupNodeOutputRecords(total);
    if (groups != 0u)
    {
        records.Get(position) = output;
    }
    records.OutputComplete();
#endif
}

// 1 スレッド = 三角形 1 枚（84 枚 / グループ）。三角形ごとに頂点を 3 つ出力する（共有しない。84 x 3 = 252 頂点）。
// 視錐台・背面・微小三角形で捨てた三角形は出力しない（残りを三角形番号の順に詰めるので描画順は変わらない）
[Shader("node")]
[NodeLaunch("mesh")]
[NodeMaxDispatchGrid(GD_MAX_GROUPS, 1, 1)]
[NumThreads(128, 1, 1)]
[OutputTopology("triangle")]
[NodeId("VGRaster", 0)]
void VGRasterNode(DispatchNodeInputRecord<GDRasterRecord> nodeInput, uint3 group : SV_GroupID,
                  uint lane : SV_GroupIndex, out vertices GDVertex outputVertices[252],
                  out indices uint3 outputTriangles[84] GD_PRIMITIVE_PARAM)
{
    const GDRasterRecord record = nodeInput.Get();
    const uint first = group.x * GD_TRIANGLES_PER_GROUP;
    const uint triangles = min(record.TriangleCount - first, (uint)GD_TRIANGLES_PER_GROUP);
    const GPUInstanceData instance = gSceneInstances[record.InstanceID];
    // インスタンス変換はグループ内で一様なので、合成行列を先に作って頂点ごとの行列積を削減する。
    const float4x4 worldView = mul(instance.World, View);
    const float4x4 worldViewProjection = mul(worldView, Projection);
    uint addresses[3] = {0u, 0u, 0u};
    float3 positions[3] = {(float3)0, (float3)0, (float3)0};
    float4 clips[3] = {(float4)0, (float4)0, (float4)0};
    bool keep = false;
    if (lane < triangles)
    {
        [unroll] for (uint k = 0; k < 3; ++k)
        {
            const int vertexIndex = record.BaseVertex + (int)GDIndices[record.StartIndex + (first + lane) * 3u + k];
            addresses[k] = (uint)vertexIndex * 48u;
            positions[k] = asfloat(GDVertices.Load3(addresses[k]));
            clips[k] = mul(float4(positions[k], 1.0f), worldViewProjection);
        }
        keep = !MeshNodeTriangleCulled(clips[0], clips[1], clips[2], ViewportSize, MESH_NODE_CULL_BACK != 0);
    }
    uint slot, total;
    MeshNodeCompactGroup(keep, lane, 128u, slot, total);
    SetMeshOutputCounts(total * 3u, total);
    if (!keep)
    {
        return;
    }
#ifdef GD_VELOCITY
    const float4x4 previousWorldViewProjection = mul(instance.PreviousWorld, PreviousViewProjection);
#else
    const float4 sniParams = LoadSceneMaterialVector(gSceneMaterials, instance.MaterialIndex, 192u);
    const float invSniRadius = rcp(max(sniParams.w, 0.0001f));
    const float sniEnabled = step(0.0f, sniParams.w);
#endif
    [unroll] for (uint k = 0; k < 3; ++k)
    {
#ifdef GD_VELOCITY
        GDVertex output = (GDVertex)0;
        output.CurrentClip = clips[k];
        output.PreviousClip = mul(float4(positions[k], 1.0f), previousWorldViewProjection);
        output.Position = output.CurrentClip;
#else
        const float3 normal = asfloat(GDVertices.Load3(addresses[k] + 12));
        GDVertex output = (GDVertex)0;
        const float4 world = mul(float4(positions[k], 1.0f), instance.World);
        const float4 view = mul(float4(positions[k], 1.0f), worldView);
        output.Position = clips[k];
        output.Normal = normalize(mul(normal, (float3x3)instance.World));
        output.TexCoord = asfloat(GDVertices.Load2(addresses[k] + 24));
        output.Diffuse = asfloat(GDVertices.Load4(addresses[k] + 32));
        output.WorldPos = world.xyz;
        output.ViewPos = view.xyz;
        output.CameraPos = CameraPos;
        output.InstanceID = record.InstanceID;
        output.SniVector = ((world.xyz - sniParams.xyz) * invSniRadius) * sniEnabled;
#endif
        outputVertices[slot * 3u + k] = output;
    }
    outputTriangles[slot] = uint3(slot * 3u, slot * 3u + 1u, slot * 3u + 2u);
#ifdef GD_VISIBILITY
    // メッシュシェーダーはピクセルシェーダーの SV_PrimitiveID を明示的に出力する必要がある。
    // 従来の DrawIndexed と同じく、描画（メッシュ）内の元の三角形番号（詰め直しても変わらない）
    outputPrimitives[slot].PrimitiveID = first + lane;
#endif
}
