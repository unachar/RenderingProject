#ifndef UNIFIED_PLANET_SUN_LUT_HLSLI
#define UNIFIED_PLANET_SUN_LUT_HLSLI

#include "UnifiedPlanetAtmosphereOptics.hlsli"

// Bruneton-style coordinates; store raw column lengths in metres, independent
// of user optical coefficients and sun parameters. Use RGBA32F (slant columns
// exceed 65,504 m) or an explicitly scaled format. The X-fast buffer version
// validates every weighted tap instead of filtering a validity bit as color.
static const uint UnifiedPlanetSunEarthProfileV1 = 1u;
static const uint UnifiedPlanetSunLutMaxWidth = 256u;
static const uint UnifiedPlanetSunLutMaxHeight = 64u;
static const uint UnifiedPlanetSunLutNotReady = 8u;
static const uint UnifiedPlanetSunLutKeyMismatch = 9u;
static const uint UnifiedPlanetSunLutInvalidTap = 10u;
static const uint UnifiedPlanetSunLutNeedsDirectOzone = 11u;

// Raw publication ABI shared by the build UAV and read-only consumers.
static const uint PlanetSunGeometryHeader = 0u;
static const uint PlanetSunLayoutHeader = 16u;
static const uint PlanetSunStatusHeader = 32u;
static const uint PlanetSunCompleted = 32u;
static const uint PlanetSunPublishedEpoch = 36u;
static const uint PlanetSunErrorFlags = 40u;
static const uint PlanetSunMetadataBytes = 48u;

struct UnifiedPlanetSunLutKey
{
    float Radius;
    float Thickness;
    uint Profile;
    uint Epoch;       // Caller-owned nonzero publication generation.
    uint Width;
    uint Height;
    uint SamplesPerLeg;
    uint Reserved;    // Must be zero.
};

struct UnifiedPlanetSunLutQuery
{
    UnifiedPlanetSunLutKey Key;
    float Altitude;   // Local metres above the planet's reference sphere.
    float Mu;         // Cosine of the Sun direction and this point's local up.
    uint2 Padding;
};

struct UnifiedPlanetSunLutResult
{
    float4 Columns;   // RGB species in metres; w=1 only for consumable data.
    float2 Grid;      // Continuous texel indices, when sampled.
    uint Status;
    uint OzoneEvaluations; // at most four near the upper support boundary
};

bool UnifiedPlanetSunLutValidKey(UnifiedPlanetSunLutKey k)
{
    return k.Profile == UnifiedPlanetSunEarthProfileV1 && k.Epoch != 0u && k.Reserved == 0u &&
           UnifiedAtmosphereFinite(k.Radius) && UnifiedAtmosphereFinite(k.Thickness) &&
           k.Radius >= 1.0f && k.Radius <= 1e9f && k.Thickness >= .01f && k.Thickness <= k.Radius &&
           k.Width >= 2u && k.Width <= UnifiedPlanetSunLutMaxWidth &&
           k.Height >= 2u && k.Height <= UnifiedPlanetSunLutMaxHeight &&
           k.SamplesPerLeg >= 1u && k.SamplesPerLeg <= UnifiedPlanetAtmosphereMaxStepsPerLeg;
}

uint4 UnifiedPlanetSunLutGeometryKey(UnifiedPlanetSunLutKey k)
{
    return uint4(asuint(k.Radius),asuint(k.Thickness),k.Profile,k.Epoch);
}

uint4 UnifiedPlanetSunLutLayoutKey(UnifiedPlanetSunLutKey k)
{
    return uint4(k.Width,k.Height,k.SamplesPerLeg,k.Reserved);
}

