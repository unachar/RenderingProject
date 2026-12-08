#include "GpuSceneCommon.hlsli"
StructuredBuffer<GPUInstanceData> SceneInstances : register(t3);
ByteAddressBuffer CandidateCommands : register(t0);
RWByteAddressBuffer VisibleCommands : register(u0);
RWByteAddressBuffer VisibleCommandCount : register(u1);
Texture2D<float> PreviousHiZ : register(t1);
Texture2D<float> CurrentHiZ : register(t2);
SamplerState HiZSampler : register(s0);

cbuffer CullConstants : register(b0)
{
    row_major float4x4 World;
    row_major float4x4 ViewProjection;
    float4 LocalCenter;
    float4 LocalExtents;
    uint CommandStrideBytes;
    uint CandidateCount;
    uint EnableFrustumCulling;
    uint Phase;
    uint EnableOcclusion;
    uint HiZWidth;
    uint HiZHeight;
    uint HiZMipCount;
    uint PreviousHiZValid;
    uint CurrentHiZValid;
    uint SceneInstanceId;
};

bool IsOccluded(Texture2D<float> hierarchy, float2 uvMinimum, float2 uvMaximum, float nearestDepth)
{
    float2 extentPixels = max((uvMaximum - uvMinimum) * float2(HiZWidth, HiZHeight), 1.0f);
    float mip = clamp(floor(log2(max(extentPixels.x, extentPixels.y))), 0.0f, (float)max(HiZMipCount, 1u) - 1.0f);
    float2 center = (uvMinimum + uvMaximum) * 0.5f;
    float maximumDepth = hierarchy.SampleLevel(HiZSampler, center, mip);
    maximumDepth = min(maximumDepth, hierarchy.SampleLevel(HiZSampler, uvMinimum, mip));
    maximumDepth = min(maximumDepth, hierarchy.SampleLevel(HiZSampler, float2(uvMaximum.x, uvMinimum.y), mip));
    maximumDepth = min(maximumDepth, hierarchy.SampleLevel(HiZSampler, float2(uvMinimum.x, uvMaximum.y), mip));
    maximumDepth = min(maximumDepth, hierarchy.SampleLevel(HiZSampler, uvMaximum, mip));
    return maximumDepth > nearestDepth + 0.0015f;
}

groupshared uint GroupVisible;
groupshared uint GroupDestinationBase;
groupshared uint GroupCommandCount;

