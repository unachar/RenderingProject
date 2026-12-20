#ifndef UNIFIED_PLANET_SKY_SCATTERING_HLSLI
#define UNIFIED_PLANET_SKY_SCATTERING_HLSLI

#include "UnifiedPlanetAtmosphereOptics.hlsli"
#include "UnifiedFieldVolume.hlsli"

// Point-sun single-scattering reference. Requires a planet frame for the
// actual ray origin (one shared origin only for a perspective camera).
// No existing sky paths, descriptors, LUTs, surfaces or tonemapping are used.
// The irradiance is TOA (not the already atmosphere-tinted ground light).
// Volume phase redistributes that direct light. No Lambertian surface
// reflection, ambient approximation, multiple scattering, stars or sun disc.
static const uint UnifiedPlanetSkyMaxViewSamples = 32u;
static const uint UnifiedPlanetSkyMaxSunSamplesPerLeg = 16u;

struct UnifiedPlanetSkyScatteringParameters
{
    UnifiedPlanetAtmosphereOpticalCoefficients Medium;
    float4 SunIrradianceAndG; // linear RGB directional irradiance; Mie g
    uint4 Budget; // total view samples, solar samples per leg, reserved, reserved
};

struct UnifiedPlanetSkyScatteringResult
{
    float4 Radiance;      // RGB in-scattered light before tone mapping; w = 0
    float4 Transmittance; // RGB surface/background throughput; w = 1
    float2 IntervalMetres;
    uint Status;
    uint GroundHit;       // Do not show celestial background through the planet.
    uint4 Statistics;     // view density evaluations, solar density evaluations, solar rays, ground-blocked rays
};

struct UnifiedPlanetSkyState
{
    float3 Depth;
    float3 Radiance;
    uint4 Statistics;
};

struct UnifiedPlanetSkyLightFrame
{
    float AnchorDotSun; // radial anchor position projected onto sun, in metres
    float ViewDotSun;
    float RayleighPhase;
    float MiePhase;
};

UnifiedPlanetSkyScatteringResult UnifiedPlanetSkyIdentity(uint status)
{
    UnifiedPlanetSkyScatteringResult result = (UnifiedPlanetSkyScatteringResult)0;
    result.Status = status;
    result.Transmittance = 1.0f;
    result.GroundHit = status == UnifiedAtmosphereGroundBlocked ? 1u : 0u;
    return result;
}

bool UnifiedPlanetSkyValidParameters(UnifiedPlanetSkyScatteringParameters p)
{
    return UnifiedPlanetAtmosphereOpticalCoefficientsValid(p.Medium) &&
           !any((asuint(p.SunIrradianceAndG.xyz) & 0x7f800000u) == 0x7f800000u) &&
           all(p.SunIrradianceAndG.rgb >= 0.0f) && all(p.SunIrradianceAndG.rgb <= 1e6f) &&
           UnifiedAtmosphereFinite(p.SunIrradianceAndG.w) && abs(p.SunIrradianceAndG.w) <= 0.95f &&
           p.Budget.x >= 2u && p.Budget.x <= UnifiedPlanetSkyMaxViewSamples &&
           p.Budget.y >= 1u && p.Budget.y <= UnifiedPlanetSkyMaxSunSamplesPerLeg;
}

