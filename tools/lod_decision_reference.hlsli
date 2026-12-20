// Pre-demand-gate LOD decision only. The fixture runs the production fallback, history writes and statistics.
uint ReferenceLod(uint slot, GPULODGroup group, uint count)
{
    const GPUInstanceData instance = gInstances[slot];
    uint selected = 0u;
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
    return selected;
}
