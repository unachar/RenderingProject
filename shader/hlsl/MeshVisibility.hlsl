#define SHADER_3D
#include "common.hlsl"
#include "MeshletBounds.hlsli"

struct StaticVertex
{
    float3 Position;
    float3 Normal;
    float2 TexCoord;
    float4 Diffuse;
};

StructuredBuffer<StaticVertex> MeshVertices : register(t20);
ByteAddressBuffer MeshIndices : register(t21);
Texture2D<float> PreviousHiZ : register(t22);
Texture2D<float> CurrentHiZ : register(t23);

cbuffer MeshDispatchConstants : register(b4)
{
    uint MeshIndexCount;
    uint MeshIndexMode; // 0 = uint32, 1 = uint16, 2 = non-indexed, 3 = non-indexed with bounds at t21,
                        // 4 = 3 + プール（MeshletBase はタイルの先頭）
    uint OcclusionPhase;
    uint PreviousHiZValid;
    uint CurrentHiZValid;
    uint HiZWidth;
    uint HiZHeight;
    uint HiZMipCount;
    float3 MeshLocalCenter;
    uint MeshFrustumEnabled;
    float3 MeshLocalExtents;
    uint MeshletBase;
};

struct MeshPayload
{
    uint MeshletIndex;
};

groupshared MeshPayload AmplificationPayload;
groupshared uint MeshletVisible;

uint MeshIndexLimit()
{
    return MeshIndexMode == 4u ? MeshletBase * MeshletElementCount + MeshIndexCount : MeshIndexCount;
}

uint LoadMeshIndex(uint index)
{
    if (MeshIndexMode >= 2u)
    {
        return index; // インデックスなしの手続き的な形状
    }
    if (MeshIndexMode == 1u)
    {
        uint packed = MeshIndices.Load((index >> 1u) * 4u);
        return (index & 1u) != 0u ? packed >> 16u : packed & 0xffffu;
    }
    return MeshIndices.Load(index * 4u);
}

bool MeshObjectOccluded(Texture2D<float> hierarchy, float2 uvMinimum, float2 uvMaximum, float nearestDepth)
{
    float2 extentPixels = max((uvMaximum - uvMinimum) * float2(HiZWidth, HiZHeight), 1.0f);
    const uint mip = min((uint)ceil(log2(max(extentPixels.x, extentPixels.y))), max(HiZMipCount, 1u) - 1u);
    uint width, height, levels;
    hierarchy.GetDimensions(mip, width, height, levels);
    const uint2 size = uint2(width, height);
    const uint2 first = min((uint2)(uvMinimum * size), size - 1u);
    const uint2 last = min((uint2)(uvMaximum * size), size - 1u);
    // Read every overlapping texel or keep the meshlet visible.
    if (any(last - first > 1u))
    {
        return false;
    }
    float depth = min(hierarchy.Load(int3(first, mip)), hierarchy.Load(int3(last, mip)));
    depth = min(depth, hierarchy.Load(int3(first.x, last.y, mip)));
    depth = min(depth, hierarchy.Load(int3(last.x, first.y, mip)));
    return depth > nearestDepth + 0.0015f;
}

