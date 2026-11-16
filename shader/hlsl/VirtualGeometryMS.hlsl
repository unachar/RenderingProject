#define SHADER_3D
#define SHADER_GPU_DRIVEN
#include "common.hlsl"
#include "GpuSceneCommon.hlsli"
#include "VirtualGeometryCommon.hlsli"
#include "VGGeometryDecode.hlsli"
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

float3 DisplacedPosition(NativeVertex vertex, float4 displacement, float time)
{
    if (displacement.x < 0 || displacement.x >= 512 || displacement.y == 0)
    {
        return vertex.Position;
    }
    const float3 normal = dot(vertex.Normal, vertex.Normal) > 1e-10 ? normalize(vertex.Normal) : float3(0, 1, 0);
    const float2 uv = vertex.UV + frac(displacement.zw * time);
    float height = DisplacementTextures[NonUniformResourceIndex((uint)displacement.x)].SampleLevel(DisplacementSampler, uv, 0);
    return vertex.Position + normal * (height * displacement.y);
}

MeshVertex MakeNativeVertex(NativeVertex input, float4 displacement, GPUInstanceData instance,
                            VirtualGeometryGPUAsset asset, VirtualGeometryGPUCluster cluster, VisibleVirtualCluster item)
{
    MeshVertex vertex = (MeshVertex)0;
    const float3 position = DisplacedPosition(input, displacement, GeometryTime);
    const float4 world = mul(float4(position, 1), instance.World);
    const float4 view = mul(world, View);
    vertex.Position = mul(view, Projection);
#ifdef VIRTUAL_GEOMETRY_VELOCITY
    vertex.CurrentClip = vertex.Position;
    const float3 previous = DisplacedPosition(input, displacement, PreviousGeometryTime);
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

[outputtopology("triangle")][numthreads(64, 1, 1)] void main(uint3 group : SV_GroupID, uint lane : SV_GroupIndex,
                                                             out vertices MeshVertex outputVertices[64],
                                                             out indices uint3 outputTriangles[124],
                                                             out primitives PrimitiveOutput primitiveOutput[124])
{
#ifdef VIRTUAL_GEOMETRY_BINNED
    uint count = NativeBinCount;
#else
    uint count = Statistics.Load(4);
#endif
    const uint localIndex = group.x + group.y * min(count, 65535u);
    uint index = localIndex;
#ifdef VIRTUAL_GEOMETRY_BINNED
    index += NativeBinOffset;
#endif
    VirtualGeometryGPUCluster cluster = (VirtualGeometryGPUCluster)0;
    VirtualGeometryGPUAsset asset = (VirtualGeometryGPUAsset)0;
    VisibleVirtualCluster item = (VisibleVirtualCluster)0;
    GPUInstanceData instance = (GPUInstanceData)0;
    float4 displacement = float4(-1, 0, 0, 0);
    bool refine = false;
    if (localIndex < count)
    {
        item = Visible[index];
        cluster = Clusters[item.ClusterIndex];
        instance = Instances[item.InstanceIndex];
        asset = Assets[item.Flags];
        displacement = LoadSceneDisplacement(Materials, item.MaterialIndex);
        const float3 center = mul(float4(cluster.Bounds.xyz, 1), instance.World).xyz;
        const float distance = length(center - CameraPos);
        const float worldRadius = cluster.Bounds.w * max(length(instance.World[0].xyz),
                                  max(length(instance.World[1].xyz), length(instance.World[2].xyz)));
        refine = displacement.x >= 0 && displacement.y != 0 && any(displacement.zw != 0) &&
                 cluster.TriangleCount <= 16 && worldRadius > 0.025 * distance;
    }
    SetMeshOutputCounts(refine ? cluster.TriangleCount * 4 : cluster.VertexCount,
                        refine ? cluster.TriangleCount * 3 : cluster.TriangleCount);
    if (localIndex >= count)
    {
        return;
    }
    const bool doubleSided = (Materials.Load(item.MaterialIndex * GPU_SCENE_MATERIAL_STRIDE + 40) & 4u) != 0;
    if (refine)
    {
        if (lane < cluster.TriangleCount)
        {
            const uint3 indices = TriangleIndices(asset, cluster, lane);
            const NativeVertex a = ReadNativeVertex(asset, cluster, indices.x);
            const NativeVertex b = ReadNativeVertex(asset, cluster, indices.y);
            const NativeVertex c = ReadNativeVertex(asset, cluster, indices.z);
            NativeVertex middle;
            middle.Position = (a.Position + b.Position + c.Position) / 3;
            middle.Normal = (a.Normal + b.Normal + c.Normal) / 3;
            middle.UV = (a.UV + b.UV + c.UV) / 3;
            middle.Color = (a.Color + b.Color + c.Color) / 3;
            const uint first = lane * 4;
            outputVertices[first] = MakeNativeVertex(a, displacement, instance, asset, cluster, item);
            outputVertices[first + 1] = MakeNativeVertex(b, displacement, instance, asset, cluster, item);
            outputVertices[first + 2] = MakeNativeVertex(c, displacement, instance, asset, cluster, item);
            outputVertices[first + 3] = MakeNativeVertex(middle, displacement, instance, asset, cluster, item);
            const uint face = lane * 3;
            outputTriangles[face] = first + uint3(0, 1, 3);
            outputTriangles[face + 1] = first + uint3(1, 2, 3);
            outputTriangles[face + 2] = first + uint3(2, 0, 3);
            primitiveOutput[face].Cull = false;
            primitiveOutput[face + 1].Cull = false;
            primitiveOutput[face + 2].Cull = false;
        }
        return;
    }

    for (uint vertexIndex = lane; vertexIndex < cluster.VertexCount; vertexIndex += 64)
    {
        outputVertices[vertexIndex] = MakeNativeVertex(ReadNativeVertex(asset, cluster, vertexIndex), displacement,
                                                        instance, asset, cluster, item);
    }
    for (uint primitiveIndex = lane; primitiveIndex < cluster.TriangleCount; primitiveIndex += 64)
    {
        const uint3 indices = TriangleIndices(asset, cluster, primitiveIndex);
        outputTriangles[primitiveIndex] = indices;
        const NativeVertex a = ReadNativeVertex(asset, cluster, indices.x);
        const NativeVertex b = ReadNativeVertex(asset, cluster, indices.y);
        const NativeVertex c = ReadNativeVertex(asset, cluster, indices.z);
        primitiveOutput[primitiveIndex].Cull = !doubleSided && NativeBackFace(DisplacedPosition(a, displacement, GeometryTime),
            DisplacedPosition(b, displacement, GeometryTime), DisplacedPosition(c, displacement, GeometryTime), instance);
    }
}
