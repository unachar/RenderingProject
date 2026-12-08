#include "GpuSceneCommon.hlsli"
StructuredBuffer<GPUInstanceData> gInstances : register(t0);
StructuredBuffer<uint4> gVisibility : register(t1);
StructuredBuffer<uint4> gGeometry : register(t2);
RWStructuredBuffer<uint4> gVisible : register(u0);
RWByteAddressBuffer gCount : register(u1);

cbuffer Limits : register(b0)
{
    uint Slots;
    uint Capacity;
    uint MeshCount;
}

groupshared uint s_GroupVisibleCount;
groupshared uint s_GroupBaseIndex;
groupshared uint s_GroupAllowedCount;

[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID, uint groupIndex : SV_GroupIndex)
{
    if (groupIndex == 0u)
    {
        s_GroupVisibleCount = 0u;
        s_GroupBaseIndex = Capacity;
        s_GroupAllowedCount = 0u;
    }
    GroupMemoryBarrierWithGroupSync();

    const uint slot = id.x;
    bool isVisible = false;
    uint4 visible = uint4(0u, 0u, 0u, 0u);
    uint localOffset = 0u;

    if (slot < Slots)
    {
        // Check lightweight visibility metadata before touching the large GPUInstanceData record.
        visible = gVisibility[slot];
        if (visible.w == 1u && visible.y < MeshCount)
        {
            // bit 2 は対応する静的な不透明インスタンスでのみ設定する。
            const uint flags = gInstances[slot].Flags;
            if ((flags & 5u) == 5u)
            {
                const uint4 mesh = gGeometry[visible.y];
                if (mesh.w != 0u && mesh.y != 0u)
                {
                    isVisible = true;
                    InterlockedAdd(s_GroupVisibleCount, 1u, localOffset);
                }
            }
        }
    }

    GroupMemoryBarrierWithGroupSync();

    // Reserve one contiguous range per threadgroup so global CAS contention drops by up to 64x
    // while keeping gCount[0] strictly clamped to Capacity.
    if (groupIndex == 0u && s_GroupVisibleCount > 0u)
    {
        uint current = gCount.Load(0u);
        uint baseIndex = Capacity;
        uint reserved = 0u;
        for (;;)
        {
            if (current >= Capacity)
            {
                baseIndex = Capacity;
                reserved = 0u;
                break;
            }
            const uint remaining = Capacity - current;
            const uint attempt = min(s_GroupVisibleCount, remaining);
            uint observed = 0u;
            gCount.InterlockedCompareExchange(0u, current, current + attempt, observed);
            if (observed == current)
            {
                baseIndex = current;
                reserved = attempt;
                break;
            }
            current = observed;
        }
        s_GroupBaseIndex = baseIndex;
        s_GroupAllowedCount = reserved;
        if (reserved < s_GroupVisibleCount)
        {
            uint unused;
            gCount.InterlockedAdd(4u, s_GroupVisibleCount - reserved, unused);
        }
    }

    GroupMemoryBarrierWithGroupSync();

    if (isVisible && localOffset < s_GroupAllowedCount)
    {
        gVisible[s_GroupBaseIndex + localOffset] = visible;
    }
}

