// =====================================================================================================
// GPU 駆動 Opaque の Work Graph（mesh nodes / Agility SDK 1.715.0-preview）
//  従来：GPUDrivenCompactCS → GenerateIndirectCommandsCS（24 バイトの DrawIndexed コマンド列）→ ExecuteIndirect
//  これ：GPUDrivenCompactCS（可視リストと件数）→ DispatchGraph 1 回
//        GDLaunch（チャンクごと）→ VGClassify（可視インスタンス 1 件ごとに三角形数を決める）→ VGRaster（mesh node）
//  ・コマンド列を作らずに、可視リストを直接読んでラスタへ流す（頂点シェーダー経路は従来のフォールバックとして残る）
//  ・mesh node は三角形 84 枚ずつ（1 グループ）を、グローバル頂点・インデックスバッファから直接読んで描く
// ノード名は VG・メッシュレットの Work Graph と同じ（C++ の作成処理を共用する）
// =====================================================================================================
#define SHADER_3D
#define SHADER_GPU_DRIVEN
#include "common.hlsl"
#include "GPUDrivenOpaque.hlsli"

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
#define GD_CLASSIFY_MAX_X 65535
#define GD_CLASSIFY_MAX_Y 2
#define GD_CHUNK_ITEMS (GD_CLASSIFY_MAX_X * GD_CLASSIFY_MAX_Y)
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
    uint Base;
    uint Count;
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
        const uint x = min(items, (uint)GD_CLASSIFY_MAX_X);
        record.Get().Grid = uint3(x, (items + x - 1) / x, 1);
        record.Get().Base = base;
        record.Get().Count = count;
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

// 可視インスタンスのマテリアルの区画（専用 PSO の mesh node）へレコードを送る
// （従来のコマンドの振り分け MaterialGraphPartitionCS と、区画ごとの ExecuteIndirect の代わり）
[Shader("node")]
[NodeLaunch("broadcasting")]
[NodeMaxDispatchGrid(GD_CLASSIFY_MAX_X, GD_CLASSIFY_MAX_Y, 1)]
[NumThreads(1, 1, 1)]
[NodeId("VGClassify", 0)]
void VGClassify(DispatchNodeInputRecord<GDClassifyRecord> input, uint3 group : SV_GroupID,
                [MaxRecords(1)] [NodeId("VGRaster")] [NodeArraySize(GD_SLOT_ARRAY_SIZE)] [AllowSparseNodes]
                NodeOutputArray<GDRasterRecord> raster)
{
    const uint index = input.Get().Base + group.x + group.y * input.Get().Grid.x;
    uint groups = 0;
    uint4 visible = 0;
    uint4 mesh = 0;
    uint triangles = 0;
    if (index < input.Get().Count)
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
    GroupNodeOutputRecords<GDRasterRecord> record = raster[slot].GetGroupNodeOutputRecords(groups != 0 ? 1 : 0);
    if (groups != 0)
    {
        record.Get().DispatchGrid = groups;
        record.Get().InstanceID = visible.x;
        record.Get().StartIndex = mesh.x;
        record.Get().BaseVertex = (int)mesh.z;
        record.Get().TriangleCount = triangles;
    }
    record.OutputComplete();
}

// 三角形ごとに頂点を 3 つ出力する（共有しない）。84 枚 x 3 = 252 頂点（上限 256）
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
    SetMeshOutputCounts(triangles * 3u, triangles);
    const GPUInstanceData instance = gSceneInstances[record.InstanceID];
#ifndef GD_VELOCITY
    const float4 sniParams = LoadSceneMaterialVector(gSceneMaterials, instance.MaterialIndex, 192u);
    const float sniRadius = max(sniParams.w, 0.0001f);
#endif
    for (uint i = lane; i < triangles * 3u; i += 128u)
    {
        const uint corner = first * 3u + i;
        const int vertexIndex = record.BaseVertex + (int)GDIndices[record.StartIndex + corner];
        const uint address = (uint)vertexIndex * 48u;
        const float3 position = asfloat(GDVertices.Load3(address));
#ifdef GD_VELOCITY
        GDVertex output = (GDVertex)0;
        output.CurrentClip = mul(mul(mul(float4(position, 1), instance.World), View), Projection);
        output.PreviousClip = mul(mul(float4(position, 1), instance.PreviousWorld), PreviousViewProjection);
        output.Position = output.CurrentClip;
#else
        const float3 normal = asfloat(GDVertices.Load3(address + 12));
        GDVertex output = (GDVertex)0;
        const float4 world = mul(float4(position, 1), instance.World);
        const float4 view = mul(world, View);
        output.Position = mul(view, Projection);
        output.Normal = normalize(mul(normal, (float3x3)instance.World));
        output.TexCoord = asfloat(GDVertices.Load2(address + 24));
        output.Diffuse = asfloat(GDVertices.Load4(address + 32));
        output.WorldPos = world.xyz;
        output.ViewPos = view.xyz;
        output.CameraPos = CameraPos;
        output.InstanceID = record.InstanceID;
        const float3 toCenter = (world.xyz - sniParams.xyz) / sniRadius;
        output.SniVector = toCenter * step(0.0f, sniParams.w);
#endif
        outputVertices[i] = output;
    }
    for (uint t = lane; t < triangles; t += 128u)
    {
        outputTriangles[t] = uint3(t * 3u, t * 3u + 1u, t * 3u + 2u);
#ifdef GD_VISIBILITY
        // メッシュシェーダーはピクセルシェーダーの SV_PrimitiveID を明示的に出力する必要がある。
        // 従来の DrawIndexed と同じく、描画（メッシュ）内の三角形番号
        outputPrimitives[t].PrimitiveID = first + t;
#endif
    }
}