uint IsObjectVisible()
{
    const bool runOcclusion = EnableOcclusion != 0u && Phase != 0u;
    bool instanceActive = true;
    row_major float4x4 localToClip = (row_major float4x4)0;
    float3 boundsCenter = LocalCenter.xyz;
    float3 boundsExtents = LocalExtents.xyz;

    if (SceneInstanceId != 0xffffffffu)
    {
        // Keep root-SRV load strictly inside the guard because FXC may not short-circuit &&.
        const uint instanceFlags = SceneInstances[SceneInstanceId].Flags;
        if ((instanceFlags & 1u) == 0u)
        {
            instanceActive = false;
        }
        else if (EnableFrustumCulling != 0u || runOcclusion)
        {
            // GPU シーンのワールド境界にはディスプレイスメント・頂点変形の拡張分が含まれる。
            localToClip = ViewProjection;
            boundsCenter = SceneInstances[SceneInstanceId].BoundsCenter.xyz;
            boundsExtents = SceneInstances[SceneInstanceId].BoundsExtents.xyz;
        }
    }
    else if (EnableFrustumCulling != 0u || runOcclusion)
    {
        localToClip = mul(World, ViewProjection);
    }

    uint result = 1u;
    if (!instanceActive)
    {
        result = 0u;
    }
    else if (EnableFrustumCulling != 0u || runOcclusion)
    {
        const float frustumGuard = 1.02f;

        // Fast path when only frustum culling is needed: test the 6 clip-space half-space planes directly.
        if (!runOcclusion)
        {
            const float4 col0 = float4(localToClip[0].x, localToClip[1].x, localToClip[2].x, localToClip[3].x);
            const float4 col1 = float4(localToClip[0].y, localToClip[1].y, localToClip[2].y, localToClip[3].y);
            const float4 col2 = float4(localToClip[0].z, localToClip[1].z, localToClip[2].z, localToClip[3].z);
            const float4 col3 = float4(localToClip[0].w, localToClip[1].w, localToClip[2].w, localToClip[3].w);
            const float4 guardedCol3 = col3 * frustumGuard;
            const float4 planes[6] = {
                guardedCol3 + col0,
                guardedCol3 - col0,
                guardedCol3 + col1,
                guardedCol3 - col1,
                col2,
                col3 - col2
            };

            [unroll] for (uint planeIndex = 0u; planeIndex < 6u; ++planeIndex)
            {
                const float4 plane = planes[planeIndex];
                const float distance = dot(plane.xyz, boundsCenter) + plane.w;
                const float projected = dot(abs(plane.xyz), boundsExtents);
                if (distance < -projected)
                {
                    result = 0u;
                }
            }
        }
        else
        {
            const float4 clipCenter = mul(float4(boundsCenter, 1.0f), localToClip);
            const float4 clipAxisX = localToClip[0] * boundsExtents.x;
            const float4 clipAxisY = localToClip[1] * boundsExtents.y;
            const float4 clipAxisZ = localToClip[2] * boundsExtents.z;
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
            float2 uvMinimum = 1.0f;
            float2 uvMaximum = 0.0f;
            float nearestDepth = 0.0f;
            uint invalidOcclusion = 0u;

            [unroll] for (uint cornerIndex = 0u; cornerIndex < 8u; ++cornerIndex)
            {
                const float4 clipPosition = corners[cornerIndex];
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
                if (!all(isfinite(clipPosition)) || clipPosition.w <= 1.0e-5f || clipPosition.z <= 0.0f ||
                    clipPosition.z >= clipPosition.w)
                {
                    invalidOcclusion = 1u;
                }
                const float inverseW = rcp(max(abs(clipPosition.w), 1.0e-5f));
                const float3 ndc = clipPosition.xyz * inverseW;
                const float2 uv = ndc.xy * float2(0.5f, -0.5f) + 0.5f;
                uvMinimum = min(uvMinimum, uv);
                uvMaximum = max(uvMaximum, uv);
                nearestDepth = max(nearestDepth, ndc.z);
            }

            if (EnableFrustumCulling != 0u && outsideMask != 0u)
            {
                result = 0u;
            }

            if (result != 0u && invalidOcclusion == 0u)
            {
                const float2 hiZInvSize = rcp(float2(max(HiZWidth, 1u), max(HiZHeight, 1u)));
                uvMinimum -= hiZInvSize;
                uvMaximum += hiZInvSize;
                const bool insideHiZ = all(uvMinimum >= 0.0f) && all(uvMaximum < 1.0f) && all(uvMaximum >= uvMinimum);
                if (insideHiZ)
                {
                    nearestDepth = saturate(nearestDepth);
                    if (Phase == 1u)
                    {
                        if (PreviousHiZValid != 0u && IsOccluded(PreviousHiZ, uvMinimum, uvMaximum, nearestDepth))
                        {
                            result = 0u;
                        }
                    }
                    else if (Phase == 2u)
                    {
                        if (PreviousHiZValid == 0u || !IsOccluded(PreviousHiZ, uvMinimum, uvMaximum, nearestDepth) ||
                            (CurrentHiZValid != 0u && IsOccluded(CurrentHiZ, uvMinimum, uvMaximum, nearestDepth)))
                        {
                            result = 0u;
                        }
                    }
                }
                else if (Phase == 2u)
                {
                    result = 0u;
                }
            }
        }
    }
    return result;
}

void CopyCommand(uint sourceBase, uint destinationBase)
{
    uint byteOffset = 0;
    for (; byteOffset + 16 <= CommandStrideBytes; byteOffset += 16)
    {
        VisibleCommands.Store4(destinationBase + byteOffset, CandidateCommands.Load4(sourceBase + byteOffset));
    }
    for (; byteOffset < CommandStrideBytes; byteOffset += 4)
    {
        VisibleCommands.Store(destinationBase + byteOffset, CandidateCommands.Load(sourceBase + byteOffset));
    }
}

[numthreads(64, 1, 1)] void main(uint3 groupId : SV_GroupID, uint groupThreadIndex : SV_GroupIndex,
                                 uint3 dispatchThreadId : SV_DispatchThreadID) {
    const uint groupBegin = groupId.x * 64;

    if (groupThreadIndex == 0)
    {
        GroupVisible = IsObjectVisible();
        GroupDestinationBase = 0;
        GroupCommandCount = groupBegin < CandidateCount ? min(64u, CandidateCount - groupBegin) : 0u;

        if (GroupVisible != 0 && GroupCommandCount != 0)
        {
            VisibleCommandCount.InterlockedAdd(0, GroupCommandCount, GroupDestinationBase);
        }
    }

    GroupMemoryBarrierWithGroupSync();

    const uint commandIndex = dispatchThreadId.x;
    if (GroupVisible == 0 || commandIndex >= CandidateCount)
    {
        return;
    }

    const uint visibleIndex = GroupDestinationBase + groupThreadIndex;
    CopyCommand(commandIndex * CommandStrideBytes, visibleIndex * CommandStrideBytes);
}
