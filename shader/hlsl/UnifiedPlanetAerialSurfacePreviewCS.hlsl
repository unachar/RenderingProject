#ifndef UNIFIED_PLANET_AERIAL_SURFACE_PREVIEW_CS_HLSL
#define UNIFIED_PLANET_AERIAL_SURFACE_PREVIEW_CS_HLSL

#include "UnifiedPlanetSkyScatteringCached.hlsli"

// Standalone, 1-sample perspective consumer of the same reverse-Z convention
// as SceneDepth::InfiniteReverseZPerspectiveLH (near/viewZ, clear zero).
// Bind the current perspective camera's orthonormal world basis and frame
// from PlanetPreviewGeometry; depth/radiance/extent/jitter must be from the
// same camera and pixel. No ortho/MSAA, normal/terrain lighting, fog layering,
// HDR postprocessing, native depth textures or engine render pass changes.
cbuffer PlanetAerialPreviewConstants : register(b0)
{
    UnifiedPlanetAtmosphereFrame PlanetAerialFrame;
    UnifiedPlanetSkyScatteringParameters PlanetAerialMedium;
    UnifiedPlanetSunLutKey PlanetAerialTableKey;
    float4 PlanetAerialForwardMaxDistance;
    float4 PlanetAerialRightTanHalfFovX;
    float4 PlanetAerialUpTanHalfFovY;
    float4 PlanetAerialSunDirection;
    uint4 PlanetAerialSizeAndMode; // X/Y pixels, 0 direct or 1 cached, zero
    float4 PlanetAerialDepthProjection; // near in scene units, NDC jitter XY, zero
};

static const uint UnifiedPlanetAerialNoReceiver = 0u;
static const uint UnifiedPlanetAerialSkyReceiver = 1u;
static const uint UnifiedPlanetAerialSurfaceReceiver = 2u;
static const uint UnifiedPlanetAerialDatumReceiver = 3u;

struct UnifiedPlanetAerialPixel
{
    float4 Radiance;
    float4 Transmittance;
    float4 Color; // Once-composed scene linear, w=0 on refused pixels.
    float2 IntervalMetres;
    uint Status; // Optical status: Miss can be a valid vacuum receiver.
    uint Receiver;
};

StructuredBuffer<float4> PlanetAerialSunTable : register(t0);
ByteAddressBuffer PlanetAerialSunMetadata : register(t1);
// XYZ = un-fogged scene-linear radiance, W = winning opaque depth. If clear,
// XYZ is the un-fogged celestial/background radiance. Never pass a color
// already modified by AtmosphereGBufferPS, legacy sky, height fog or froxels.
StructuredBuffer<float4> PlanetAerialOpaque : register(t2);
RWStructuredBuffer<UnifiedPlanetAerialPixel> PlanetAerialPixels : register(u0);

bool UnifiedPlanetAerialFinite4(float4 x)
{
    return all((asuint(x)&0x7f800000u)!=0x7f800000u);
}

bool UnifiedPlanetAerialCameraValid()
{
    const float4 forward = PlanetAerialForwardMaxDistance;
    const float4 right = PlanetAerialRightTanHalfFovX;
    const float4 up = PlanetAerialUpTanHalfFovY;
    const float4 depth = PlanetAerialDepthProjection;
    if (!UnifiedPlanetAerialFinite4(forward) || !UnifiedPlanetAerialFinite4(right) ||
        !UnifiedPlanetAerialFinite4(up) || !UnifiedPlanetAerialFinite4(depth) ||
        !(forward.w > 0.0f) || !(right.w > 0.0f && right.w <= 4.0f) || !(up.w > 0.0f && up.w <= 4.0f) ||
        (asuint(depth.x) < 0x00800000u || !(depth.x > 0.0f && depth.x <= forward.w)) || any(abs(depth.yz) > .25f) || depth.w != 0.0f ||
        PlanetAerialSizeAndMode.z > 1u || PlanetAerialSizeAndMode.w != 0u)
        return false;
    const float3 lens = float3(dot(forward.xyz,forward.xyz),dot(right.xyz,right.xyz),dot(up.xyz,up.xyz));
    const float3 offDiagonal = float3(dot(forward.xyz,right.xyz),dot(forward.xyz,up.xyz),dot(right.xyz,up.xyz));
    return all(abs(lens-1.0f) <= .002f) && all(abs(offDiagonal) <= .002f) &&
           dot(cross(right.xyz,up.xyz),forward.xyz) >= .998f;
}

