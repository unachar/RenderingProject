#define SHADER_3D
#define SHADER_GPU_DRIVEN
#include "common.hlsl"
#include "GpuSceneCommon.hlsli"
#include "VirtualGeometryCommon.hlsli"
#include "VGGeometryDecode.hlsli"
// チャンク Plane の高さ（六角ストキャスティック）。高さマップの型は Texture2D<float>
#define DISPLACEMENT_HEIGHT_TEXTURE Texture2D<float>
#include "DisplacementHeight.hlsli"
#include "MeshNodeCulling.hlsli"
StructuredBuffer<GPUInstanceData> Instances : register(t30);
ByteAddressBuffer Materials : register(t31);
StructuredBuffer<VirtualGeometryGPUCluster> Clusters : register(t33);
StructuredBuffer<VirtualGeometryGPUAsset> Assets : register(t34);
ByteAddressBuffer Triangles : register(t35);
ByteAddressBuffer Vertices : register(t36);
StructuredBuffer<VisibleVirtualCluster> Visible : register(t37);
ByteAddressBuffer Statistics : register(t38);
StructuredBuffer<uint4> Residency : register(t39);
ByteAddressBuffer GeometryPages[16384] : register(t0, space2);
Texture2D<float> DisplacementTextures[512] : register(t0, space1);
SamplerState DisplacementSampler : register(s0);

cbuffer MeshDebug : register(b6)
{
    uint LevelColors;
    float GeometryTime, PreviousGeometryTime;
    uint AlwaysSubdivideDisplacement;
}
#ifdef VIRTUAL_GEOMETRY_BINNED
cbuffer MaterialBin : register(b7)
{
    uint NativeBinOffset, NativeBinCount;
}
#endif
struct PrimitiveOutput
{
    bool Cull : SV_CullPrimitive;
};
#ifdef VIRTUAL_GEOMETRY_VELOCITY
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
uint3 TriangleIndices(VirtualGeometryGPUAsset asset, VirtualGeometryGPUCluster cluster, uint primitiveIndex)
{
    if ((asset.Flags & 2u) != 0)
    {
        uint slot = Residency[asset.VertexOffset + cluster.PageIndex].x;
        ByteAddressBuffer page = GeometryPages[NonUniformResourceIndex(slot)];
        if ((cluster.Flags & 0x10000u) != 0)
        {
            return VGLoadTriangle(page, cluster.VertexOffset, primitiveIndex);
        }
        uint pageAddress = cluster.TriangleOffset + primitiveIndex * 3;
        return uint3(VirtualGeometryByte(page, pageAddress), VirtualGeometryByte(page, pageAddress + 1),
                     VirtualGeometryByte(page, pageAddress + 2));
    }
    uint address = asset.TriangleOffset + cluster.TriangleOffset + primitiveIndex * 3;
    return uint3(VirtualGeometryByte(Triangles, address), VirtualGeometryByte(Triangles, address + 1),
                 VirtualGeometryByte(Triangles, address + 2));
}

uint VertexAddress(VirtualGeometryGPUAsset asset, VirtualGeometryGPUCluster cluster, uint index)
{
    if ((asset.Flags & 2u) != 0)
    {
        return cluster.VertexOffset + index * 48;
    }
    return (asset.VertexOffset + cluster.VertexOffset + index) * 48;
}

uint3 VertexLoad3(VirtualGeometryGPUAsset asset, VirtualGeometryGPUCluster cluster, uint address)
{
    if ((asset.Flags & 2u) != 0)
    {
        uint slot = Residency[asset.VertexOffset + cluster.PageIndex].x;
        return GeometryPages[NonUniformResourceIndex(slot)].Load3(address);
    }
    return Vertices.Load3(address);
}

float3 NativeNormal(float3 normal, GPUInstanceData instance)
{
    float3 a = instance.World[0].xyz;
    float3 b = instance.World[1].xyz;
    float3 c = instance.World[2].xyz;
    float determinant = dot(a, cross(b, c));
    float3 transformed = normal.x * cross(b, c) + normal.y * cross(c, a) + normal.z * cross(a, b);
    if (abs(determinant) <= 1e-8 || dot(transformed, transformed) <= 1e-12)
    {
        return float3(0, 1, 0);
    }
    return normalize(transformed * sign(determinant));
}

