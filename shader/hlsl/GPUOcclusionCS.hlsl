#include "GPUVisibilityCommon.hlsli"

groupshared uint s_GroupStats[5];

// AABB 全体を 1 ピクセル拡張して覆う。投影が不確かな場合は可視として扱う。
bool ProjectBounds(GPUInstanceData instance, out float2 minimum, out float2 maximum, out float nearest)
{
    minimum = 1.0f;
    maximum = 0.0f;
    nearest = 0.0f;
    bool validProjection = true;

    const float4 clipCenter = mul(float4(instance.BoundsCenter.xyz, 1.0f), PreviousViewProjection);
    const float4 clipAxisX = PreviousViewProjection[0] * instance.BoundsExtents.x;
    const float4 clipAxisY = PreviousViewProjection[1] * instance.BoundsExtents.y;
    const float4 clipAxisZ = PreviousViewProjection[2] * instance.BoundsExtents.z;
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
        const float4 clip = corners[corner];
        if (!all(isfinite(clip)) || clip.w <= 0.00001f || clip.z <= 0.0f || clip.z >= clip.w)
        {
            validProjection = false;
        }
        else
        {
            const float invW = rcp(clip.w);
            const float3 ndc = clip.xyz * invW;
            const float2 uv = ndc.xy * float2(0.5f, -0.5f) + 0.5f;
            minimum = min(minimum, uv);
            maximum = max(maximum, uv);
            nearest = max(nearest, ndc.z);
        }
    }

    if (!validProjection)
    {
        return false;
    }

    const float2 invHiZSize = rcp(HiZSize);
    minimum -= invHiZSize;
    maximum += invHiZSize;
    return all(minimum >= 0.0f) && all(maximum < 1.0f) && all(maximum >= minimum);
}

bool Occluded(float2 minimum, float2 maximum, float nearest)
{
    const uint maxMip = max(HiZMips, 1u) - 1u;
    const float2 extentTexels = max((maximum - minimum) * HiZSize, 1.0f);
    const float maxExtent = max(extentTexels.x, extentTexels.y);
    // Start near the target 2x2 mip level in O(1) while staying conservative for odd resolutions.
    uint mip = min((uint)max(0.0f, floor(log2(maxExtent)) - 1.0f), maxMip);

    uint width = 1u;
    uint height = 1u;
    uint mipCount = 1u;
    uint2 first = uint2(0u, 0u);
    uint2 last = uint2(0u, 0u);

    // 矩形が触れる全テクセルを読み取り、角のサンプル間に穴を残さない。
    [loop] for (; mip < HiZMips; ++mip)
    {
        gHiZ.GetDimensions(mip, width, height, mipCount);
        const float2 mipExtent = float2(width, height);
        const uint2 maxCoord = uint2(width - 1u, height - 1u);
        first = min((uint2)floor(minimum * mipExtent), maxCoord);
        last = min((uint2)floor(maximum * mipExtent), maxCoord);
        if (all(last - first <= 1u))
        {
            break;
        }
    }

    bool occluded = false;
    if (mip < HiZMips)
    {
        // Because last - first <= (1, 1), the footprint is at most a 2x2 texel quad.
        const float4 depths = float4(
            gHiZ.Load(int3(first.x, first.y, mip)),
            gHiZ.Load(int3(last.x, first.y, mip)),
            gHiZ.Load(int3(first.x, last.y, mip)),
            gHiZ.Load(int3(last.x, last.y, mip)));
        if (all(isfinite(depths)))
        {
            const float farthest = min(min(depths.x, depths.y), min(depths.z, depths.w));
            occluded = nearest < farthest - max(DepthBias, 0.0f);
        }
    }
    return occluded;
}

[numthreads(64, 1, 1)]
void Reset(uint3 id : SV_DispatchThreadID)
{
    if (id.x < 16u)
    {
        gStatistics.Store(id.x * 4u, 0u);
    }
}

