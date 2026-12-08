#include "GPUVisibilityCommon.hlsli"

// [0] = final visible, [1] = triangles, [2] = index vertices, [3..10] = LOD0..LOD7 counts.
groupshared uint s_GroupLodStats[11];

[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID, uint groupIndex : SV_GroupIndex)
{
    if (groupIndex < 11u)
    {
        s_GroupLodStats[groupIndex] = 0u;
    }
    GroupMemoryBarrierWithGroupSync();

    const uint slot = id.x;
    bool isVisible = false;
    uint selected = 0u;
    uint selectedIndexCount = 0u;

    if (slot < Slots)
    {
        uint4 result = gResult[slot];
        if (result.w == 1u)
        {
            isVisible = true;
            const GPUInstanceData instance = gInstances[slot];
            const bool native = NativeHierarchy != 0u && (instance.Flags & 16u) != 0u;
            bool geometryLoaded = false;

            if (EnableLOD != 0u && !native && instance.LODGroupIndex < GroupCount)
            {
                const GPULODGroup group = gGroups[instance.LODGroupIndex];
                const uint count = min(group.Count, 8u);
                if (count > 0u && group.Offset < LevelCount && count <= LevelCount - group.Offset)
                {
                    const float4 center = mul(float4(instance.BoundsCenter.xyz, 1.0f), View);
                    const float radius = length(instance.BoundsExtents.xyz);
                    // 近クリップ面と交差する場合は、常に詳細な形状を維持する。
                    const float4 nearest = mul(float4(center.xy, center.z - radius, 1.0f), Projection);
                    const bool nearCamera = !all(isfinite(nearest)) || nearest.z >= nearest.w || nearest.w <= 0.0f;
                    float size = radius * abs(Projection[1][1]) / max(center.z - radius, 0.00001f);
                    if (!isfinite(size))
                    {
                        const float distance = length(center.xyz);
                        if (distance < instance.LodDistances.x)
                        {
                            selected = 0u;
                        }
                        else if (distance < instance.LodDistances.y)
                        {
                            selected = 1u;
                        }
                        else
                        {
                            selected = 2u;
                        }
                        selected = min(selected, count - 1u);
                    }
                    else if (!nearCamera)
                    {
                        if (LODBias != 0.0f)
                        {
                            size *= exp2(-LODBias);
                        }
                        selected = count - 1u;
                        [loop] for (uint level = 0u; level < count; ++level)
                        {
                            if (size >= gLevels[group.Offset + level].Threshold)
                            {
                                selected = level;
                                break;
                            }
                        }
                        const uint previous = gHistory[slot].x;
                        if (previous < count)
                        {
                            selected = previous;
                            [unroll] for (uint step = 0u; step < 8u; ++step)
                            {
                                if (selected + 1u >= count)
                                {
                                    break;
                                }
                                const GPULODLevel oldLevel = gLevels[group.Offset + selected];
                                if (size >= oldLevel.Threshold * (1.0f - oldLevel.Hysteresis))
                                {
                                    break;
                                }
                                ++selected;
                            }
                            [unroll] for (uint refine = 0u; refine < 8u; ++refine)
                            {
                                if (selected == 0u)
                                {
                                    break;
                                }
                                const GPULODLevel nextLevel = gLevels[group.Offset + selected - 1u];
                                if (size < nextLevel.Threshold * (1.0f + nextLevel.Hysteresis))
                                {
                                    break;
                                }
                                --selected;
                            }
                        }
                    }
                    if (ForceLOD != 0xffffffffu)
                    {
                        selected = min(ForceLOD, count - 1u);
                    }
                    [unroll] for (uint fallback = 0u; fallback < 8u; ++fallback)
                    {
                        if (fallback > selected)
                        {
                            break;
                        }
                        const uint candidate = selected - fallback;
                        const uint mesh = gLevels[group.Offset + candidate].MeshIndex;
                        // FXC の HLSL の論理式は短絡評価されるとは限らない。ルート SRV には
                        // 記述子の長さがないため、読み取り前に InvalidID を除外する。
                        if (mesh >= MeshCount)
                        {
                            continue;
                        }
                        const uint4 geometry = gGeometry[mesh];
                        if (geometry.w != 0u && geometry.y != 0u)
                        {
                            result.y = mesh;
                            selected = candidate;
                            selectedIndexCount = geometry.y;
                            geometryLoaded = true;
                            break;
                        }
                        if (candidate == 0u)
                        {
                            selected = 0u; // 検証済みの元の Mesh を保持する。
                        }
                    }
                }
            }

            if (!geometryLoaded)
            {
                selectedIndexCount = gGeometry[result.y].y;
            }
            result.z = selected;
            gResult[slot] = result;
            gHistory[slot].x = selected;
        }
    }

    uint unused;
    if (isVisible)
    {
        InterlockedAdd(s_GroupLodStats[0], 1u, unused);
        InterlockedAdd(s_GroupLodStats[1], selectedIndexCount / 3u, unused);
        InterlockedAdd(s_GroupLodStats[2], selectedIndexCount, unused);
        InterlockedAdd(s_GroupLodStats[3u + min(selected, 7u)], 1u, unused);
    }

    GroupMemoryBarrierWithGroupSync();

    if (groupIndex < 11u && s_GroupLodStats[groupIndex] != 0u)
    {
        gStatistics.InterlockedAdd(20u + groupIndex * 4u, s_GroupLodStats[groupIndex], unused);
    }
}