float3 NativePosition(VirtualGeometryGPUAsset asset, VirtualGeometryGPUCluster cluster, uint index)
{
    if ((asset.Flags & 2u) != 0 && (cluster.Flags & 0x10000u) != 0)
    {
        uint slot = Residency[asset.VertexOffset + cluster.PageIndex].x;
        ByteAddressBuffer page = GeometryPages[NonUniformResourceIndex(slot)];
        return VGDecodePosition(page, cluster.VertexOffset, index);
    }
    return asfloat(VertexLoad3(asset, cluster, VertexAddress(asset, cluster, index)));
}

float3 NativeDebugColor(VirtualGeometryGPUAsset asset, VirtualGeometryGPUCluster cluster, VisibleVirtualCluster item,
                        GPUInstanceData instance)
{
    uint id = item.ClusterIndex;
    if (LevelColors == 1)
    {
        return VirtualGeometryLevelColor(cluster.Level);
    }
    if (LevelColors == 3)
    {
        id = cluster.GroupIndex;
    }
    if (LevelColors == 4)
    {
        id = item.MaterialIndex;
    }
    if (LevelColors == 5)
    {
        return (cluster.Flags & 0x10000u) != 0 ? float3(0.1, 0.9, 0.3) : float3(0.9, 0.3, 0.1);
    }
    if (LevelColors == 6)
    {
        if ((asset.Flags & 2u) == 0)
        {
            return float3(0, 0.9, 0.3);
        }
        uint page = asset.VertexOffset + cluster.PageIndex;
        bool resident = Residency[page].z != 0;
        if (!resident)
        {
            return float3(1, 0, 0);
        }
        if (cluster.Level > 0)
        {
            return float3(1, 0.6, 0);
        }
        return float3(0, 0.9, 0.3);
    }
    if (LevelColors == 7)
    {
        return VirtualGeometryLevelColor((asset.Flags >> 16) & 3u);
    }
    if (LevelColors == 8)
    {
        bool moving = false;
        for (uint row = 0; row < 4; ++row)
        {
            moving = moving || any(instance.World[row] != instance.PreviousWorld[row]);
        }
        return moving ? float3(1, 0.5, 0) : float3(0, 0.7, 1);
    }
    if (LevelColors == 9)
    {
        return float3(0.04, 0.01, 0);
    }
    if (LevelColors == 10)
    {
        float error = saturate(cluster.LodError / (cluster.Bounds.w + 0.00001));
        return float3(error, 1 - error, 0);
    }
    if (LevelColors == 11)
    {
        id = instance.Entity;
    }
    id = (id ^ 61u) ^ (id >> 16);
    id *= 9u;
    id ^= id >> 4;
    id *= 0x27d4eb2du;
    id ^= id >> 15;
    return float3(id & 255u, (id >> 8) & 255u, (id >> 16) & 255u) / 255.0;
}
struct NativeVertex
{
    float3 Position, Normal;
    float2 UV;
    float4 Color;
};

NativeVertex ReadNativeVertex(VirtualGeometryGPUAsset asset, VirtualGeometryGPUCluster cluster, uint index)
{
    NativeVertex result;
    result.Position = NativePosition(asset, cluster, index);
    uint address = VertexAddress(asset, cluster, index);
    if ((asset.Flags & 2u) != 0)
    {
        uint slot = Residency[asset.VertexOffset + cluster.PageIndex].x;
        ByteAddressBuffer page = GeometryPages[NonUniformResourceIndex(slot)];
        if ((cluster.Flags & 0x10000u) != 0)
        {
            result.Normal = VGDecodeNormal(page, cluster.VertexOffset, index);
            result.UV = VGDecodeTexcoord(page, cluster.VertexOffset, index, 0);
            result.Color = VGDecodeColor(page, cluster.VertexOffset, index);
        }
        else
        {
            result.Normal = asfloat(page.Load3(address + 12));
            result.UV = asfloat(page.Load2(address + 24));
            result.Color = asfloat(page.Load4(address + 32));
        }
    }
    else
    {
        result.Normal = asfloat(Vertices.Load3(address + 12));
        result.UV = asfloat(Vertices.Load2(address + 24));
        result.Color = asfloat(Vertices.Load4(address + 32));
    }
    return result;
}

