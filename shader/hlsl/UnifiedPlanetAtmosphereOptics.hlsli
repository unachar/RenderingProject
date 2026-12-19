#ifndef UNIFIED_PLANET_ATMOSPHERE_OPTICS_HLSLI
#define UNIFIED_PLANET_ATMOSPHERE_OPTICS_HLSLI

#include "UnifiedPlanetAtmosphereFrame.hlsli"
#include "AtmosphereLutCommon.hlsli"

// Descriptor-free optical transport for one camera/ray frame and spherically
// symmetric density (the existing Earth Rayleigh, Mie and ozone profiles).
// The shell radii are not baked into this transport and no legacy LUT is read.
// Extinction = scattering + absorption; source radiance, ambient, finite sun
// disc, multiple scattering, clouds/fog and ocean lighting are not evaluated.
struct UnifiedPlanetAtmosphereOpticalCoefficients
{
    float4 RayleighMieScatter; // Rayleigh scattering RGB, Mie scattering [1/m]
    float4 OzoneMieExtinction; // ozone absorption RGB, total Mie extinction [1/m]
};

struct UnifiedPlanetAtmosphereOpticalResult
{
    float4 Transmittance; // RGB Beer-Lambert transmission, w = 1
    float4 Columns;       // species column lengths in metres; w = interval length
    float4 ScatteringOpticalDepth;
    float4 AbsorptionOpticalDepth;
    float2 IntervalMetres;
    uint Status;         // UnifiedAtmosphere*: only Ok has a consumable medium segment
    uint GroundHit;      // A separate geometric blocker (also set for GroundBlocked).
};

static const uint UnifiedPlanetAtmosphereMaxStepsPerLeg = 64u;
static const float UnifiedPlanetAtmosphereFloatGuard = 9.5367431640625e-7f; // 8 times float epsilon

UnifiedPlanetAtmosphereOpticalResult UnifiedPlanetAtmosphereOpticalIdentity(uint status)
{
    UnifiedPlanetAtmosphereOpticalResult result = (UnifiedPlanetAtmosphereOpticalResult)0;
    result.Status = status;
    result.Transmittance = 1.0f;
    result.GroundHit = status == UnifiedAtmosphereGroundBlocked ? 1u : 0u;
    return result;
}

bool UnifiedPlanetAtmosphereOpticalCoefficientsValid(UnifiedPlanetAtmosphereOpticalCoefficients p)
{
    // Validate the storage values even when a backend flushes subnormal input
    // arithmetic. Nonnegative physical coefficients are bounded to 1 m^-1;
    // accept both encodings of zero, but not a negative nonzero number.
    const uint4 scatter = asuint(p.RayleighMieScatter);
    const uint4 extinction = asuint(p.OzoneMieExtinction);
    const uint4 scatterMagnitude = scatter & 0x7fffffffu;
    const uint4 extinctionMagnitude = extinction & 0x7fffffffu;
    return all((scatter == scatterMagnitude) | (scatterMagnitude == 0u)) &&
           all((extinction == extinctionMagnitude) | (extinctionMagnitude == 0u)) &&
           all(scatterMagnitude <= 0x3f800000u) && all(extinctionMagnitude <= 0x3f800000u) &&
           extinctionMagnitude.w >= scatterMagnitude.w;
}

bool UnifiedPlanetAtmosphereOpticalHeight(float radiusAtAnchor, float anchorHeight, float anchorMu,
                                           float s, float thickness, float heightGuard, out float height)
{
    // h(s) - h(0) = (|p(s)|² - |p(0)|²) / (|p(s)| + |p(0)|).
    // Evaluate the numerator by displacement. Forming |p(s)| - groundRadius
    // directly in float would lose low altitude shortly after orbital entry.
    precise float squaredDelta = s * (2.0f * radiusAtAnchor * anchorMu + s);
    precise float radialSquared = radiusAtAnchor * radiusAtAnchor + squaredDelta;
    height = 0.0f;
    if (!UnifiedAtmosphereFinite(radialSquared) || !(radialSquared > 0.0f))
        return false;
    precise float delta = squaredDelta / (sqrt(radialSquared) + radiusAtAnchor);
    precise float altitude = anchorHeight + delta;
    if (!UnifiedAtmosphereFinite(altitude) || altitude < -heightGuard || altitude > thickness + heightGuard)
        return false;
    // Only roundoff at a known clipped boundary is removable.
    height = clamp(altitude,0.0f,thickness);
    return true;
}

