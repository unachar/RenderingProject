#include "GPUVisibilityCommon.hlsli"

// [0] = final visible, [1] = triangles, [2] = index vertices, [3..10] = LOD0..LOD7 counts.
groupshared uint s_GroupLodStats[11];

// The caller has validated the group and count. Geometry residency fallback still runs for
// every selected level, including forced LODs and single-level groups.
uint SelectRequestedLOD(uint slot, GPULODGroup group, uint count)
{
    if (ForceLOD != 0xffffffffu || count == 1u)
    {
        return min(ForceLOD, count - 1u);
    }

    const float4 center = mul(float4(gInstances[slot].BoundsCenter.xyz, 1.0f), View);
    const float radius = length(gInstances[slot].BoundsExtents.xyz);
    const float4 nearest = mul(float4(center.xy, center.z - radius, 1.0f), Projection);
    const bool nearCamera = !all(isfinite(nearest)) || nearest.z >= nearest.w || nearest.w <= 0.0f;
    float size = radius * abs(Projection[1][1]) / max(center.z - radius, 0.00001f);
    if (!isfinite(size))
    {
        const float distance = length(center.xyz);
        const float2 lodDistances = gInstances[slot].LodDistances.xy;
        const uint level = distance < lodDistances.x ? 0u : (distance < lodDistances.y ? 1u : 2u);
        return min(level, count - 1u);
    }
    if (nearCamera)
    {
        return 0u;
    }
    if (LODBias != 0.0f)
    {
        size *= exp2(-LODBias);
    }

    const uint previous = gHistory[slot].x;
    if (previous >= count)
    {
        // Without usable history, find the first matching level. With history
        // the initial threshold scan would be overwritten before it is used.
        [loop] for (uint level = 0u; level < count; ++level)
        {
            if (size >= gLevels[group.Offset + level].Threshold)
            {
                return level;
            }
        }
        return count - 1u;
    }

    uint selected = previous;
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
    return selected;
}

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
            const bool native = NativeHierarchy != 0u && (gInstances[slot].Flags & 16u) != 0u;
            bool geometryLoaded = false;

            if (EnableLOD != 0u && !native && gInstances[slot].LODGroupIndex < GroupCount)
            {
                const GPULODGroup group = gGroups[gInstances[slot].LODGroupIndex];
                const uint count = min(group.Count, 8u);
                if (count > 0u && group.Offset < LevelCount && count <= LevelCount - group.Offset)
                {
                    selected = SelectRequestedLOD(slot, group, count);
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