bool MeshBoundsVisible(float3 center, float3 extents)
{
    bool outsideLeft = true;
    bool outsideRight = true;
    bool outsideBottom = true;
    bool outsideTop = true;
    bool outsideNear = true;
    bool outsideFar = true;
    bool crossesNearPlane = false;
    float2 uvMinimum = 1.0f;
    float2 uvMaximum = 0.0f;
    float nearestDepth = 0.0f;
    [unroll] for (uint corner = 0u; corner < 8u; ++corner)
    {
        float3 signValue =
            float3((corner & 1u) ? 1.0f : -1.0f, (corner & 2u) ? 1.0f : -1.0f, (corner & 4u) ? 1.0f : -1.0f);
        float3 localPosition = center + extents * signValue;
        float4 worldPosition = mul(float4(localPosition, 1.0f), World);
        float4 viewPosition = mul(worldPosition, View);
        float4 clipPosition = mul(viewPosition, Projection);
        outsideLeft = outsideLeft && clipPosition.x < -clipPosition.w;
        outsideRight = outsideRight && clipPosition.x > clipPosition.w;
        outsideBottom = outsideBottom && clipPosition.y < -clipPosition.w;
        outsideTop = outsideTop && clipPosition.y > clipPosition.w;
        outsideNear = outsideNear && clipPosition.z < 0.0f;
        outsideFar = outsideFar && clipPosition.z > clipPosition.w;
        crossesNearPlane = crossesNearPlane || clipPosition.w <= 0.0f || clipPosition.z >= clipPosition.w;
        float3 ndc = clipPosition.xyz / max(abs(clipPosition.w), 1.0e-5f);
        float2 uv = ndc.xy * float2(0.5f, -0.5f) + 0.5f;
        uvMinimum = min(uvMinimum, uv);
        uvMaximum = max(uvMaximum, uv);
        nearestDepth = max(nearestDepth, ndc.z);
    }
    const bool outsideFrustum = outsideLeft || outsideRight || outsideBottom || outsideTop || outsideNear || outsideFar;
    if (outsideFrustum)
    {
        return MeshFrustumEnabled == 0u && OcclusionPhase != 2u;
    }
    if (OcclusionPhase == 0u)
    {
        return true;
    }
    if (crossesNearPlane)
    {
        return OcclusionPhase != 2u;
    }
    uvMinimum = saturate(uvMinimum);
    uvMaximum = saturate(uvMaximum);
    nearestDepth = saturate(nearestDepth);
    if (OcclusionPhase == 1u)
    {
        return PreviousHiZValid == 0u || !MeshObjectOccluded(PreviousHiZ, uvMinimum, uvMaximum, nearestDepth);
    }
    if (PreviousHiZValid == 0u)
    {
        return false;
    }
    if (!MeshObjectOccluded(PreviousHiZ, uvMinimum, uvMaximum, nearestDepth))
    {
        return false;
    }
    return CurrentHiZValid == 0u || !MeshObjectOccluded(CurrentHiZ, uvMinimum, uvMaximum, nearestDepth);
}

void CullMeshlet(uint meshlet, float3 low, float3 high)
{
    AmplificationPayload.MeshletIndex = meshlet;
    const float3 center = (low + high) * 0.5f;
    const float3 extents = max((high - low) * 0.5f, 0.0001f);
    MeshletVisible = MeshBoundsVisible(center, extents) ? 1u : 0u;
}

// MESH_VISIBILITY_NODE（TerrainMeshNodes.hlsl）：増幅シェーダー / メッシュシェーダーの入口は含めず、共通の関数だけ使う
#ifndef MESH_VISIBILITY_NODE
[numthreads(MeshletTriangleCount, 1, 1)] void ASMain(uint3 groupId : SV_GroupID, uint threadIndex : SV_GroupIndex) {
    uint meshlet = MeshletBase + groupId.x;
    if (MeshIndexMode >= 3u)
    {
        if (threadIndex == 0)
        {
            // The non-indexed path binds cached bounds in the unused index slot.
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
    GroupMemoryBarrierWithGroupSync();
    DispatchMesh(MeshletVisible, 1u, 1u, AmplificationPayload);
}
#endif

PSInput3D BuildMeshVertex(uint index)
{
    StaticVertex input = MeshVertices[index];
    PSInput3D output;
    float4 worldPosition = mul(float4(input.Position, 1.0f), World);
    float4 viewPosition = mul(worldPosition, View);
    output.Position = mul(viewPosition, Projection);
    output.Normal = normalize(mul(input.Normal, (float3x3)World));
    output.TexCoord = input.TexCoord;
    output.Diffuse = input.Diffuse;
    output.WorldPos = worldPosition.xyz;
    output.ViewPos = viewPosition.xyz;
    output.CameraPos = CameraPos;
    output.SniVector = (worldPosition.xyz - SniParams.xyz) / max(SniParams.w, 0.0001f) * step(0.0f, SniParams.w);
    return output;
}

#ifndef MESH_VISIBILITY_NODE
[outputtopology("triangle")][numthreads(MeshletTriangleCount, 1, 1)] void MSMain(in payload MeshPayload payload,
                                                               uint threadIndex : SV_GroupIndex,
                                                               out vertices PSInput3D outputVertices[MeshletElementCount],
                                                               out indices uint3 outputTriangles[MeshletTriangleCount]) {
    const uint firstIndex = payload.MeshletIndex * MeshletElementCount;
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

#endif