bool UnifiedPlanetAtmosphereIntegrateLeg(float radiusAtAnchor, float anchorHeight, float anchorMu,
                                          float lowest, float length, float orientation, float thickness,
                                          float heightGuard, uint steps, inout float3 columns)
{
    if (length <= 0.0f)
        return true;
    const uint intervals = (steps+1u)/2u;
    const float inverseIntervals = rcp(float(intervals));
    [loop]
    for (uint i=0u; i<intervals; ++i)
    {
        const float u0 = float(i) * inverseIntervals;
        const float u1 = i+1u == intervals ? 1.0f : float(i+1u)*inverseIntervals;
        const float a = u0*u0*length;
        const float b = u1*u1*length;
        const float midpoint = 0.5f*(a+b);
        const float halfWidth = 0.5f*(b-a);
        if (2u*i+1u == steps)
        {
            // An odd evaluation budget leaves only the final midpoint.
            float height;
            if (!UnifiedPlanetAtmosphereOpticalHeight(radiusAtAnchor,anchorHeight,anchorMu,
                                                       lowest+orientation*midpoint,thickness,heightGuard,height))
                return false;
            columns += AtmosphereDensityAtAltitude(height)*(b-a);
        }
        else
        {
            const float offset = halfWidth*0.5773502691896258f;
            float left, right;
            if (!UnifiedPlanetAtmosphereOpticalHeight(radiusAtAnchor,anchorHeight,anchorMu,
                                                       lowest+orientation*(midpoint-offset),thickness,heightGuard,left) ||
                !UnifiedPlanetAtmosphereOpticalHeight(radiusAtAnchor,anchorHeight,anchorMu,
                                                       lowest+orientation*(midpoint+offset),thickness,heightGuard,right))
                return false;
            columns += (AtmosphereDensityAtAltitude(left)+AtmosphereDensityAtAltitude(right))*halfWidth;
        }
    }
    return true;
}

// Shared geometry for direct and sunlight rays. All parameters are in metres
// except the explicitly supplied maximumWorldDistance.
struct UnifiedPlanetAtmosphereOpticalRay
{
    float3 LocalView;
    float AnchorHeight;
    float AnchorMu;
    float RadiusAtAnchor;
    float HeightGuard;
    float LengthMetres;
    float2 IntervalMetres;
    uint GroundHit;
};

uint UnifiedPlanetAtmospherePrepareOpticalRay(UnifiedPlanetAtmosphereFrame frame, float3 localView,
                                              float maximumWorldDistance, out UnifiedPlanetAtmosphereOpticalRay ray)
{
    ray = (UnifiedPlanetAtmosphereOpticalRay)0;
    if (frame.Enabled == 0u)
        return UnifiedAtmosphereLegacy;
    if (!UnifiedAtmosphereNormalize(localView,ray.LocalView))
        return UnifiedAtmosphereInvalidInput;

    UnifiedPlanetAtmosphereInterval clip;
    uint status = UnifiedAtmosphereClip(frame,localView,maximumWorldDistance,clip);
    if (status != UnifiedAtmosphereOk)
        return status;

    precise float distance = clip.EndMetres-clip.StartMetres;
    const float heightGuard = min(0.005f*kMieScaleHeight,0.005f*frame.ThicknessMetres);
    const float endpointGuard = UnifiedPlanetAtmosphereFloatGuard * max(1.0f,max(clip.StartMetres,clip.EndMetres));
    if (!(distance > endpointGuard) || endpointGuard > heightGuard)
        return UnifiedAtmospherePrecisionLoss;

    float anchorHeight = frame.AltitudeMetres;
    float anchorMu = ray.LocalView.y;
    if (clip.StartMetres > 0.0f)
    {
        float2 shellRoots;
        status = UnifiedAtmosphereSphereRoots(frame,ray.LocalView,frame.ThicknessMetres,shellRoots);
        if (status != UnifiedAtmosphereOk)
            return status;
        const float chordLength = shellRoots.y-shellRoots.x;
        const float chordGuard = UnifiedPlanetAtmosphereFloatGuard * max(abs(shellRoots.x),abs(shellRoots.y));
        if (!(chordLength > chordGuard))
            return UnifiedAtmospherePrecisionLoss;
        // Known entry altitude and inward radial cosine from the shell chord.
        anchorHeight = frame.ThicknessMetres;
        anchorMu = max(-1.0f,-0.5f*chordLength/(frame.GroundRadiusMetres+anchorHeight));
    }
    ray.AnchorHeight = anchorHeight;
    ray.AnchorMu = anchorMu;
    ray.RadiusAtAnchor = frame.GroundRadiusMetres+anchorHeight;
    ray.HeightGuard = heightGuard;
    ray.LengthMetres = distance;
    ray.IntervalMetres = float2(clip.StartMetres,clip.EndMetres);
    ray.GroundHit = clip.GroundHit ? 1u : 0u;
    return UnifiedAtmosphereOk;
}

