#define SHADER_3D
#define SHADER_GPU_DRIVEN
#include "common.hlsl"
#include "MeshletCommon.hlsli"
#include "MeshNodeCulling.hlsli"
StructuredBuffer<GPUInstanceData> Instances : register(t30);
ByteAddressBuffer Materials : register(t31);
StructuredBuffer<MeshletRecord> Meshlets : register(t33);
StructuredBuffer<uint> Remap : register(t34);
StructuredBuffer<uint> Primitives : register(t35);
ByteAddressBuffer Vertices : register(t36);
StructuredBuffer<uint2> Visible : register(t37);
ByteAddressBuffer Statistics : register(t38);

cbuffer MeshDebug : register(b6)
{
    uint MeshletColors;
}

struct PrimitiveOutput
{
    bool Cull : SV_CullPrimitive;
};
#ifdef MESHLET_VELOCITY
struct MeshVertex
{
    float4 Position : SV_POSITION;
    float4 CurrentClip : TEXCOORD0;
    float4 PreviousClip : TEXCOORD1;
    nointerpolation uint MaterialFlags : TEXCOORD2;
};
#else
#define MeshVertex PSInput3D
#endif
// 頂点のクリップ座標（背面・視錐台・微小三角形カリングをクリップ空間で統一し、共有メモリを節約する）
groupshared float4 MeshletClip[64];
#ifdef MESHLET_MESH_NODE
// Work Graph の mesh node 版（MeshletMeshNodes.hlsl）：1 レコード = 可視メッシュレット 1 個（固定グリッド 1）。
// 件数の確認は振り分けノード側で済んでいる
struct MLRasterRecord
{
    uint VisibleIndex;
};
[Shader("node")]
[NodeLaunch("mesh")]
[NodeDispatchGrid(1, 1, 1)]
[NumThreads(64, 1, 1)]
[OutputTopology("triangle")]
[NodeId("VGRaster", 0)]
void VGRasterNode(DispatchNodeInputRecord<MLRasterRecord> nodeInput, uint lane : SV_GroupIndex,
                  out vertices MeshVertex outputVertices[64], out indices uint3 outputTriangles[126],
                  out primitives PrimitiveOutput primitiveOutput[126])
{
    const uint count = 0xFFFFFFFFu;
    uint index = nodeInput.Get().VisibleIndex;
#else
[outputtopology("triangle")][numthreads(64, 1, 1)] void main(uint3 group : SV_GroupID, uint lane : SV_GroupIndex,
                                                             out vertices MeshVertex outputVertices[64],
                                                             out indices uint3 outputTriangles[126],
                                                             out primitives PrimitiveOutput primitiveOutput[126]) {
    uint count = Statistics.Load(4);
    uint index = group.x + group.y * min(count, 65535u);
#endif
    MeshletRecord meshlet = (MeshletRecord)0;
    uint2 item = 0;
    if (index < count)
    {
#ifdef MG_SPECIALIZED_FILTER
        // マテリアルの区画ごとに描く版（MaterialGraphPartitionCS）。Statistics は区画のレコード（+8 = 先頭）、
        // Visible は区画ごとに並べ替えた列
        index += Statistics.Load(8);
#endif
        item = Visible[index];
        meshlet = Meshlets[item.y];
    }
    GPUInstanceData instance = Instances[item.x];
#if defined(MESHLET_VELOCITY) && !defined(MESHLET_MESH_NODE)
    if (index < count)
    {
        bool moving = (instance.Flags & 8u) != 0u;
        [unroll] for (uint row = 0u; row < 4u; ++row)
        {
            if (any(instance.World[row] != instance.PreviousWorld[row]))
            {
                moving = true;
            }
        }
        if (!moving)
        {
            meshlet.VertexCount = 0u;
            meshlet.PrimitiveCount = 0u;
        }
    }
#endif
    SetMeshOutputCounts(meshlet.VertexCount, meshlet.PrimitiveCount);
    if (meshlet.VertexCount == 0u || meshlet.PrimitiveCount == 0u)
    {
        return;
    }
    const uint materialFlags = Materials.Load(instance.MaterialIndex * GPU_SCENE_MATERIAL_STRIDE + 40);
    const bool doubleSided = (materialFlags & 4u) != 0u;
    const float4x4 worldView = mul(instance.World, View);
#ifdef MESHLET_VELOCITY
    const float4x4 previousWorldViewProjection = mul(instance.PreviousWorld, PreviousViewProjection);
#endif
    for (uint i = lane; i < meshlet.VertexCount; i += 64)
    {
        uint address = Remap[meshlet.VertexOffset + i] * 48;
        float3 position = asfloat(Vertices.Load3(address));
        MeshVertex vertex = (MeshVertex)0;
        const float4 localPosition = float4(position, 1.0f);
        // 出力するビュー座標をそのまま投影し、レーンごとの 4x4 行列積を 1 回省く。
        // 原点から離れた位置での精度を保つため、ワールドとビューの合成は残す。
        const float4 view = mul(localPosition, worldView);
        vertex.Position = mul(view, Projection);
        MeshletClip[i] = vertex.Position;
#ifdef MESHLET_VELOCITY
        vertex.CurrentClip = vertex.Position;
        vertex.MaterialFlags = materialFlags;
        vertex.PreviousClip = mul(localPosition, previousWorldViewProjection);
#else
        float3 normal = asfloat(Vertices.Load3(address + 12));
        float4 world = mul(localPosition, instance.World);
        vertex.Normal = normalize(mul(normal, (float3x3)instance.World));
        vertex.TexCoord = asfloat(Vertices.Load2(address + 24));
        vertex.Diffuse = asfloat(Vertices.Load4(address + 32));
        if (MeshletColors != 0)
        {
            vertex.Diffuse.rgb = 0.2 + 0.8 * frac(float3(0.618, 0.414, 0.732) * (item.y + 1));
        }
        vertex.WorldPos = world.xyz;
        vertex.ViewPos = view.xyz;
        vertex.CameraPos = CameraPos;
        vertex.InstanceID = item.x;
#endif
        outputVertices[i] = vertex;
    }
    GroupMemoryBarrierWithGroupSync();
    for (uint p = lane; p < meshlet.PrimitiveCount; p += 64)
    {
        uint packed = Primitives[meshlet.PrimitiveOffset + p];
        const uint3 corners3 = uint3(packed & 255, (packed >> 8) & 255, (packed >> 16) & 255);
        outputTriangles[p] = corners3;
        // 背面（片面マテリアルだけ）・視錐台・微小三角形（画素の中心を覆わない）
        primitiveOutput[p].Cull = MeshNodeTriangleCulled(MeshletClip[corners3.x], MeshletClip[corners3.y],
                                                         MeshletClip[corners3.z], ViewportSize, !doubleSided);
    }
}