uint UnifiedPlanetSkySolar(UnifiedPlanetAtmosphereFrame frame, float height, float mu,
                           UnifiedPlanetSkyScatteringParameters p, inout uint4 stats, out float3 transmittance)
{
    transmittance = 0.0f;
    ++stats.z;
    // With spherical density only local elevation is needed. A ray caller
    // passes the sample's altitude, not the main camera's display LUT.
    frame.AltitudeMetres = height;
    frame.MetresPerWorldUnit = 1.0f;
    const float horizontal = sqrt(max((1.0f-mu)*(1.0f+mu),0.0f));
    UnifiedPlanetAtmosphereOpticalRay ray;
    const uint status = UnifiedPlanetAtmospherePrepareOpticalRay(
        frame,float3(horizontal,mu,0.0f),2.0f*(frame.GroundRadiusMetres+frame.ThicknessMetres),ray);
    if (status == UnifiedAtmosphereGroundBlocked || (status == UnifiedAtmosphereOk && ray.GroundHit != 0u))
    {
        ++stats.w;
        return UnifiedAtmosphereOk; // No direct light from an occulted sun.
    }
    if (status == UnifiedAtmosphereMiss)
    {
        // A sample on the outer boundary looking out is directly illuminated.
        transmittance = 1.0f;
        return UnifiedAtmosphereOk;
    }
    if (status != UnifiedAtmosphereOk)
        return status; // Numerical uncertainty is neither sunlight nor vacuum.

    float3 columns;
    if (!UnifiedPlanetAtmosphereRayColumns(frame,ray,p.Budget.y,columns))
        return UnifiedAtmospherePrecisionLoss;
    const float lowest = UnifiedPlanetAtmosphereClosest(ray);
    stats.y += p.Budget.y*((lowest > 0.0f ? 1u : 0u)+(ray.LengthMetres > lowest ? 1u : 0u));
    float3 scatter, absorb;
    UnifiedPlanetAtmosphereOpticalSplit(p.Medium,columns,scatter,absorb);
    transmittance = exp(-scatter-absorb);
    return UnifiedAtmosphereOk;
}

struct UnifiedPlanetSkyViewSample
{
    float3 Density;
    float3 Extinction;
    float3 Tau;
    float Height;
    bool NeedsSolar;
};

bool UnifiedPlanetSkyReadViewSample(UnifiedPlanetAtmosphereFrame frame, UnifiedPlanetAtmosphereOpticalRay ray,
                                     UnifiedPlanetSkyScatteringParameters p, float s, float ds,
                                     out UnifiedPlanetSkyViewSample sample)
{
    sample = (UnifiedPlanetSkyViewSample)0;
    if (!UnifiedPlanetAtmosphereOpticalHeight(ray.RadiusAtAnchor,ray.AnchorHeight,ray.AnchorMu,
                                               s,frame.ThicknessMetres,ray.HeightGuard,sample.Height))
        return false;
    sample.Density = AtmosphereDensityAtAltitude(sample.Height);
    float3 scattering, absorption;
    UnifiedPlanetAtmosphereOpticalSplit(p.Medium,sample.Density,scattering,absorption);
    sample.Extinction = scattering+absorption;
    sample.Tau = sample.Extinction*ds;
    sample.NeedsSolar = any(scattering > 0.0f) && any(p.SunIrradianceAndG.rgb > 0.0f);
    return true;
}

float UnifiedPlanetSkySampleSolarMu(UnifiedPlanetAtmosphereFrame frame, UnifiedPlanetSkyLightFrame light,
                                    float s, float height)
{
    precise float solarProjection = light.AnchorDotSun + s*light.ViewDotSun;
    return clamp(solarProjection/(frame.GroundRadiusMetres+height),-1.0f,1.0f);
}

void UnifiedPlanetSkyBlendSolar(UnifiedPlanetSkyLightFrame light, UnifiedPlanetSkyScatteringParameters p,
                                UnifiedPlanetSkyViewSample sample, float ds, float3 solarTransmittance,
                                inout UnifiedPlanetSkyState state)
{
    const float3 rayleigh = p.Medium.RayleighMieScatter.rgb*sample.Density.x;
    const float mie = p.Medium.RayleighMieScatter.w*sample.Density.y;
    const float3 source = p.SunIrradianceAndG.rgb * solarTransmittance *
                          (rayleigh*light.RayleighPhase + mie*light.MiePhase);
    const float3 integratedLength = float3(UnifiedFieldVolumeIntegratedLength(ds,sample.Extinction.x,sample.Tau.x),
                                           UnifiedFieldVolumeIntegratedLength(ds,sample.Extinction.y,sample.Tau.y),
                                           UnifiedFieldVolumeIntegratedLength(ds,sample.Extinction.z,sample.Tau.z));
    const float3 localRadiance = source*integratedLength;
    state.Radiance += float3(UnifiedFieldVolumeThroughput(localRadiance.x,state.Depth.x),
                             UnifiedFieldVolumeThroughput(localRadiance.y,state.Depth.y),
                             UnifiedFieldVolumeThroughput(localRadiance.z,state.Depth.z));
}