// Key must already have passed UnifiedPlanetSunLutValidKey and the host has
// kept the allocation immutable since publishing. Geometry/layout do not
// include the user's optical coefficients: the cache contains raw columns.
uint UnifiedPlanetSunLutPublicationStatus(UnifiedPlanetSunLutKey key, uint4 geometry, uint4 layout,
                                          uint4 state, uint count, uint stride)
{
    if (state.y == 0u || state.z != 0u)
        return UnifiedPlanetSunLutNotReady;
    if (state.y != key.Epoch || any(geometry != UnifiedPlanetSunLutGeometryKey(key)) ||
        any(layout != UnifiedPlanetSunLutLayoutKey(key)))
        return UnifiedPlanetSunLutKeyMismatch;
    if (state.x != key.Width*key.Height || stride != 16u || count < state.x)
        return UnifiedPlanetSunLutNotReady;
    return UnifiedAtmosphereOk;
}

UnifiedPlanetAtmosphereFrame UnifiedPlanetSunLutFrame(UnifiedPlanetSunLutKey k, float h)
{
    const UnifiedPlanetAtmosphereFrame frame = {float3(0,1,0),h,k.Radius,k.Thickness,1.0f,1u};
    return frame;
}

float UnifiedPlanetSunLutHorizonDistance(float radius, float h)
{
    return sqrt(h*(2.0f*radius+h));
}

float4 UnifiedPlanetSunLutBuildTexel(UnifiedPlanetSunLutKey k, uint2 texel)
{
    const float2 uv = float2(texel)/float2(uint2(k.Width,k.Height)-1u);
    const float H = UnifiedPlanetSunLutHorizonDistance(k.Radius,k.Thickness);
    const float rho = H*uv.y;
    const float rho2 = rho*rho;
    // Rationalize sqrt(R²+rho²)-R. Anchor the outer row exactly at the top.
    const float h = texel.y+1u == k.Height ? k.Thickness : rho2/(sqrt(k.Radius*k.Radius+rho2)+k.Radius);
    const float radial = k.Radius+h;
    const float dMin = k.Thickness-h;
    const float dMax = rho+H;
    const float d = lerp(dMin,dMax,uv.x);
    if (d == 0.0f)
        return float4(0,0,0,1); // At the shell top, exactly outward.
    if (!(d > 0.0f) || !UnifiedAtmosphereFinite(d))
        return 0.0f;

    // By construction the interval reaches the top without penetrating ground.
    // The last column is the upper grazing limit; queries reject ambiguous
    // and blocked geometry before sampling it.
    precise float mu = (dMin*(2.0f*k.Radius+k.Thickness+h)-d*d)/(2.0f*radial*d);
    if (texel.x == 0u)
        mu = 1.0f;
    else if (texel.x+1u == k.Width)
        mu = -rho/radial;

    UnifiedPlanetAtmosphereOpticalRay ray = (UnifiedPlanetAtmosphereOpticalRay)0;
    ray.AnchorHeight = h;
    ray.AnchorMu = clamp(mu,-1.0f,1.0f);
    ray.RadiusAtAnchor = radial;
    ray.HeightGuard = min(0.005f*kMieScaleHeight,0.005f*k.Thickness);
    ray.LengthMetres = d;
    float3 columns;
    if (!UnifiedPlanetAtmosphereRayColumns(UnifiedPlanetSunLutFrame(k,h),ray,k.SamplesPerLeg,columns))
        return 0.0f;
    return float4(columns,1.0f);
}

uint UnifiedPlanetSunLutVisibleRay(UnifiedPlanetSunLutKey k, float h, float mu,
                                  out UnifiedPlanetAtmosphereOpticalRay ray)
{
    ray = (UnifiedPlanetAtmosphereOpticalRay)0;
    if (!UnifiedPlanetSunLutValidKey(k) || !UnifiedAtmosphereFinite(h) ||
        !UnifiedAtmosphereFinite(mu) || h > k.Thickness || abs(mu) > 1.0f)
        return UnifiedAtmosphereInvalidInput;
    if (h < 0.0f)
        return UnifiedAtmosphereBelowGround;
    if (h == k.Thickness && mu >= 0.0f)
        return UnifiedAtmosphereOk; // At the top looking out, an exact empty column.

    const float horizontal = sqrt(max((1.0f-mu)*(1.0f+mu),0.0f));
    const uint status = UnifiedPlanetAtmospherePrepareOpticalRay(
        UnifiedPlanetSunLutFrame(k,h),float3(horizontal,mu,0),2.0f*(k.Radius+k.Thickness),ray);
    if (status == UnifiedAtmosphereGroundBlocked || (status == UnifiedAtmosphereOk && ray.GroundHit != 0u))
        return UnifiedAtmosphereGroundBlocked;
    return status;
}

