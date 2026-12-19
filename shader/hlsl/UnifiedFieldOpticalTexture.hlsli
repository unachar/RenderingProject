#ifndef UNIFIED_FIELD_OPTICAL_TEXTURE_HLSLI
#define UNIFIED_FIELD_OPTICAL_TEXTURE_HLSLI

// Authored emission/extinction only. XYZ = RGB radiance/metre,
// W = extinction/metre. Not mass density, albedo, or a scene renderer.
// The CPU baker (fieldopticaltexture.h) supplies finite nonnegative RGBA16F
// with all-zero outer nodes, stored x fastest.
bool UnifiedOpticalFinite(float3 x)
{
    return all((asuint(x) & 0x7f800000u) != 0x7f800000u);
}

bool UnifiedOpticalCoordinates(float3 localMetres, float3 lowerMetres, float3 upperMetres, uint3 shape,
                               out float3 node, out float3 textureUv)
{
    node = 0;
    textureUv = 0;
    if (any(shape < 2u) || any(shape > 64u) || !UnifiedOpticalFinite(localMetres) ||
        !UnifiedOpticalFinite(lowerMetres) || !UnifiedOpticalFinite(upperMetres) ||
        any(localMetres < lowerMetres) || any(localMetres > upperMetres))
        return false;
    const float3 span = upperMetres - lowerMetres;
    if (!UnifiedOpticalFinite(span) || any(span < 1e-5f))
        return false;
    node = saturate((localMetres - lowerMetres) / span) * float3(shape - 1u);
    textureUv = (node + 0.5f) / float3(shape);
    return true;
}

// The supplied sampler must be linear clamp, and the outer texels must be
// zero. Explicit metre clip precedes sampling; texture CLAMP cannot leak the
// medium outside its support. Explicit face zeros avoid a rounded UV mixing
// an interior texel at an exact boundary. Disabled/unbound hosts skip this call.
float4 UnifiedOpticalSampleTexture(Texture3D<float4> field, SamplerState linearClamp, float3 localMetres,
                                   float3 lowerMetres, float3 upperMetres, uint3 shape)
{
    float3 node, uv;
    if (!UnifiedOpticalCoordinates(localMetres, lowerMetres, upperMetres, shape, node, uv) ||
        any(localMetres <= lowerMetres) || any(localMetres >= upperMetres))
        return 0;
    uint3 stored;
    field.GetDimensions(stored.x, stored.y, stored.z);
    if (any(stored != shape))
        return 0;
    return field.SampleLevel(linearClamp, uv, 0);
}

uint UnifiedOpticalIndex(uint3 cell, uint3 shape)
{
    return (cell.z * shape.y + cell.y) * shape.x + cell.x;
}

float4 UnifiedOpticalDecode(uint2 words)
{
    return float4(f16tof32(words.x & 65535u), f16tof32(words.x >> 16u),
                  f16tof32(words.y & 65535u), f16tof32(words.y >> 16u));
}

// Explicit trilinear reference for a packed uint2 structured buffer. The
// in-memory 8-byte texel has the same words as the native RGBA16F upload.
float4 UnifiedOpticalSamplePacked(StructuredBuffer<uint2> field, float3 localMetres,
                                  float3 lowerMetres, float3 upperMetres, uint3 shape)
{
    float3 node, uv;
    if (!UnifiedOpticalCoordinates(localMetres, lowerMetres, upperMetres, shape, node, uv) ||
        any(localMetres <= lowerMetres) || any(localMetres >= upperMetres))
        return 0;
    uint elements, stride;
    field.GetDimensions(elements, stride);
    if (stride != 8u || elements < shape.x * shape.y * shape.z)
        return 0;
    const uint3 lo = uint3(node);
    const uint3 hi = min(lo + 1u, shape - 1u);
    const float3 f = node - float3(lo);
    const float4 a000 = UnifiedOpticalDecode(field[UnifiedOpticalIndex(uint3(lo.x,lo.y,lo.z), shape)]);
    const float4 a100 = UnifiedOpticalDecode(field[UnifiedOpticalIndex(uint3(hi.x,lo.y,lo.z), shape)]);
    const float4 a010 = UnifiedOpticalDecode(field[UnifiedOpticalIndex(uint3(lo.x,hi.y,lo.z), shape)]);
    const float4 a110 = UnifiedOpticalDecode(field[UnifiedOpticalIndex(uint3(hi.x,hi.y,lo.z), shape)]);
    const float4 a001 = UnifiedOpticalDecode(field[UnifiedOpticalIndex(uint3(lo.x,lo.y,hi.z), shape)]);
    const float4 a101 = UnifiedOpticalDecode(field[UnifiedOpticalIndex(uint3(hi.x,lo.y,hi.z), shape)]);
    const float4 a011 = UnifiedOpticalDecode(field[UnifiedOpticalIndex(uint3(lo.x,hi.y,hi.z), shape)]);
    const float4 a111 = UnifiedOpticalDecode(field[UnifiedOpticalIndex(uint3(hi.x,hi.y,hi.z), shape)]);
    const float4 low = lerp(lerp(a000, a100, f.x), lerp(a010, a110, f.x), f.y);
    const float4 high = lerp(lerp(a001, a101, f.x), lerp(a011, a111, f.x), f.y);
    return lerp(low, high, f.z);
}

// Both inputs are per metre. Existing froxel RGB can contain scattering
// (including fog and condensate); this adds independent authored emission
// and extinction, not another light or a multiplication by extinction.
float4 UnifiedOpticalAddToFroxel(float4 existingMedium, float4 authoredMedium)
{
    return existingMedium + authoredMedium;
}
#endif