float UnifiedPlanetAtmosphereClosest(UnifiedPlanetAtmosphereOpticalRay ray)
{
    return clamp(-ray.RadiusAtAnchor*ray.AnchorMu,0.0f,ray.LengthMetres);
}

bool UnifiedPlanetAtmosphereRayColumns(UnifiedPlanetAtmosphereFrame frame, UnifiedPlanetAtmosphereOpticalRay ray,
                                        uint stepsPerLeg, out float3 columns)
{
    // Quadratically spaced two-point Gauss intervals concentrate the fixed
    // evaluation budget where air is densest, including both orbital limbs.
    const float lowest = UnifiedPlanetAtmosphereClosest(ray);
    columns = 0.0f;
    if (!UnifiedPlanetAtmosphereIntegrateLeg(ray.RadiusAtAnchor,ray.AnchorHeight,ray.AnchorMu,lowest,lowest,
                                             -1.0f,frame.ThicknessMetres,ray.HeightGuard,stepsPerLeg,columns))
        return false;
    return UnifiedPlanetAtmosphereIntegrateLeg(ray.RadiusAtAnchor,ray.AnchorHeight,ray.AnchorMu,lowest,
                                              ray.LengthMetres-lowest,1.0f,frame.ThicknessMetres,ray.HeightGuard,
                                              stepsPerLeg,columns);
}

// Passing column lengths gives dimensionless optical depth; passing local
// density gives the corresponding per-metre scattering and absorption.
void UnifiedPlanetAtmosphereOpticalSplit(UnifiedPlanetAtmosphereOpticalCoefficients coefficients, float3 profile,
                                          out float3 scatter, out float3 absorb)
{
    scatter = coefficients.RayleighMieScatter.rgb*profile.x + coefficients.RayleighMieScatter.w*profile.y;
    absorb = coefficients.OzoneMieExtinction.rgb*profile.z +
             (coefficients.OzoneMieExtinction.w-coefficients.RayleighMieScatter.w)*profile.y;
}

UnifiedPlanetAtmosphereOpticalResult UnifiedPlanetAtmosphereIntegrateOptics(
    UnifiedPlanetAtmosphereFrame frame, float3 worldView, float maximumWorldDistance,
    UnifiedPlanetAtmosphereOpticalCoefficients coefficients, uint stepsPerLeg)
{
    // The caller keeps its old renderer for this mode without touching the
    // bounds, settings, old LUT cache, or atmospheric/media textures.
    if (frame.Enabled == 0u)
        return UnifiedPlanetAtmosphereOpticalIdentity(UnifiedAtmosphereLegacy);
    if (stepsPerLeg < 1u || stepsPerLeg > UnifiedPlanetAtmosphereMaxStepsPerLeg ||
        !UnifiedPlanetAtmosphereOpticalCoefficientsValid(coefficients))
        return UnifiedPlanetAtmosphereOpticalIdentity(UnifiedAtmosphereInvalidInput);

    UnifiedPlanetAtmosphereMapped mapped;
    // Only view is used here; the mapper's sun slot is also filled with view.
    uint status = UnifiedAtmosphereMap(frame,0.0f,worldView,worldView,mapped);
    if (status != UnifiedAtmosphereOk)
        return UnifiedPlanetAtmosphereOpticalIdentity(status);
    UnifiedPlanetAtmosphereOpticalRay ray;
    status = UnifiedPlanetAtmospherePrepareOpticalRay(frame,mapped.View,maximumWorldDistance,ray);
    if (status != UnifiedAtmosphereOk)
        return UnifiedPlanetAtmosphereOpticalIdentity(status);

    float3 columns;
    if (!UnifiedPlanetAtmosphereRayColumns(frame,ray,stepsPerLeg,columns))
        return UnifiedPlanetAtmosphereOpticalIdentity(UnifiedAtmospherePrecisionLoss);
    float3 scatter, absorb;
    UnifiedPlanetAtmosphereOpticalSplit(coefficients,columns,scatter,absorb);

    UnifiedPlanetAtmosphereOpticalResult result;
    result.Transmittance = float4(exp(-scatter-absorb),1);
    result.Columns = float4(columns,ray.LengthMetres);
    result.ScatteringOpticalDepth = float4(scatter,0);
    result.AbsorptionOpticalDepth = float4(absorb,0);
    result.IntervalMetres = ray.IntervalMetres;
    result.Status = UnifiedAtmosphereOk;
    result.GroundHit = ray.GroundHit;
    return result;
}
#endif