float3 DisplacedPosition(NativeVertex vertex, float4 displacement, float time, GPUInstanceData instance)
{
    if (displacement.x < 0 || displacement.x >= 512 || displacement.y == 0)
    {
        return vertex.Position;
    }
    const float3 normal = dot(vertex.Normal, vertex.Normal) > 1e-10 ? normalize(vertex.Normal) : float3(0, 1, 0);
    float2 uv = vertex.UV + frac(displacement.zw * time);
    float height;
    if ((instance.Flags & GPU_INSTANCE_CHUNK_PLANE) != 0u)
    {
        // チャンク Plane：隣のタイルと同じ高さになるよう、タイルのワールド位置の UV で六角タイリングする
        // （VertexDeformationCS の SampleDisplacement と同じ式。影 / DXR の頂点と高さが一致する）
        uv += GpuInstanceChunkUvOffset(instance);
        const Texture2D<float> heightMap = DisplacementTextures[NonUniformResourceIndex((uint)displacement.x)];
        height = SampleDisplacementHeight(heightMap, DisplacementSampler, uv, 0, true,
                                          DisplacementHeightMean(heightMap, DisplacementSampler));
    }
    else
    {
        height = DisplacementTextures[NonUniformResourceIndex((uint)displacement.x)].SampleLevel(DisplacementSampler, uv, 0);
    }
    return vertex.Position + normal * (height * displacement.y);
}

MeshVertex MakeNativeVertex(NativeVertex input, float4 displacement, GPUInstanceData instance,
                            VirtualGeometryGPUAsset asset, VirtualGeometryGPUCluster cluster, VisibleVirtualCluster item)
{
    MeshVertex vertex = (MeshVertex)0;
    const float3 position = DisplacedPosition(input, displacement, GeometryTime, instance);
    const float4 world = mul(float4(position, 1), instance.World);
    const float4 view = mul(world, View);
    vertex.Position = mul(view, Projection);
#ifdef VIRTUAL_GEOMETRY_VELOCITY
    vertex.CurrentClip = vertex.Position;
    const float3 previous = DisplacedPosition(input, displacement, PreviousGeometryTime, instance);
    vertex.PreviousClip = mul(mul(float4(previous, 1), instance.PreviousWorld), PreviousViewProjection);
    vertex.MaterialFlags = Materials.Load(item.MaterialIndex * GPU_SCENE_MATERIAL_STRIDE + 40);
#else
    vertex.Normal = NativeNormal(input.Normal, instance);
    vertex.TexCoord = input.UV;
    vertex.Diffuse = input.Color;
    if (LevelColors != 0)
    {
        vertex.Diffuse.rgb = NativeDebugColor(asset, cluster, item, instance);
    }
    vertex.WorldPos = world.xyz;
    vertex.ViewPos = view.xyz;
    vertex.CameraPos = CameraPos;
    vertex.InstanceID = item.InstanceIndex;
#endif
    return vertex;
}

bool NativeBackFace(float3 a, float3 b, float3 c, GPUInstanceData instance)
{
    const float3 pa = mul(mul(float4(a, 1), instance.World), View).xyz;
    const float3 pb = mul(mul(float4(b, 1), instance.World), View).xyz;
    const float3 pc = mul(mul(float4(c, 1), instance.World), View).xyz;
    return dot(cross(pb - pa, pc - pa), pa) >= 0;
}

