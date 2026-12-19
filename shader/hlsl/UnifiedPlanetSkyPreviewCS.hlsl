#ifndef UNIFIED_PLANET_SKY_PREVIEW_CS_HLSL
#define UNIFIED_PLANET_SKY_PREVIEW_CS_HLSL

#include "UnifiedPlanetSkyScatteringCached.hlsli"

// Standalone perspective image, not a GBuffer/lighting pass. Bind Frame from
// PlanetPreviewGeometry::BuildOpticalFrame for that viewport's actual camera.
// Directions use the same world axes as Frame.Up; the clip limit is in scene
// units and applies to all rays (no scene depth input). There are no temporal
// state, camera matrices, previous view, stars, sun disc, or material light.
cbuffer PlanetSkyPreviewConstants : register(b0)
{
    UnifiedPlanetAtmosphereFrame PlanetSkyPreviewFrame;
    UnifiedPlanetSkyScatteringParameters PlanetSkyPreviewMedium;
    UnifiedPlanetSunLutKey PlanetSkyPreviewTableKey;
    float4 PlanetSkyPreviewForwardMaxDistance;
    float4 PlanetSkyPreviewRightTanHalfFovX;
    float4 PlanetSkyPreviewUpTanHalfFovY;
    float4 PlanetSkyPreviewSunDirection;
    uint4 PlanetSkyPreviewSizeAndMode; // X/Y pixels, 0 direct or 1 cached, zero
};

struct UnifiedPlanetSkyPreviewPixel
{
    // Separate RGB terms; compose only valid results in linear space. A
    // ground hit prevents using celestial background behind the surface but
    // leaves T available to attenuate supplied ground radiance.
    float4 Radiance;
    float4 Transmittance;
    uint4 State; // status, ground hit, view evals, full solar evals
    uint4 CacheStatistics;
};

StructuredBuffer<float4> PlanetSkyPreviewSunTable : register(t0);
ByteAddressBuffer PlanetSkyPreviewSunMetadata : register(t1);
RWStructuredBuffer<UnifiedPlanetSkyPreviewPixel> PlanetSkyPreviewPixels : register(u0);

static const uint UnifiedPlanetSkyPreviewMaxSide = 512u;
static const uint UnifiedPlanetSkyPreviewTile = 8u;

bool UnifiedPlanetSkyPreviewCameraValid()
{
    const float4 forward = PlanetSkyPreviewForwardMaxDistance;
    const float4 right = PlanetSkyPreviewRightTanHalfFovX;
    const float4 up = PlanetSkyPreviewUpTanHalfFovY;
    if (any((asuint(forward)&0x7f800000u)==0x7f800000u) ||
        any((asuint(right)&0x7f800000u)==0x7f800000u) ||
        any((asuint(up)&0x7f800000u)==0x7f800000u) ||
        !(forward.w > 0.0f) || !(right.w > 0.0f && right.w <= 4.0f) || !(up.w > 0.0f && up.w <= 4.0f) ||
        PlanetSkyPreviewSizeAndMode.z > 1u || PlanetSkyPreviewSizeAndMode.w != 0u)
        return false;

    const float3 lens = float3(dot(forward.xyz,forward.xyz),dot(right.xyz,right.xyz),dot(up.xyz,up.xyz));
    const float3 offDiagonal = float3(dot(forward.xyz,right.xyz),dot(forward.xyz,up.xyz),dot(right.xyz,up.xyz));
    return all(abs(lens-1.0f) <= .002f) && all(abs(offDiagonal) <= .002f) &&
           dot(cross(right.xyz,up.xyz),forward.xyz) >= .998f;
}

// Dispatch (ceil(W/8)*ceil(H/8),1,1) once, and barrier before use. The output
// is a nonaliased X-fast row-major buffer of at least W*H 64-byte elements.
// No writes on bad extent/short descriptor. The caller must not display an
// incomplete dispatch. A valid-size pixel with an invalid camera has an
// explicit invalid status, never an implicit successful black image.
[numthreads(8,8,1)]
void DispatchPlanetSkyPreview(uint3 group : SV_GroupID, uint3 lane : SV_GroupThreadID)
{
    const uint2 extent = PlanetSkyPreviewSizeAndMode.xy;
    if (any(group.yz != 0u) || any(extent == 0u) || any(extent > UnifiedPlanetSkyPreviewMaxSide))
        return;
    uint count, stride;
    PlanetSkyPreviewPixels.GetDimensions(count,stride);
    if (stride != 64u || count < extent.x*extent.y)
        return;

    const uint2 tiles = (extent+UnifiedPlanetSkyPreviewTile-1u)/UnifiedPlanetSkyPreviewTile;
    if (group.x >= tiles.x*tiles.y)
        return;
    const uint2 pixel = uint2(group.x%tiles.x,group.x/tiles.x)*UnifiedPlanetSkyPreviewTile+lane.xy;
    if (any(pixel >= extent))
        return;

    UnifiedPlanetSkyPreviewPixel value = (UnifiedPlanetSkyPreviewPixel)0;
    UnifiedPlanetSkyScatteringResult sky;
    if (!UnifiedPlanetSkyPreviewCameraValid())
        sky = UnifiedPlanetSkyIdentity(UnifiedAtmosphereInvalidInput);
    else
    {
        const float2 screen = ((float2(pixel)+.5f)/float2(extent))*float2(2.0f,-2.0f)+float2(-1.0f,1.0f);
        const float3 view = PlanetSkyPreviewForwardMaxDistance.xyz +
            (screen.x*PlanetSkyPreviewRightTanHalfFovX.w)*PlanetSkyPreviewRightTanHalfFovX.xyz +
            (screen.y*PlanetSkyPreviewUpTanHalfFovY.w)*PlanetSkyPreviewUpTanHalfFovY.xyz;
        if (PlanetSkyPreviewSizeAndMode.z == 0u)
            sky = UnifiedPlanetSkySingleScatter(PlanetSkyPreviewFrame,view,PlanetSkyPreviewSunDirection.xyz,
                PlanetSkyPreviewForwardMaxDistance.w,PlanetSkyPreviewMedium);
        else
        {
            const UnifiedPlanetSkyCachedResult result = UnifiedPlanetSkySingleScatterCached(PlanetSkyPreviewFrame,
                view,PlanetSkyPreviewSunDirection.xyz,PlanetSkyPreviewForwardMaxDistance.w,
                PlanetSkyPreviewMedium,PlanetSkyPreviewTableKey,PlanetSkyPreviewSunTable,PlanetSkyPreviewSunMetadata);
            sky = result.Sky;
            value.CacheStatistics = result.CacheStatistics;
        }
    }
    value.Radiance = sky.Radiance;
    value.Transmittance = sky.Transmittance;
    value.State = uint4(sky.Status,sky.GroundHit,sky.Statistics.x,sky.Statistics.y);
    PlanetSkyPreviewPixels[pixel.y*extent.x+pixel.x] = value;
}
#endif
