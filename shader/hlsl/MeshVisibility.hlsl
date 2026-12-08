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

bool ProjectMeshBoundsToHiZ(float3 center, float3 extents, float4x4 localToClip, out float2 uvMinimum,
                            out float2 uvMaximum, out float nearestDepth)
{
    uvMinimum = 1.0f;
    uvMaximum = 0.0f;
    nearestDepth = 0.0f;

    const float4 clipCenter = mul(float4(center, 1.0f), localToClip);
    const float4 clipAxisX = localToClip[0] * extents.x;
    const float4 clipAxisY = localToClip[1] * extents.y;
    const float4 clipAxisZ = localToClip[2] * extents.z;
    const float4 baseNeg = clipCenter - clipAxisX;
    const float4 basePos = clipCenter + clipAxisX;
    const float4 yNeg0 = baseNeg - clipAxisY;
    const float4 yPos0 = baseNeg + clipAxisY;
    const float4 yNeg1 = basePos - clipAxisY;
    const float4 yPos1 = basePos + clipAxisY;
    const float4 corners[8] = {
        yNeg0 - clipAxisZ, yNeg1 - clipAxisZ, yPos0 - clipAxisZ, yPos1 - clipAxisZ,
        yNeg0 + clipAxisZ, yNeg1 + clipAxisZ, yPos0 + clipAxisZ, yPos1 + clipAxisZ
    };

    [unroll] for (uint corner = 0u; corner < 8u; ++corner)
    {
        const float4 clipPosition = corners[corner];
        if (!all(isfinite(clipPosition)) || clipPosition.w <= 1.0e-5f || clipPosition.z <= 0.0f ||
            clipPosition.z >= clipPosition.w)
        {
            return false;
        }
        const float3 ndc = clipPosition.xyz / clipPosition.w;
        const float2 uv = ndc.xy * float2(0.5f, -0.5f) + 0.5f;
        uvMinimum = min(uvMinimum, uv);
        uvMaximum = max(uvMaximum, uv);
        nearestDepth = max(nearestDepth, ndc.z);
    }

    const float2 hiZInvSize = 1.0f / float2(max(HiZWidth, 1u), max(HiZHeight, 1u));
    uvMinimum -= hiZInvSize;
    uvMaximum += hiZInvSize;
    return all(uvMinimum >= 0.0f) && all(uvMaximum < 1.0f) && all(uvMaximum >= uvMinimum);
}

bool MeshBoundsVisibleWithMatrices(float3 center, float3 extents, float4x4 localToClip, float4x4 previousLocalToClip)
{
    const float frustumGuard = 1.02f;
    const float4 clipCenter = mul(float4(center, 1.0f), localToClip);
    const float4 clipAxisX = localToClip[0] * extents.x;
    const float4 clipAxisY = localToClip[1] * extents.y;
    const float4 clipAxisZ = localToClip[2] * extents.z;
    const float4 baseNeg = clipCenter - clipAxisX;
    const float4 basePos = clipCenter + clipAxisX;
    const float4 yNeg0 = baseNeg - clipAxisY;
    const float4 yPos0 = baseNeg + clipAxisY;
    const float4 yNeg1 = basePos - clipAxisY;
    const float4 yPos1 = basePos + clipAxisY;
    const float4 corners[8] = {
        yNeg0 - clipAxisZ, yNeg1 - clipAxisZ, yPos0 - clipAxisZ, yPos1 - clipAxisZ,
        yNeg0 + clipAxisZ, yNeg1 + clipAxisZ, yPos0 + clipAxisZ, yPos1 + clipAxisZ
    };

    uint outsideMask = 0x3fu;
    [unroll] for (uint corner = 0u; corner < 8u; ++corner)
    {
        const float4 clipPosition = corners[corner];
        const float guardW = clipPosition.w * frustumGuard;
        uint cornerMask = 0u;
        if (clipPosition.x < -guardW)
        {
            cornerMask |= 0x01u;
        }
        if (clipPosition.x > guardW)
        {
            cornerMask |= 0x02u;
        }
        if (clipPosition.y < -guardW)
        {
            cornerMask |= 0x04u;
        }
        if (clipPosition.y > guardW)
        {
            cornerMask |= 0x08u;
        }
        if (clipPosition.z < 0.0f)
        {
            cornerMask |= 0x10u;
        }
        if (clipPosition.z > clipPosition.w)
        {
            cornerMask |= 0x20u;
        }
        outsideMask &= cornerMask;
    }

    if (outsideMask != 0u)
    {
        return (MeshFrustumEnabled & 1u) == 0u && OcclusionPhase != 2u;
    }
    if (OcclusionPhase == 0u)
    {
        return true;
    }

    // 前フレーム Hi-Z との比較は前フレームのビュー射影（PreviousWorld * PreviousViewProjection）を使う。
    float2 previousUvMin = 1.0f;
    float2 previousUvMax = 0.0f;
    float previousNearest = 0.0f;
    bool occludedByPrevious = false;
    if (PreviousHiZValid != 0u)
    {
        if (ProjectMeshBoundsToHiZ(center, extents, previousLocalToClip, previousUvMin, previousUvMax, previousNearest))
        {
            occludedByPrevious = MeshObjectOccluded(PreviousHiZ, previousUvMin, previousUvMax, saturate(previousNearest));
        }
    }

    if (OcclusionPhase == 1u)
    {
        return !occludedByPrevious;
    }
    if (!occludedByPrevious)
    {
        return false;
    }
    if (CurrentHiZValid == 0u)
    {
        return true;
    }

    float2 currentUvMin = 1.0f;
    float2 currentUvMax = 0.0f;
    float currentNearest = 0.0f;
    [unroll] for (uint cornerIndex = 0u; cornerIndex < 8u; ++cornerIndex)
    {
        const float4 clipPosition = corners[cornerIndex];
        if (!all(isfinite(clipPosition)) || clipPosition.w <= 1.0e-5f || clipPosition.z <= 0.0f ||
            clipPosition.z >= clipPosition.w)
        {
            return true;
        }
        const float3 ndc = clipPosition.xyz / clipPosition.w;
        const float2 uv = ndc.xy * float2(0.5f, -0.5f) + 0.5f;
        currentUvMin = min(currentUvMin, uv);
        currentUvMax = max(currentUvMax, uv);
        currentNearest = max(currentNearest, ndc.z);
    }
    const float2 hiZInvSize = 1.0f / float2(max(HiZWidth, 1u), max(HiZHeight, 1u));
    currentUvMin -= hiZInvSize;
    currentUvMax += hiZInvSize;
    if (any(currentUvMin < 0.0f) || any(currentUvMax >= 1.0f) || any(currentUvMax < currentUvMin))
    {
        return true;
    }
    return !MeshObjectOccluded(CurrentHiZ, currentUvMin, currentUvMax, saturate(currentNearest));
}