uint UnifiedPlanetSkyAccumulate(UnifiedPlanetAtmosphereFrame frame, UnifiedPlanetAtmosphereOpticalRay ray,
                                UnifiedPlanetSkyLightFrame light, UnifiedPlanetSkyScatteringParameters p,
                                float s, float ds, inout UnifiedPlanetSkyState state)
{
    UnifiedPlanetSkyViewSample sample;
    if (!UnifiedPlanetSkyReadViewSample(frame,ray,p,s,ds,sample))
        return UnifiedAtmospherePrecisionLoss;
    ++state.Statistics.x;
    if (sample.NeedsSolar)
    {
        const float solarMu = UnifiedPlanetSkySampleSolarMu(frame,light,s,sample.Height);
        float3 solarTransmittance;
        const uint status = UnifiedPlanetSkySolar(frame,sample.Height,solarMu,p,state.Statistics,solarTransmittance);
        if (status != UnifiedAtmosphereOk)
            return status;
        UnifiedPlanetSkyBlendSolar(light,p,sample,ds,solarTransmittance,state);
    }
    // Transmission does not depend on whether the sun is present.
    state.Depth += sample.Tau;
    return UnifiedAtmosphereOk;
}

// Distance and integration length, in front-to-back order. Zero length means
// no evaluation. Direct and cached solar paths must use the same view nodes.
void UnifiedPlanetSkyLegBin(float lowest, float length, bool front, uint samples,
                             uint bin, uint bins, float inv, out float2 first, out float2 second)
{
    first = second = 0.0f;
    const float u0 = float(bin)*inv;
    const float u1 = bin+1u == bins ? 1.0f : float(bin+1u)*inv;
    const float a = front ? lowest-length*(1.0f-u0)*(1.0f-u0) : lowest+length*u0*u0;
    const float b = front ? lowest-length*(1.0f-u1)*(1.0f-u1) : lowest+length*u1*u1;
    const float midpoint = a+0.5f*(b-a);
    const float halfWidth = 0.5f*(b-a);
    if (halfWidth <= 0.0f)
        return;
    if (2u*bin+1u == samples)
        first = float2(midpoint,b-a);
    else
    {
        const float offset = halfWidth*0.5773502691896258f;
        first = float2(midpoint-offset,halfWidth);
        second = float2(midpoint+offset,halfWidth);
    }
}

uint UnifiedPlanetSkyLeg(UnifiedPlanetAtmosphereFrame frame, UnifiedPlanetAtmosphereOpticalRay ray,
                         UnifiedPlanetSkyLightFrame light, UnifiedPlanetSkyScatteringParameters p,
                         float lowest, float length, bool front, uint samples, inout UnifiedPlanetSkyState state)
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
        uint status = UnifiedPlanetSkyAccumulate(frame,ray,light,p,first.x,first.y,state);
        if (status != UnifiedAtmosphereOk)
            return status;
        if (second.y != 0.0f)
        {
            status = UnifiedPlanetSkyAccumulate(frame,ray,light,p,second.x,second.y,state);
            if (status != UnifiedAtmosphereOk)
                return status;
        }
    }
    return UnifiedAtmosphereOk;
}

