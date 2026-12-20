#ifndef UNIFIED_FIELD_OPTICAL_EMPTY_MASK_HLSLI
#define UNIFIED_FIELD_OPTICAL_EMPTY_MASK_HLSLI

// Only for an immutable, exact 32-node authored optical field and its
// associated 512-bit certificate. LOD0 linear-clamp sampling only. All words
// zero and/or disabled metadata means use the ordinary dense sampler.
bool UnifiedOpticalProvedVacuum(float3 node, uint3 shape, bool enabled,
                                uint4 mask0, uint4 mask1, uint4 mask2, uint4 mask3)
{
    if (!enabled || any(shape != 32u) || any((asuint(node) & 0x7f800000u) == 0x7f800000u) ||
        !all(node >= 0.f) || !all(node <= 31.f))
        return false;
    const uint3 brick = uint3(node) >> 2u;
    const uint bit = (brick.z * 8u + brick.y) * 8u + brick.x;
    const uint word = bit >> 5u;
    // Explicit constant selection: no dynamic cbuffer array indexing.
    const uint4 row = word < 8u ? (word < 4u ? mask0 : mask1) : (word < 12u ? mask2 : mask3);
    const uint component = word & 3u;
    const uint flags = component < 2u ? (component == 0u ? row.x : row.y) : (component == 2u ? row.z : row.w);
    return (flags & (1u << (bit & 31u))) != 0;
}

#endif
