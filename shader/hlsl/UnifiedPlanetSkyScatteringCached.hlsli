#ifndef UNIFIED_PLANET_SKY_SCATTERING_CACHED_HLSLI
#define UNIFIED_PLANET_SKY_SCATTERING_CACHED_HLSLI

#include "UnifiedPlanetSkyScattering.hlsli"
#include "UnifiedPlanetSunLut.hlsli"

static const uint UnifiedPlanetSkyMaxExactFallbacks = 4u;
static const uint UnifiedPlanetSkyFallbackLimit = 12u;

struct UnifiedPlanetSkyCachedResult
{
    UnifiedPlanetSkyScatteringResult Sky;
    // Cache hits, scalar ozone evaluations, exact fallback rays, vacuum
    // solar rays. Diagnostic only on failure; Sky is not consumable then.
    // Sky.Statistics.y counts full solar density evaluations, not the O3 work.
    uint4 CacheStatistics;
};

struct UnifiedPlanetSkyCachedState
{
    UnifiedPlanetSkyState View;
    uint4 CacheStatistics;
    bool PublicationChecked;
};

uint UnifiedPlanetSkyCheckPublication(UnifiedPlanetSunLutKey key, StructuredBuffer<float4> table,
                                      ByteAddressBuffer metadata)
{
    uint bytes;
    metadata.GetDimensions(bytes);
    if (bytes < PlanetSunMetadataBytes)
        return UnifiedPlanetSunLutNotReady;
    uint count, stride;
    table.GetDimensions(count,stride);
    return UnifiedPlanetSunLutPublicationStatus(key,metadata.Load4(PlanetSunGeometryHeader),
        metadata.Load4(PlanetSunLayoutHeader),metadata.Load4(PlanetSunStatusHeader),count,stride);
}

uint UnifiedPlanetSkyCachedSolar(UnifiedPlanetAtmosphereFrame frame, float height, float mu,
                                 UnifiedPlanetSkyScatteringParameters p, UnifiedPlanetSunLutKey key,
                                 StructuredBuffer<float4> table, ByteAddressBuffer metadata,
                                 inout UnifiedPlanetSkyCachedState state, out float3 transmittance)
{
    transmittance = 0.0f;
    UnifiedPlanetAtmosphereOpticalRay ray;
    const uint visibility = UnifiedPlanetSunLutVisibleRay(key,height,mu,ray);
    if (visibility == UnifiedAtmosphereGroundBlocked)
    {
        ++state.View.Statistics.z;
        ++state.View.Statistics.w;
        return UnifiedAtmosphereOk;
    }
    if (visibility == UnifiedAtmosphereMiss || (visibility == UnifiedAtmosphereOk && ray.LengthMetres == 0.0f))
    {
        ++state.View.Statistics.z;
        ++state.CacheStatistics.w;
        transmittance = 1.0f;
        return UnifiedAtmosphereOk;
    }
    if (visibility != UnifiedAtmosphereOk)
        return visibility; // An uncertain planet limb is neither lit nor vacuum.

    // Lazy: fully occulted or unlit rays need not read cache metadata at all.
    // Once proved, the host's immutable-published-SRV contract covers the
    // remaining solar rays for this view.
    if (!state.PublicationChecked)
    {
        const uint status = UnifiedPlanetSkyCheckPublication(key,table,metadata);
        if (status != UnifiedAtmosphereOk)
            return status;
        state.PublicationChecked = true;
    }

    const UnifiedPlanetSunLutResult sample = UnifiedPlanetSunLutReadVisibleColumn(table,key,height,ray);
    state.CacheStatistics.y += sample.OzoneEvaluations;
    if (sample.Status == UnifiedPlanetSunLutInvalidTap || sample.Status == UnifiedPlanetSunLutNeedsDirectOzone)
    {
        if (state.CacheStatistics.z == UnifiedPlanetSkyMaxExactFallbacks)
            return UnifiedPlanetSkyFallbackLimit;
        ++state.CacheStatistics.z;
        // Do not guess a transparent column. The exact same bounded solver
        // used by the direct reference rechecks the certified visible ray.
        return UnifiedPlanetSkySolar(frame,height,mu,p,state.View.Statistics,transmittance);
    }
    if (sample.Status != UnifiedAtmosphereOk)
        return sample.Status;
    ++state.View.Statistics.z;
    ++state.CacheStatistics.x;
    float3 scatter, absorb;
    UnifiedPlanetAtmosphereOpticalSplit(p.Medium,sample.Columns.xyz,scatter,absorb);
    transmittance = exp(-scatter-absorb);
    return UnifiedAtmosphereOk;
}