uint UnifiedPlanetSkyPrepare(UnifiedPlanetAtmosphereFrame frame, float3 worldView, float3 worldSun,
                              float maximumWorldDistance, UnifiedPlanetSkyScatteringParameters p,
                              out UnifiedPlanetAtmosphereOpticalRay ray, out UnifiedPlanetSkyLightFrame light)
{
    ray = (UnifiedPlanetAtmosphereOpticalRay)0;
    light = (UnifiedPlanetSkyLightFrame)0;
    if (frame.Enabled == 0u)
        return UnifiedAtmosphereLegacy;
    if (!UnifiedPlanetSkyValidParameters(p))
        return UnifiedAtmosphereInvalidInput;
    UnifiedPlanetAtmosphereMapped mapped;
    uint status = UnifiedAtmosphereMap(frame,0.0f,worldView,worldSun,mapped);
    if (status != UnifiedAtmosphereOk)
        return status;
    status = UnifiedPlanetAtmospherePrepareOpticalRay(frame,mapped.View,maximumWorldDistance,ray);
    if (status != UnifiedAtmosphereOk)
        return status;

    float3 localSun;
    if (!UnifiedAtmosphereNormalize(mapped.Sun,localSun))
        return UnifiedAtmosphereInvalidInput;
    const float theta = clamp(dot(ray.LocalView,localSun),-1.0f,1.0f);
    const float cameraRadius = frame.GroundRadiusMetres+frame.AltitudeMetres;
    precise float3 anchorRadial = float3(0.0f,cameraRadius,0.0f)+ray.IntervalMetres.x*ray.LocalView;
    float3 anchorUp;
    if (!UnifiedAtmosphereNormalize(anchorRadial,anchorUp))
        return UnifiedAtmospherePrecisionLoss;
    light.AnchorDotSun = ray.RadiusAtAnchor*dot(anchorUp,localSun);
    light.ViewDotSun = theta;
    light.RayleighPhase = (3.0f/(16.0f*kLutPi))*(1.0f+theta*theta);
    light.MiePhase = CornetteShanksMiePhase(theta,p.SunIrradianceAndG.w);

    return UnifiedAtmosphereOk;
}

void UnifiedPlanetSkySplitView(UnifiedPlanetAtmosphereOpticalRay ray, uint viewSamples,
                               out float lowest, out float backLength, out uint frontSamples)
{
    lowest = UnifiedPlanetAtmosphereClosest(ray);
    backLength = ray.LengthMetres-lowest;
    frontSamples = lowest > 0.0f ? (backLength > 0.0f ? (viewSamples+1u)/2u : viewSamples) : 0u;
}

UnifiedPlanetSkyScatteringResult UnifiedPlanetSkyFinish(UnifiedPlanetAtmosphereOpticalRay ray,
                                                          UnifiedPlanetSkyState state, uint status)
{
    if (status != UnifiedAtmosphereOk)
        return UnifiedPlanetSkyIdentity(status);
    if (!UnifiedAtmosphereFinite(state.Radiance.x) || !UnifiedAtmosphereFinite(state.Radiance.y) ||
        !UnifiedAtmosphereFinite(state.Radiance.z))
        return UnifiedPlanetSkyIdentity(UnifiedAtmospherePrecisionLoss);

    UnifiedPlanetSkyScatteringResult result;
    result.Radiance = float4(state.Radiance,0);
    result.Transmittance = float4(exp(-state.Depth),1);
    result.IntervalMetres = ray.IntervalMetres;
    result.Status = UnifiedAtmosphereOk;
    result.GroundHit = ray.GroundHit;
    result.Statistics = state.Statistics;
    return result;
}

// Maximum view* (1 + 2*sunPerLeg) density evaluations: at most 1056.
// This is an opt-in reference/preview, not a full-resolution real-time claim.
// To display space/background, compose L + T*background in linear space,
// using the GroundHit flag to prevent background appearing through ground.
UnifiedPlanetSkyScatteringResult UnifiedPlanetSkySingleScatter(
    UnifiedPlanetAtmosphereFrame frame, float3 worldView, float3 worldSun, float maximumWorldDistance,
    UnifiedPlanetSkyScatteringParameters p)
{
    UnifiedPlanetAtmosphereOpticalRay ray;
    UnifiedPlanetSkyLightFrame light;
    uint status = UnifiedPlanetSkyPrepare(frame,worldView,worldSun,maximumWorldDistance,p,ray,light);
    UnifiedPlanetSkyState state = (UnifiedPlanetSkyState)0;
    if (status == UnifiedAtmosphereOk)
    {
        float lowest, backLength;
        uint frontSamples;
        UnifiedPlanetSkySplitView(ray,p.Budget.x,lowest,backLength,frontSamples);
        status = UnifiedPlanetSkyLeg(frame,ray,light,p,lowest,lowest,true,frontSamples,state);
        if (status == UnifiedAtmosphereOk)
            status = UnifiedPlanetSkyLeg(frame,ray,light,p,lowest,backLength,false,p.Budget.x-frontSamples,state);
    }
    return UnifiedPlanetSkyFinish(ray,state,status);
}

#endif