// ---- ディスプレイスメントの動的テッセレーション（Nanite Tessellation 相当）
//  ・辺ごとに「画面上の長さ」と「高さマップのテクセル数」から分割レベル（2^L 分割）を決める
//  ・辺のレベルは両端の頂点だけで決まる（向きに依らない）ので、隣の三角形 / クラスターと必ず一致する
//  ・三角形の内部はクラスター内の最大レベルで均一に分割し、元の辺上の頂点は辺のレベルに吸着させて
//    T 字の隙間を作らない（吸着で潰れた三角形は SV_CullPrimitive で捨てる）
//  ・L <= 3 は 1 パッチ（格子 2^L）、L > 3 は三角形を 4^(L-3) 個のパッチに割り、各パッチを格子 8 で出す
static const uint DisplacementMaxLevel = 7;     // 1 辺最大 128 分割
static const uint EdgeGrid = 128;               // 重心座標の整数単位（= 2^DisplacementMaxLevel）
static const uint PatchGridMax = 8;             // 1 メッシュグループの格子（45 頂点 / 64 三角形）
static const float DisplacementTargetEdgePixels = 3.0f;

bool DisplacementActive(float4 displacement)
{
    return displacement.x >= 0 && displacement.x < 512 && displacement.y != 0;
}

float2 DisplacementTextureSize(float4 displacement)
{
    uint width, height;
    DisplacementTextures[NonUniformResourceIndex((uint)displacement.x)].GetDimensions(width, height);
    return float2(max(width, 1u), max(height, 1u));
}

// 辺の分割レベル（1〜DisplacementMaxLevel）。引数の順序を入れ替えても同じ値になる式だけを使う。
uint DisplacementEdgeLevel(float3 p0, float3 p1, float2 uv0, float2 uv1, GPUInstanceData instance, float2 textureSize)
{
    const float3 w0 = mul(float4(p0, 1), instance.World).xyz;
    const float3 w1 = mul(float4(p1, 1), instance.World).xyz;
    const float worldLength = length(w1 - w0);
    const float3 middle = (w0 + w1) * 0.5f;
    const bool orthographic = abs(Projection[3][3]) > 0.5f;
    const float divisor = orthographic ? 1.0f : max(length(middle - CameraPos), 0.001f);
    const float pixels = worldLength * abs(Projection[1][1]) * ViewportSize.y * 0.5f / divisor;
    const float texels = length((uv1 - uv0) * textureSize);
    // 画面で細かすぎる分割も、高さマップの解像度を超える分割も無駄なので、小さい方に合わせる
    const float segments = min(pixels / DisplacementTargetEdgePixels, texels);
    if (!(segments > 2.0f))
    {
        return 1; // 2 分割（奇数分割は吸着の向きがずれるため最小 2）
    }
    return (uint)clamp(ceil(log2(segments)), 1.0f, (float)DisplacementMaxLevel);
}

uint3 NativeTriangleLevels(NativeVertex a, NativeVertex b, NativeVertex c, GPUInstanceData instance, float2 size)
{
    return uint3(DisplacementEdgeLevel(a.Position, b.Position, a.UV, b.UV, instance, size),
                 DisplacementEdgeLevel(b.Position, c.Position, b.UV, c.UV, instance, size),
                 DisplacementEdgeLevel(c.Position, a.Position, c.UV, a.UV, instance, size));
}

uint DisplacementPatchCount(uint level)
{
    return level > 3 ? 1u << (2 * (level - 3)) : 1u;
}

uint DisplacementPatchGrid(uint level)
{
    return level >= 3 ? PatchGridMax : (1u << level);
}

struct NativeMeshPayload
{
    uint VisibleIndex;
    uint Subdivision; // 0 = テッセレーションなし、1〜7 = クラスター内の最大の辺レベル
};

#ifdef VIRTUAL_GEOMETRY_MESH_NODE
// Work Graph の mesh node（VirtualGeometryMeshNodes.hlsl）へ渡すレコード。
// 振り分けノードがクラスターごとに 1 件書き、メッシュグループ数を SV_DispatchGrid で指定する。
struct VGRasterRecord
{
    uint DispatchGrid : SV_DispatchGrid;
    uint VisibleIndex;
    uint Subdivision;
};
#endif