uint UnifiedPlanetSkyCachedAccumulate(UnifiedPlanetAtmosphereFrame frame, UnifiedPlanetAtmosphereOpticalRay ray,
                                      UnifiedPlanetSkyLightFrame light, UnifiedPlanetSkyScatteringParameters p,
                                      UnifiedPlanetSunLutKey key, StructuredBuffer<float4> table,
                                      ByteAddressBuffer metadata, float2 segment,
                                      inout UnifiedPlanetSkyCachedState state)
{
    UnifiedPlanetSkyViewSample sample;
    if (!UnifiedPlanetSkyReadViewSample(frame,ray,p,segment.x,segment.y,sample))
        return UnifiedAtmospherePrecisionLoss;
    ++state.View.Statistics.x;
    if (sample.NeedsSolar)
    {
        const float solarMu = UnifiedPlanetSkySampleSolarMu(frame,light,segment.x,sample.Height);
        float3 solarTransmittance;
        const uint status = UnifiedPlanetSkyCachedSolar(frame,sample.Height,solarMu,p,key,table,metadata,state,
                                                        solarTransmittance);
        if (status != UnifiedAtmosphereOk)
            return status;
        UnifiedPlanetSkyBlendSolar(light,p,sample,segment.y,solarTransmittance,state.View);
    }
    state.View.Depth += sample.Tau;
    return UnifiedAtmosphereOk;
}

uint UnifiedPlanetSkyCachedLeg(UnifiedPlanetAtmosphereFrame frame, UnifiedPlanetAtmosphereOpticalRay ray,
                               UnifiedPlanetSkyLightFrame light, UnifiedPlanetSkyScatteringParameters p,
                               UnifiedPlanetSunLutKey key, StructuredBuffer<float4> table, ByteAddressBuffer metadata,
                               float lowest, float length, bool front, uint samples,
                               inout UnifiedPlanetSkyCachedState state)
{
    if (length <= 0.0f)
        return UnifiedAtmosphereOk;
    const uint bins = (samples+1u)/2u;
    const float inv = rcp(float(bins));
    [loop]
    for (uint bin=0u; bin<bins; ++bin)
    {
        float2 first, second;
        UnifiedPlanetSkyLegBin(lowest,length,front,samples,bin,bins,inv,first,second);
        if (first.y == 0.0f)
            continue;
        uint status = UnifiedPlanetSkyCachedAccumulate(frame,ray,light,p,key,table,metadata,first,state);
        if (status != UnifiedAtmosphereOk)
            return status;
        if (second.y != 0.0f)
        {
            status = UnifiedPlanetSkyCachedAccumulate(frame,ray,light,p,key,table,metadata,second,state);
            if (status != UnifiedAtmosphereOk)
                return status;
        }
    }
    return UnifiedAtmosphereOk;
}

// Explicit opt-in single-scattering reference; the existing direct and legacy
// sky entry points need no new descriptors. Bind only read-only table/metadata
// SRVs from the same published epoch, immutable and visible to this invocation.
// The cached variant requires the same physical frame and Earth V1 density
// profile. Optical coefficients, sun direction and irradiance need not match
// the builder. No partial sky is consumable if a needed column cannot be trusted.
UnifiedPlanetSkyCachedResult UnifiedPlanetSkySingleScatterCached(UnifiedPlanetAtmosphereFrame frame,
    float3 worldView, float3 worldSun, float maximumWorldDistance, UnifiedPlanetSkyScatteringParameters p,
    UnifiedPlanetSunLutKey key, StructuredBuffer<float4> table, ByteAddressBuffer metadata)
{
    UnifiedPlanetAtmosphereOpticalRay ray;
    UnifiedPlanetSkyLightFrame light;
    uint status = UnifiedPlanetSkyPrepare(frame,worldView,worldSun,maximumWorldDistance,p,ray,light);
    UnifiedPlanetSkyCachedState state = (UnifiedPlanetSkyCachedState)0;
    if (status == UnifiedAtmosphereOk && !UnifiedPlanetSunLutValidKey(key))
        status = UnifiedAtmosphereInvalidInput;
    if (status == UnifiedAtmosphereOk &&
        (asuint(key.Radius) != asuint(frame.GroundRadiusMetres) || asuint(key.Thickness) != asuint(frame.ThicknessMetres)))
        status = UnifiedPlanetSunLutKeyMismatch;
    if (status == UnifiedAtmosphereOk)
    {
        float lowest, backLength;
        uint frontSamples;
        UnifiedPlanetSkySplitView(ray,p.Budget.x,lowest,backLength,frontSamples);
        status = UnifiedPlanetSkyCachedLeg(frame,ray,light,p,key,table,metadata,lowest,lowest,true,frontSamples,state);
        if (status == UnifiedAtmosphereOk)
            status = UnifiedPlanetSkyCachedLeg(frame,ray,light,p,key,table,metadata,lowest,backLength,false,
                                               p.Budget.x-frontSamples,state);
    }
    UnifiedPlanetSkyCachedResult result;
    result.Sky = UnifiedPlanetSkyFinish(ray,state.View,status);
    result.CacheStatistics = state.CacheStatistics;
    return result;
}
#endif