[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID, uint groupIndex : SV_GroupIndex)
{
    if (groupIndex < 5u)
    {
        s_GroupStats[groupIndex] = 0u;
    }
    GroupMemoryBarrierWithGroupSync();

    const uint slot = id.x;
    uint localTotal = 0u;
    uint localFrustumCulled = 0u;
    uint localFrustumVisible = 0u;
    uint localTested = 0u;
    uint localOccluded = 0u;

    if (slot < Slots)
    {
        GPUInstanceData instance = gInstances[slot];
        uint4 history = gHistory[slot];
        if (ResetHistory != 0u || history.y != instance.Entity || history.z != instance.MeshIndex ||
            history.w != instance.LODGroupIndex)
        {
            gHistory[slot] = uint4(0xffffffffu, instance.Entity, instance.MeshIndex, instance.LODGroupIndex);
        }

        uint4 result = uint4(slot, instance.MeshIndex, 0u, 0u);
        bool validOpaque = (instance.Flags & 5u) == 5u && instance.MeshIndex < MeshCount;
        if (validOpaque)
        {
            validOpaque = gGeometry[instance.MeshIndex].w != 0u;
        }

        if (validOpaque)
        {
            localTotal = 1u;
            if (gFrustum[slot] == 0u)
            {
                result.w = 2u;
                localFrustumCulled = 1u;
            }
            else
            {
                bool replacedByImpostor = false;
                if ((instance.Flags & GPU_INSTANCE_IMPOSTOR_READY) != 0u && instance.LodDistances.w > 0.0f)
                {
                    const float3 impostorViewPosition =
                        mul(float4(GpuInstanceImpostorCenter(instance), 1.0f), View).xyz;
                    const float impostorDistanceSq = dot(impostorViewPosition, impostorViewPosition);
                    if (impostorDistanceSq >= instance.LodDistances.w * instance.LodDistances.w)
                    {
                        // w = 4：視錐台内で、切替距離より遠い → メッシュは描かずインポスターで描く。
                        // 判定はここ1か所だけ。ImpostorCullCS はこの結果を読んでインポスターを追加する。
                        result.w = 4u;
                        replacedByImpostor = true;
                    }
                }

                if (!replacedByImpostor)
                {
                    result.w = 1u;
                    localFrustumVisible = 1u;
                    // ネイティブの走査が時間方向のオクルージョンと再検査候補を管理する。
                    // ここでインスタンスを取り除くと、可視状態へ復帰できなくなる。
                    const bool native = NativeHierarchy != 0u && (instance.Flags & 16u) != 0u;
                    if (!native && EnableOcclusion != 0u && (instance.Flags & 8u) == 0u)
                    {
                        // 動的な形状や移動する変換には古い深度を使わない。
                        const bool stationary = all(instance.World[0] == instance.PreviousWorld[0]) &&
                                                all(instance.World[1] == instance.PreviousWorld[1]) &&
                                                all(instance.World[2] == instance.PreviousWorld[2]) &&
                                                all(instance.World[3] == instance.PreviousWorld[3]);
                        float2 minimum;
                        float2 maximum;
                        float nearest;
                        if (stationary && ProjectBounds(instance, minimum, maximum, nearest))
                        {
                            localTested = 1u;
                            if (Occluded(minimum, maximum, nearest))
                            {
                                result.w = 3u;
                                localOccluded = 1u;
                            }
                        }
                    }
                }
            }
        }
        gResult[slot] = result;
    }

    // Aggregate per-thread statistics in groupshared memory to reduce global atomic traffic by up to 64x.
    uint unused;
    if (localTotal != 0u)
    {
        InterlockedAdd(s_GroupStats[0], localTotal, unused);
    }
    if (localFrustumCulled != 0u)
    {
        InterlockedAdd(s_GroupStats[1], localFrustumCulled, unused);
    }
    if (localFrustumVisible != 0u)
    {
        InterlockedAdd(s_GroupStats[2], localFrustumVisible, unused);
    }
    if (localTested != 0u)
    {
        InterlockedAdd(s_GroupStats[3], localTested, unused);
    }
    if (localOccluded != 0u)
    {
        InterlockedAdd(s_GroupStats[4], localOccluded, unused);
    }

    GroupMemoryBarrierWithGroupSync();

    if (groupIndex < 5u && s_GroupStats[groupIndex] != 0u)
    {
        gStatistics.InterlockedAdd(groupIndex * 4u, s_GroupStats[groupIndex], unused);
    }
}