// 細分化レベルの判定用：位置と UV だけを読む（法線・色はデコードしない）
NativeVertex ReadNativeVertexPositionUV(VirtualGeometryGPUAsset asset, VirtualGeometryGPUCluster cluster, uint index)
{
    NativeVertex result = (NativeVertex)0;
    result.Position = NativePosition(asset, cluster, index);
    if ((asset.Flags & 2u) != 0)
    {
        uint slot = Residency[asset.VertexOffset + cluster.PageIndex].x;
        ByteAddressBuffer page = GeometryPages[NonUniformResourceIndex(slot)];
        result.UV = (cluster.Flags & 0x10000u) != 0 ? VGDecodeTexcoord(page, cluster.VertexOffset, index, 0)
                                                    : asfloat(page.Load2(VertexAddress(asset, cluster, index) + 24));
    }
    else
    {
        result.UV = asfloat(Vertices.Load2(VertexAddress(asset, cluster, index) + 24));
    }
    return result;
}

// クラスターの三角形のうち、このレーンが受け持つものの最大分割レベル（laneCount 本のレーンで分担）。
// 増幅シェーダーと mesh node の振り分けノードで共通。テッセレーションしないクラスターは 0
uint NativeLaneSubdivision(VisibleVirtualCluster item, VirtualGeometryGPUCluster cluster, uint lane, uint laneCount)
{
    uint level = 0;
    const float4 displacement = LoadSceneDisplacement(Materials, item.MaterialIndex);
    if (AlwaysSubdivideDisplacement != 0 && DisplacementActive(displacement))
    {
        const GPUInstanceData instance = Instances[item.InstanceIndex];
        const VirtualGeometryGPUAsset asset = Assets[item.Flags];
        const float2 size = DisplacementTextureSize(displacement);
        for (uint face = lane; face < cluster.TriangleCount; face += laneCount)
        {
            const uint3 indices = TriangleIndices(asset, cluster, face);
            const NativeVertex a = ReadNativeVertexPositionUV(asset, cluster, indices.x);
            const NativeVertex b = ReadNativeVertexPositionUV(asset, cluster, indices.y);
            const NativeVertex c = ReadNativeVertexPositionUV(asset, cluster, indices.z);
            const uint3 levels = NativeTriangleLevels(a, b, c, instance, size);
            level = max(level, max(levels.x, max(levels.y, levels.z)));
        }
    }
    return level;
}

#ifdef VIRTUAL_GEOMETRY_AMPLIFICATION
groupshared NativeMeshPayload NativePayload;
groupshared uint NativeClusterLevel;

[numthreads(32, 1, 1)] void Amplify(uint3 group : SV_GroupID, uint lane : SV_GroupIndex)
{
#ifdef VIRTUAL_GEOMETRY_BINNED
    const uint count = NativeBinCount;
    const uint offset = NativeBinOffset;
#else
    const uint count = Statistics.Load(4);
    const uint offset = 0;
#endif
    const uint localIndex = group.x + group.y * min(count, 65535u);
    if (lane == 0)
    {
        NativeClusterLevel = 0;
    }
    GroupMemoryBarrierWithGroupSync();
    uint triangleCount = 0;
    if (localIndex < count)
    {
        const VisibleVirtualCluster item = Visible[offset + localIndex];
        const VirtualGeometryGPUCluster cluster = Clusters[item.ClusterIndex];
        triangleCount = cluster.TriangleCount;
        const uint level = NativeLaneSubdivision(item, cluster, lane, 32);
        if (level != 0)
        {
            InterlockedMax(NativeClusterLevel, level);
        }
    }
    GroupMemoryBarrierWithGroupSync();
    const uint clusterLevel = NativeClusterLevel;
    if (lane == 0)
    {
        NativePayload.VisibleIndex = offset + localIndex;
        NativePayload.Subdivision = clusterLevel;
    }
    GroupMemoryBarrierWithGroupSync();
    uint meshGroups = 0;
    if (localIndex < count)
    {
        meshGroups = clusterLevel != 0 ? triangleCount * DisplacementPatchCount(clusterLevel) : 1u;
    }
    DispatchMesh(meshGroups, 1, 1, NativePayload);
}
#else

