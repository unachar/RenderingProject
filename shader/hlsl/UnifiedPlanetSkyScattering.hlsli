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

uint UnifiedPlanetSkyAccumulate(UnifiedPlanetAtmosphereFrame frame, UnifiedPlanetAtmosphereOpticalRay ray,
                                UnifiedPlanetSkyLightFrame light, UnifiedPlanetSkyScatteringParameters p,
                                float s, float ds, inout UnifiedPlanetSkyState state)
{
    float height;
    if (!UnifiedPlanetAtmosphereOpticalHeight(ray.RadiusAtAnchor,ray.AnchorHeight,ray.AnchorMu,
                                               s,frame.ThicknessMetres,ray.HeightGuard,height))
        return UnifiedAtmospherePrecisionLoss;
    const float3 density = AtmosphereDensityAtAltitude(height);
    ++state.Statistics.x;

    float3 scattering, absorption;
    UnifiedPlanetAtmosphereOpticalSplit(p.Medium,density,scattering,absorption);
    const float3 extinction = scattering+absorption;
    const float3 tau = extinction*ds;
    if (any(scattering > 0.0f) && any(p.SunIrradianceAndG.rgb > 0.0f))
    {
        precise float solarProjection = light.AnchorDotSun + s*light.ViewDotSun;
        const float solarMu = clamp(solarProjection/(frame.GroundRadiusMetres+height),-1.0f,1.0f);
        float3 solarTransmittance;
        const uint status = UnifiedPlanetSkySolar(frame,height,solarMu,p,state.Statistics,solarTransmittance);
        if (status != UnifiedAtmosphereOk)
            return status;

        const float3 rayleigh = p.Medium.RayleighMieScatter.rgb*density.x;
        const float mie = p.Medium.RayleighMieScatter.w*density.y;
        const float3 source = p.SunIrradianceAndG.rgb * solarTransmittance *
                              (rayleigh*light.RayleighPhase + mie*light.MiePhase);
        const float3 integratedLength = float3(UnifiedFieldVolumeIntegratedLength(ds,extinction.x,tau.x),
                                                UnifiedFieldVolumeIntegratedLength(ds,extinction.y,tau.y),
                                                UnifiedFieldVolumeIntegratedLength(ds,extinction.z,tau.z));
        const float3 localRadiance = source*integratedLength;
        state.Radiance += float3(UnifiedFieldVolumeThroughput(localRadiance.x,state.Depth.x),
                                 UnifiedFieldVolumeThroughput(localRadiance.y,state.Depth.y),
                                 UnifiedFieldVolumeThroughput(localRadiance.z,state.Depth.z));
    }
    // Transmission does not depend on whether the sun is present.
    state.Depth += tau;
    return UnifiedAtmosphereOk;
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
        const float u0 = float(bin)*inv;
        const float u1 = bin+1u == bins ? 1.0f : float(bin+1u)*inv;
        // Both legs are processed front-to-back, not in the order used for
        // integrating only optical columns. The shorter bins are nearest air.
        const float a = front ? lowest-length*(1.0f-u0)*(1.0f-u0) : lowest+length*u0*u0;
        const float b = front ? lowest-length*(1.0f-u1)*(1.0f-u1) : lowest+length*u1*u1;
        const float midpoint = a+0.5f*(b-a);
        const float halfWidth = 0.5f*(b-a);
        if (halfWidth <= 0.0f)
            continue;
        if (2u*bin+1u == samples)
        {
            const uint status = UnifiedPlanetSkyAccumulate(frame,ray,light,p,midpoint,b-a,state);
            if (status != UnifiedAtmosphereOk)
                return status;
        }
        else
        {
            // Two ordered half-segments, evaluated at Gauss-Legendre nodes.
            const float offset = halfWidth*0.5773502691896258f;
            uint status = UnifiedPlanetSkyAccumulate(frame,ray,light,p,midpoint-offset,halfWidth,state);
            if (status != UnifiedAtmosphereOk)
                return status;
            status = UnifiedPlanetSkyAccumulate(frame,ray,light,p,midpoint+offset,halfWidth,state);
            if (status != UnifiedAtmosphereOk)
                return status;
        }
    }
    return UnifiedAtmosphereOk;
}

// Maximum view* (1 + 2*sunPerLeg) density evaluations: at most 1056.
// This is an opt-in reference/preview, not a full-resolution real-time claim.
// To display space/background, compose L + T*background in linear space,
// using the GroundHit flag to prevent background appearing through ground.
UnifiedPlanetSkyScatteringResult UnifiedPlanetSkySingleScatter(
    UnifiedPlanetAtmosphereFrame frame, float3 worldView, float3 worldSun, float maximumWorldDistance,
    UnifiedPlanetSkyScatteringParameters p)
{
    if (frame.Enabled == 0u)
        return UnifiedPlanetSkyIdentity(UnifiedAtmosphereLegacy);
    if (!UnifiedPlanetSkyValidParameters(p))
        return UnifiedPlanetSkyIdentity(UnifiedAtmosphereInvalidInput);
    UnifiedPlanetAtmosphereMapped mapped;
    uint status = UnifiedAtmosphereMap(frame,0.0f,worldView,worldSun,mapped);
    if (status != UnifiedAtmosphereOk)
        return UnifiedPlanetSkyIdentity(status);
    UnifiedPlanetAtmosphereOpticalRay ray;
    status = UnifiedPlanetAtmospherePrepareOpticalRay(frame,mapped.View,maximumWorldDistance,ray);
    if (status != UnifiedAtmosphereOk)
        return UnifiedPlanetSkyIdentity(status);

    float3 localSun;
    if (!UnifiedAtmosphereNormalize(mapped.Sun,localSun))
        return UnifiedPlanetSkyIdentity(UnifiedAtmosphereInvalidInput);
    const float theta = clamp(dot(ray.LocalView,localSun),-1.0f,1.0f);
    const float cameraRadius = frame.GroundRadiusMetres+frame.AltitudeMetres;
    precise float3 anchorRadial = float3(0.0f,cameraRadius,0.0f)+ray.IntervalMetres.x*ray.LocalView;
    float3 anchorUp;
    if (!UnifiedAtmosphereNormalize(anchorRadial,anchorUp))
        return UnifiedPlanetSkyIdentity(UnifiedAtmospherePrecisionLoss);
    UnifiedPlanetSkyLightFrame light;
    light.AnchorDotSun = ray.RadiusAtAnchor*dot(anchorUp,localSun);
    light.ViewDotSun = theta;
    light.RayleighPhase = (3.0f/(16.0f*kLutPi))*(1.0f+theta*theta);
    light.MiePhase = CornetteShanksMiePhase(theta,p.SunIrradianceAndG.w);

    const float lowest = UnifiedPlanetAtmosphereClosest(ray);
    const float backLength = ray.LengthMetres-lowest;
    const uint frontSamples = lowest > 0.0f ? (backLength > 0.0f ? (p.Budget.x+1u)/2u : p.Budget.x) : 0u;
    UnifiedPlanetSkyState state = (UnifiedPlanetSkyState)0;
    status = UnifiedPlanetSkyLeg(frame,ray,light,p,lowest,lowest,true,frontSamples,state);
    if (status == UnifiedAtmosphereOk)
        status = UnifiedPlanetSkyLeg(frame,ray,light,p,lowest,backLength,false,p.Budget.x-frontSamples,state);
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

#endif
