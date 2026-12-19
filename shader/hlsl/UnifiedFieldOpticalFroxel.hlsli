#ifndef UNIFIED_FIELD_OPTICAL_FROXEL_HLSLI
#define UNIFIED_FIELD_OPTICAL_FROXEL_HLSLI

#include "UnifiedFieldOpticalTexture.hlsli"
#include "UnifiedFieldVolume.hlsli"

struct UnifiedOpticalFroxelState
{
    float3 radiance; // Output is already premultiplied by camera-side transmittance.
    float opticalDepth;
    float residual;
};

UnifiedOpticalFroxelState UnifiedOpticalFroxelBegin()
{
    return (UnifiedOpticalFroxelState)0;
}

// Unified rgba convention matches legacy FogIntegrate inputs: RGB is the
// source per metre, A extinction per metre. Legacy may include signed HDR
// contributions from other passes; a baked authored source is nonnegative.
// Call from nearest to farthest and split non-overlapping media into distinct
// segments, not into independent screen-space alpha layers.
bool UnifiedOpticalFroxelAppend(inout UnifiedOpticalFroxelState state, float4 legacy, float4 authored,
                                float distanceMetres, bool authoredEnabled)
{
    if (!UnifiedFieldVolumeFinite(distanceMetres) || distanceMetres < 0 ||
        !UnifiedOpticalFinite(legacy.rgb) || !UnifiedFieldVolumeFinite(legacy.a) || legacy.a < 0)
        return false;
    float4 medium = legacy;
    [branch] if (authoredEnabled)
    {
        if (!UnifiedOpticalFinite(authored.rgb) || !UnifiedFieldVolumeFinite(authored.a) || any(authored < 0))
            return false;
        medium = UnifiedOpticalAddToFroxel(legacy, authored);
    }
    if (distanceMetres == 0 || !any(medium))
        return true;
    const float tau = medium.a * distanceMetres;
    if (!UnifiedFieldVolumeFinite(tau))
        return false;

    // No minimum extinction: true vacuum is identity and a purely emissive
    // homogeneous interval integrates j·ds with exactly unit transmittance.
    const float effectiveLength = UnifiedFieldVolumeIntegratedLength(distanceMetres, medium.a, tau);
    const float3 source = medium.rgb * effectiveLength;
    const float3 radiance = state.radiance + float3(
        UnifiedFieldVolumeThroughput(source.r, state.opticalDepth),
        UnifiedFieldVolumeThroughput(source.g, state.opticalDepth),
        UnifiedFieldVolumeThroughput(source.b, state.opticalDepth));
    precise float corrected = tau - state.residual;
    precise float nextDepth = state.opticalDepth + corrected;
    precise float residual = (nextDepth - state.opticalDepth) - corrected;
    if (!UnifiedOpticalFinite(radiance) || !UnifiedFieldVolumeFinite(nextDepth))
        return false;

    state.radiance = radiance;
    state.opticalDepth = nextDepth;
    state.residual = residual;
    return true;
}

// L and T in linear space, suitable for an independent preview texture.
// Display later as background*T + L; do not multiply L by (1-T) again.
float4 UnifiedOpticalFroxelFinish(UnifiedOpticalFroxelState state)
{
    return float4(state.radiance, exp(-state.opticalDepth));
}

#endif