uint SnapEdgeCoordinate(uint coordinate, uint step)
{
    if (step <= 1)
    {
        return coordinate; // 最大レベル：内部の格子と同じ間隔なので吸着しない
    }
    const uint index = coordinate / step;
    const uint remainder = coordinate % step;
    // 分割数は常に偶数。最近接偶数への丸めで、逆向きに辿る隣の三角形と同じ点を選ぶ。
    const bool roundUp = remainder > step / 2 || (remainder == step / 2 && (index & 1u) != 0);
    return (index + (roundUp ? 1u : 0u)) * step;
}

// 元の辺（重心座標の 1 成分が 0）の上にある頂点を、その辺の分割レベルの格子へ吸着させる
uint3 SnapOriginalEdges(uint3 weight, uint3 edgeLevels)
{
    if (weight.z == 0 && weight.x != 0 && weight.y != 0) // 辺 AB
    {
        weight.x = SnapEdgeCoordinate(weight.x, EdgeGrid >> edgeLevels.x);
        weight.y = EdgeGrid - weight.x;
    }
    else if (weight.x == 0 && weight.y != 0 && weight.z != 0) // 辺 BC
    {
        weight.y = SnapEdgeCoordinate(weight.y, EdgeGrid >> edgeLevels.y);
        weight.z = EdgeGrid - weight.y;
    }
    else if (weight.y == 0 && weight.z != 0 && weight.x != 0) // 辺 CA
    {
        weight.z = SnapEdgeCoordinate(weight.z, EdgeGrid >> edgeLevels.z);
        weight.x = EdgeGrid - weight.z;
    }
    return weight;
}

// 中点分割を depth 回たどったパッチの 3 隅（重心座標、EdgeGrid 単位）。向きは元の三角形と同じ。
void PatchCorners(uint patch, uint depth, out uint3 first, out uint3 second, out uint3 third)
{
    first = uint3(EdgeGrid, 0, 0);
    second = uint3(0, EdgeGrid, 0);
    third = uint3(0, 0, EdgeGrid);
    for (uint level = 0; level < depth; ++level)
    {
        const uint child = (patch >> (2 * (depth - 1 - level))) & 3u;
        const uint3 ab = (first + second) / 2;
        const uint3 bc = (second + third) / 2;
        const uint3 ca = (third + first) / 2;
        if (child == 0)
        {
            second = ab;
            third = ca;
        }
        else if (child == 1)
        {
            first = ab;
            third = bc;
        }
        else if (child == 2)
        {
            first = ca;
            second = bc;
        }
        else
        {
            first = ab;
            second = bc;
            third = ca;
        }
    }
}

uint3 PatchWeight(uint2 coordinate, uint grid, uint3 first, uint3 second, uint3 third, uint3 edgeLevels)
{
    return SnapOriginalEdges(
        (first * (grid - coordinate.x - coordinate.y) + second * coordinate.x + third * coordinate.y) / grid,
        edgeLevels);
}

uint PatchVertexIndex(uint2 coordinate, uint grid)
{
    return coordinate.x * (2 * grid + 3 - coordinate.x) / 2 + coordinate.y;
}

uint2 PatchVertexCoordinates(uint index, uint grid)
{
    uint row = 0;
    uint rowLength = grid + 1;
    while (index >= rowLength)
    {
        index -= rowLength;
        --rowLength;
        ++row;
    }
    return uint2(row, index);
}

NativeVertex InterpolateNativeVertex(NativeVertex a, NativeVertex b, NativeVertex c, uint3 weight)
{
    const float3 bary = float3(weight) / EdgeGrid;
    NativeVertex result;
    result.Position = a.Position * bary.x + b.Position * bary.y + c.Position * bary.z;
    result.Normal = a.Normal * bary.x + b.Normal * bary.y + c.Normal * bary.z;
    result.UV = a.UV * bary.x + b.UV * bary.y + c.UV * bary.z;
    result.Color = a.Color * bary.x + b.Color * bary.y + c.Color * bary.z;
    return result;
}

// 頂点のクリップ座標（三角形のカリングで使う。パッチは最大 45 頂点、クラスターは最大 64 頂点）
groupshared float4 NativeClip[64];
groupshared uint NativeTessellate;