bool MeshBoundsVisible(float3 center, float3 extents)
{
    const float4x4 localToClip = mul(mul(World, View), Projection);
    const float4x4 previousLocalToClip = mul(PreviousWorld, PreviousViewProjection);
    return MeshBoundsVisibleWithMatrices(center, extents, localToClip, previousLocalToClip);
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

float3 MeshletDebugColor(uint meshletIndex)
{
    uint id = ((meshletIndex + 1u) * 0x9e3779b1u) ^ 0x85ebca6bu;
    id ^= id >> 16;
    id *= 0x7feb352du;
    id ^= id >> 15;
    id *= 0x846ca68bu;
    id ^= id >> 16;
    return 0.18f + 0.82f * (float3(id & 255u, (id >> 8) & 255u, (id >> 16) & 255u) / 255.0f);
}

PSInput3D BuildMeshVertexFast(uint index, uint meshletIndex, float4x4 worldView, float4x4 localToClip)
{
    StaticVertex input = MeshVertices[index];
    PSInput3D output;
    const float4 localPosition = float4(input.Position, 1.0f);
    const float4 worldPosition = mul(localPosition, World);
    const float4 viewPosition = mul(localPosition, worldView);
    output.Position = mul(localPosition, localToClip);
    output.Normal = normalize(mul(input.Normal, (float3x3)World));
    output.TexCoord = input.TexCoord;
    output.Diffuse = input.Diffuse;
    if ((MeshFrustumEnabled & 2u) != 0u)
    {
        output.Diffuse.rgb = MeshletDebugColor(meshletIndex);
    }
    output.WorldPos = worldPosition.xyz;
    output.ViewPos = viewPosition.xyz;
    output.CameraPos = CameraPos;
    output.SniVector = (worldPosition.xyz - SniParams.xyz) / max(SniParams.w, 0.0001f) * step(0.0f, SniParams.w);
    return output;
}

PSInput3D BuildMeshVertex(uint index, uint meshletIndex)
{
    const float4x4 worldView = mul(World, View);
    const float4x4 localToClip = mul(worldView, Projection);
    return BuildMeshVertexFast(index, meshletIndex, worldView, localToClip);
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
    const float4x4 worldView = mul(World, View);
    const float4x4 localToClip = mul(worldView, Projection);
    const uint outputBase = threadIndex * 3u;
    outputVertices[outputBase + 0u] =
        BuildMeshVertexFast(LoadMeshIndex(firstIndex + outputBase + 0u), payload.MeshletIndex, worldView, localToClip);
    outputVertices[outputBase + 1u] =
        BuildMeshVertexFast(LoadMeshIndex(firstIndex + outputBase + 1u), payload.MeshletIndex, worldView, localToClip);
    outputVertices[outputBase + 2u] =
        BuildMeshVertexFast(LoadMeshIndex(firstIndex + outputBase + 2u), payload.MeshletIndex, worldView, localToClip);
    outputTriangles[threadIndex] = uint3(outputBase, outputBase + 1u, outputBase + 2u);
}

#endif