UnifiedPlanetAerialPixel UnifiedPlanetAerialResolve(uint2 pixel, uint2 extent, float4 input)
{
    UnifiedPlanetAerialPixel result = (UnifiedPlanetAerialPixel)0;
    result.Status = UnifiedAtmosphereInvalidInput;
    result.Transmittance = 1.0f;
    if (!UnifiedPlanetAerialCameraValid() || !UnifiedPlanetAerialFinite4(input) ||
        any(input.rgb < 0.0f) || any(input.rgb > 1e6f))
        return result;

    const float2 screen = ((float2(pixel)+.5f)/float2(extent))*float2(2.0f,-2.0f) +
                          float2(-1.0f,1.0f) - PlanetAerialDepthProjection.yz;
    const float3 worldRay = PlanetAerialForwardMaxDistance.xyz +
        (screen.x*PlanetAerialRightTanHalfFovX.w)*PlanetAerialRightTanHalfFovX.xyz +
        (screen.y*PlanetAerialUpTanHalfFovY.w)*PlanetAerialUpTanHalfFovY.xyz;
    float3 direction;
    if (!UnifiedAtmosphereNormalize(worldRay,direction))
        return result;

    const uint depthBits = asuint(input.w);
    // Only the actual (signed) zero encoding is clear. A subnormal positive
    // depth must not become background on targets that flush floats to zero.
    const bool clear = (depthBits&0x7fffffffu) == 0u;
    float limit = PlanetAerialForwardMaxDistance.w;
    if (!clear)
    {
        if (depthBits < 0x00800000u || depthBits > 0x3f800000u)
            return result;
        const float alignment = dot(direction,PlanetAerialForwardMaxDistance.xyz);
        if (!(alignment > 0.0f))
            return result;
        precise float viewZ = PlanetAerialDepthProjection.x/input.w;
        precise float distance = viewZ/alignment;
        // Do not fade an out-of-budget surface as though it were clear sky
        // or truncate its aerial perspective to the authored sky limit.
        if (!UnifiedAtmosphereFinite(distance) || !(distance > 0.0f && distance <= limit))
            return result;
        limit = distance;
    }

    UnifiedPlanetSkyScatteringResult sky;
    if (PlanetAerialSizeAndMode.z == 0u)
        sky = UnifiedPlanetSkySingleScatter(PlanetAerialFrame,worldRay,PlanetAerialSunDirection.xyz,limit,PlanetAerialMedium);
    else
    {
        const UnifiedPlanetSkyCachedResult cached = UnifiedPlanetSkySingleScatterCached(PlanetAerialFrame,worldRay,
            PlanetAerialSunDirection.xyz,limit,PlanetAerialMedium,PlanetAerialTableKey,
            PlanetAerialSunTable,PlanetAerialSunMetadata);
        sky = cached.Sky;
    }
    result.Status = sky.Status;
    if (sky.Status != UnifiedAtmosphereOk && sky.Status != UnifiedAtmosphereMiss && sky.Status != UnifiedAtmosphereGroundBlocked)
        return result;

    result.Radiance = sky.Radiance;
    result.Transmittance = sky.Transmittance;
    result.IntervalMetres = sky.IntervalMetres;
    // For this preview only, the spherical optical datum is an opaque black
    // receiver. It wins a tie and hides both a behind-datum surface and sky.
    // Below-sea terrain/geometry is deliberately NOT represented by this
    // policy. In a future terrain renderer the host must define the receiver.
    result.Receiver = sky.GroundHit != 0u ? UnifiedPlanetAerialDatumReceiver :
                      (clear ? UnifiedPlanetAerialSkyReceiver : UnifiedPlanetAerialSurfaceReceiver);
    const float3 receiver = sky.GroundHit != 0u ? 0.0f : input.rgb;
    result.Color = float4(sky.Radiance.rgb + sky.Transmittance.rgb*receiver,1.0f);
    return result;
}

// Dispatch (ceil(W/8)*ceil(H/8),1,1), then make output visible to the consumer.
// Input/output are nonaliasing X-fast row-major buffers. Discard any partial
// dispatch. Reject invalid extent or either short descriptor before writing.
[numthreads(8,8,1)]
void DispatchPlanetAerialSurface(uint3 group : SV_GroupID, uint3 lane : SV_GroupThreadID)
{
    const uint2 extent = PlanetAerialSizeAndMode.xy;
    if (any(group.yz != 0u) || any(extent == 0u) || any(extent > 512u))
        return;
    uint inCount,inStride,outCount,outStride;
    PlanetAerialOpaque.GetDimensions(inCount,inStride);
    PlanetAerialPixels.GetDimensions(outCount,outStride);
    if (inStride != 16u || outStride != 64u || min(inCount,outCount) < extent.x*extent.y)
        return;
    const uint2 tiles = (extent+7u)/8u;
    if (group.x >= tiles.x*tiles.y)
        return;
    const uint2 pixel = uint2(group.x%tiles.x,group.x/tiles.x)*8u+lane.xy;
    if (any(pixel >= extent))
        return;
    const uint i = pixel.y*extent.x+pixel.x;
    PlanetAerialPixels[i] = UnifiedPlanetAerialResolve(pixel,extent,PlanetAerialOpaque[i]);
}
#endif