#ifdef VIRTUAL_GEOMETRY_MESH_NODE
// mesh node 版：増幅シェーダーのペイロードの代わりに、振り分けノードのレコードを受け取る（本体は共通）。
// 1 クラスター最大 124 三角形 × 256 パッチ = 31744 グループ
[Shader("node")]
[NodeLaunch("mesh")]
[NodeMaxDispatchGrid(32768, 1, 1)]
[NumThreads(64, 1, 1)]
[OutputTopology("triangle")]
[NodeId("VGRaster", 0)]
void VGRasterNode(DispatchNodeInputRecord<VGRasterRecord> nodeInput, uint3 group : SV_GroupID,
                  uint lane : SV_GroupIndex, out vertices MeshVertex outputVertices[64],
                  out indices uint3 outputTriangles[124], out primitives PrimitiveOutput primitiveOutput[124])
{
    NativeMeshPayload payload;
    payload.VisibleIndex = nodeInput.Get().VisibleIndex;
    payload.Subdivision = nodeInput.Get().Subdivision;
#else
[outputtopology("triangle")][numthreads(64, 1, 1)] void main(in payload NativeMeshPayload payload,
                                                             uint3 group : SV_GroupID, uint lane : SV_GroupIndex,
                                                             out vertices MeshVertex outputVertices[64],
                                                             out indices uint3 outputTriangles[124],
                                                             out primitives PrimitiveOutput primitiveOutput[124])
{
#endif
    const VisibleVirtualCluster item = Visible[payload.VisibleIndex];
    const VirtualGeometryGPUCluster cluster = Clusters[item.ClusterIndex];
    const GPUInstanceData instance = Instances[item.InstanceIndex];
    const VirtualGeometryGPUAsset asset = Assets[item.Flags];
    const float4 displacement = LoadSceneDisplacement(Materials, item.MaterialIndex);
    const bool doubleSided = (Materials.Load(item.MaterialIndex * GPU_SCENE_MATERIAL_STRIDE + 40) & 4u) != 0;
    const uint level = min(payload.Subdivision, DisplacementMaxLevel);
    const bool tessellate = level != 0 && DisplacementActive(displacement);

    // テッセレーション：グループ → (三角形, パッチ) の対応はクラスターのレベルで決まる（振り分けノードが
    // グループ数を決めた式）。出力数は SetMeshOutputCounts を 1 回だけ呼ぶため、先に求める
    NativeVertex a = (NativeVertex)0;
    NativeVertex b = (NativeVertex)0;
    NativeVertex c = (NativeVertex)0;
    uint3 edgeLevels = uint3(0, 0, 0);
    uint patch = 0;
    uint depth = 0;
    uint grid = 0;
    bool used = false;
    uint vertexCount = cluster.VertexCount;
    uint primitiveCount = cluster.TriangleCount;
    if (tessellate)
    {
        const uint clusterPatches = DisplacementPatchCount(level);
        const uint face = group.x / clusterPatches;
        patch = group.x % clusterPatches;
        const uint3 indices = TriangleIndices(asset, cluster, face);
        a = ReadNativeVertex(asset, cluster, indices.x);
        b = ReadNativeVertex(asset, cluster, indices.y);
        c = ReadNativeVertex(asset, cluster, indices.z);
        // 辺のレベルはクラスターのレベルを超えない（同じ式で求めた最大値がクラスターのレベル）
        edgeLevels = min(NativeTriangleLevels(a, b, c, instance, DisplacementTextureSize(displacement)),
                         uint3(level, level, level));
        // 最適化：三角形の内部は「この三角形の辺の最大レベル」で分割する（以前はクラスター内の最大レベルで
        // すべての三角形を均一に分割していた）。辺の頂点は辺のレベルの格子へ吸着するので、内部の格子が辺より
        // 細かければ隣の三角形とつながる。必要なパッチより後ろのグループは何も出力しない
        const uint faceLevel = max(edgeLevels.x, max(edgeLevels.y, edgeLevels.z));
        depth = faceLevel > 3 ? faceLevel - 3 : 0;
        grid = DisplacementPatchGrid(faceLevel);
        used = patch < DisplacementPatchCount(faceLevel);
        vertexCount = used ? (grid + 1) * (grid + 2) / 2 : 0u;
        primitiveCount = used ? grid * grid : 0u;
    }
    // 分岐の条件を groupshared 経由で読み直す。同じ tessellate で 2 回分岐すると、コンパイラーが分岐を
    // まとめて SetMeshOutputCounts を両方の経路に複製し、検証（1 回だけ・出力を支配する位置）に通らなくなる
    if (lane == 0)
    {
        NativeTessellate = tessellate ? 1u : 0u;
    }
    GroupMemoryBarrierWithGroupSync();
    SetMeshOutputCounts(vertexCount, primitiveCount);

    if (NativeTessellate != 0u)
    {
        if (!used)
        {
            return;
        }
        const uint patchVertices = vertexCount;
        const uint patchTriangles = primitiveCount;
        uint3 first, second, third;
        PatchCorners(patch, depth, first, second, third);
        if (lane < patchVertices)
        {
            const uint3 weight = PatchWeight(PatchVertexCoordinates(lane, grid), grid, first, second, third, edgeLevels);
            const MeshVertex vertex =
                MakeNativeVertex(InterpolateNativeVertex(a, b, c, weight), displacement, instance, asset, cluster, item);
            outputVertices[lane] = vertex;
            NativeClip[lane] = vertex.Position;
        }
        GroupMemoryBarrierWithGroupSync();
        if (lane < patchTriangles)
        {
            uint row = 0;
            uint index = lane;
            uint rowTriangles = 2 * grid - 1;
            while (index >= rowTriangles)
            {
                index -= rowTriangles;
                rowTriangles -= 2;
                ++row;
            }
            const uint column = index / 2;
            uint2 pa = uint2(row, column);
            uint2 pb = pa + uint2(1, 0);
            const uint2 pc = pa + uint2(0, 1);
            if ((index & 1u) != 0)
            {
                pa = pb;
                pb += uint2(0, 1);
            }
            const uint3 corners3 = uint3(PatchVertexIndex(pa, grid), PatchVertexIndex(pb, grid), PatchVertexIndex(pc, grid));
            outputTriangles[lane] = corners3;
            const uint3 weightA = PatchWeight(pa, grid, first, second, third, edgeLevels);
            const uint3 weightB = PatchWeight(pb, grid, first, second, third, edgeLevels);
            const uint3 weightC = PatchWeight(pc, grid, first, second, third, edgeLevels);
            // 辺への吸着で潰れた三角形、背面（片面マテリアルだけ）・視錐台・微小三角形（画素の中心を覆わない）を捨てる
            primitiveOutput[lane].Cull = all(weightA == weightB) || all(weightB == weightC) || all(weightC == weightA) ||
                                         MeshNodeTriangleCulled(NativeClip[corners3.x], NativeClip[corners3.y],
                                                                NativeClip[corners3.z], ViewportSize, !doubleSided);
        }
        return;
    }

    for (uint vertexIndex = lane; vertexIndex < cluster.VertexCount; vertexIndex += 64)
    {
        const MeshVertex vertex = MakeNativeVertex(ReadNativeVertex(asset, cluster, vertexIndex), displacement,
                                                   instance, asset, cluster, item);
        outputVertices[vertexIndex] = vertex;
        NativeClip[vertexIndex] = vertex.Position;
    }
    GroupMemoryBarrierWithGroupSync();
    for (uint primitiveIndex = lane; primitiveIndex < cluster.TriangleCount; primitiveIndex += 64)
    {
        const uint3 indices = TriangleIndices(asset, cluster, primitiveIndex);
        outputTriangles[primitiveIndex] = indices;
        // 以前は三角形ごとに 3 頂点を読み直して変位（高さマップのサンプル）と変換をやり直していた。
        // 頂点の出力時に残したクリップ座標で、背面（片面マテリアルだけ）・視錐台・微小三角形を判定する
        primitiveOutput[primitiveIndex].Cull = MeshNodeTriangleCulled(
            NativeClip[indices.x], NativeClip[indices.y], NativeClip[indices.z], ViewportSize, !doubleSided);
    }
}
#endif