float2 UnifiedPlanetSunLutGrid(UnifiedPlanetSunLutKey k, float h, float d)
{
    const float H = UnifiedPlanetSunLutHorizonDistance(k.Radius,k.Thickness);
    const float rho = UnifiedPlanetSunLutHorizonDistance(k.Radius,h);
    const float dMin = k.Thickness-h;
    const float dMax = rho+H;
    const float2 uv = saturate(float2((d-dMin)/(dMax-dMin),rho/H));
    return uv*float2(uint2(k.Width,k.Height)-1u);
}

bool UnifiedPlanetSunLutOzoneHalf(UnifiedPlanetSunLutKey key, UnifiedPlanetAtmosphereOpticalRay ray,
                                 float a, float b, inout float column, inout uint evaluations)
{
    if (!(b > a))
        return true;
    const float halfWidth = 0.5f*(b-a);
    const float middle = a+halfWidth;
    const float offset = 0.5773502691896258f*halfWidth;
    float left, right;
    if (!UnifiedPlanetAtmosphereOpticalHeight(ray.RadiusAtAnchor,ray.AnchorHeight,ray.AnchorMu,
                                              middle-offset,key.Thickness,ray.HeightGuard,left) ||
        !UnifiedPlanetAtmosphereOpticalHeight(ray.RadiusAtAnchor,ray.AnchorHeight,ray.AnchorMu,
                                              middle+offset,key.Thickness,ray.HeightGuard,right))
        return false;
    column += halfWidth*(AtmosphereDensityAtAltitude(left).z + AtmosphereDensityAtAltitude(right).z);
    evaluations += 2u;
    return true;
}

// A grazing ray can barely touch the upper ozone edge while its neighbouring
// texels pass much more deeply through the layer. Interpolating their raw O3
// would create a spurious column. If the lowest point stays in the upper
// half of ozone, integrate only that clipped support instead (0..4 scalar O3
// evaluations). Rayleigh/Mie still use the LUT. Optical uncertainty is sent
// back to the caller, not blended with an exterior or invalid O3 sample.
uint UnifiedPlanetSunLutOzoneEdge(UnifiedPlanetSunLutKey key, float altitude,
                                 UnifiedPlanetAtmosphereOpticalRay ray,
                                 out bool replace, out float column, out uint evaluations)
{
    replace = false;
    column = 0.0f;
    evaluations = 0u;
    const float bottom = kOzoneCenterAltitude-kOzoneHalfWidth;
    const float top = kOzoneCenterAltitude+kOzoneHalfWidth;
    if (ray.LengthMetres == 0.0f || key.Thickness <= bottom)
    {
        replace = true;
        return UnifiedAtmosphereOk;
    }

    const float closest = UnifiedPlanetAtmosphereClosest(ray);
    float minimumAltitude;
    if (!UnifiedPlanetAtmosphereOpticalHeight(ray.RadiusAtAnchor,ray.AnchorHeight,ray.AnchorMu,
                                               closest,key.Thickness,ray.HeightGuard,minimumAltitude))
        return UnifiedPlanetSunLutNeedsDirectOzone;
    if (minimumAltitude < kOzoneCenterAltitude)
        return UnifiedAtmosphereOk;

    replace = true;
    if (minimumAltitude > top+ray.HeightGuard || (closest == 0.0f && altitude >= top))
        return UnifiedAtmosphereOk;
    float begin = 0.0f;
    float end = ray.LengthMetres;
    if (key.Thickness > top)
    {
        float2 roots;
        const uint status = UnifiedAtmosphereSphereRoots(UnifiedPlanetSunLutFrame(key,altitude),ray.LocalView,top,roots);
        if (status == UnifiedAtmosphereMiss)
            return UnifiedAtmosphereOk;
        if (status != UnifiedAtmosphereOk)
            return UnifiedPlanetSunLutNeedsDirectOzone;
        begin = max(0.0f,roots.x);
        end = min(ray.LengthMetres,roots.y);
    }
    if (!(end > begin))
        return UnifiedAtmosphereOk;
    const float split = clamp(closest,begin,end);
    if (!UnifiedPlanetSunLutOzoneHalf(key,ray,begin,split,column,evaluations) ||
        !UnifiedPlanetSunLutOzoneHalf(key,ray,split,end,column,evaluations))
        return UnifiedPlanetSunLutNeedsDirectOzone;
    return UnifiedAtmosphereOk;
}

bool UnifiedPlanetSunLutTap(float4 tap, float weight, float maxColumn, bool includeOzone, inout float3 columns)
{
    if (weight == 0.0f)
        return true;
    if (tap.w != 1.0f || !UnifiedAtmosphereFinite(tap.x) || !UnifiedAtmosphereFinite(tap.y) ||
        !UnifiedAtmosphereFinite(tap.z) || any(tap.xyz < 0.0f) || any(tap.xyz > maxColumn))
        return false;
    columns.xy += weight*tap.xy;
    if (includeOzone)
        columns.z += weight*tap.z;
    return true;
}

bool UnifiedPlanetSunLutInterpolate(StructuredBuffer<float4> table, UnifiedPlanetSunLutKey k, float2 grid,
                                    bool includeOzone, out float3 columns)
{
    columns = 0.0f;
    const uint2 last = uint2(k.Width,k.Height)-1u;
    const uint2 lo = min(uint2(grid),last);
    const uint2 hi = min(lo+1u,last);
    const float2 f = saturate(grid-float2(lo));
    const float bound = 2.0f*(k.Radius+k.Thickness);
    const float4 a = table[lo.y*k.Width+lo.x];
    const float4 b = table[lo.y*k.Width+hi.x];
    const float4 c = table[hi.y*k.Width+lo.x];
    const float4 d = table[hi.y*k.Width+hi.x];
    // Publish only after all weighted taps validate; an invalid sample must
    // not silently act as a transparent solar column.
    const bool validA = UnifiedPlanetSunLutTap(a,(1.0f-f.x)*(1.0f-f.y),bound,includeOzone,columns);
    const bool validB = UnifiedPlanetSunLutTap(b,f.x*(1.0f-f.y),bound,includeOzone,columns);
    const bool validC = UnifiedPlanetSunLutTap(c,(1.0f-f.x)*f.y,bound,includeOzone,columns);
    const bool validD = UnifiedPlanetSunLutTap(d,f.x*f.y,bound,includeOzone,columns);
    return validA && validB && validC && validD;
}
// Only call after confirming a visible, atmosphere-bounded ray and this
// table's publication. Unusable taps never return consumable columns.
UnifiedPlanetSunLutResult UnifiedPlanetSunLutReadVisibleColumn(StructuredBuffer<float4> table,
    UnifiedPlanetSunLutKey key, float altitude, UnifiedPlanetAtmosphereOpticalRay ray)
{
    UnifiedPlanetSunLutResult result = (UnifiedPlanetSunLutResult)0;
    bool replaceOzone;
    float ozoneColumn;
    result.Status = UnifiedPlanetSunLutOzoneEdge(key,altitude,ray,replaceOzone,ozoneColumn,result.OzoneEvaluations);
    if (result.Status != UnifiedAtmosphereOk)
        return result;
    const float2 grid = UnifiedPlanetSunLutGrid(key,altitude,ray.LengthMetres);
    float3 columns;
    if (!UnifiedPlanetSunLutInterpolate(table,key,grid,!replaceOzone,columns))
    {
        result.Status = UnifiedPlanetSunLutInvalidTap;
        return result;
    }
    if (replaceOzone)
        columns.z = ozoneColumn;
    result.Status = UnifiedAtmosphereOk;
    result.Grid = grid;
    result.Columns = float4(columns,1.0f);
    return result;
}

#endif
