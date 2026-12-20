#ifndef UNIFIED_PLANET_ATMOSPHERE_FRAME_HLSLI
#define UNIFIED_PLANET_ATMOSPHERE_FRAME_HLSLI

// Coordinates/intervals only. No scattering, descriptors, planet state or
// change to existing sky/cloud/fog consumers. Matches planetatmosphereframe.h.
struct UnifiedPlanetAtmosphereFrame
{
    float3 Up;
    float AltitudeMetres;
    float GroundRadiusMetres;
    float ThicknessMetres;
    float MetresPerWorldUnit;
    uint Enabled;
};

struct UnifiedPlanetAtmosphereMapped
{
    float3 View;
    float3 Sun;
    float3 LegacyOrigin;
    bool LegacyLutCompatible;
};

struct UnifiedPlanetAtmosphereInterval
{
    float StartMetres;
    float EndMetres;
    bool GroundHit;
};

static const uint UnifiedAtmosphereOk = 0;
static const uint UnifiedAtmosphereLegacy = 1;
static const uint UnifiedAtmosphereMiss = 2;
static const uint UnifiedAtmosphereAmbiguousLimb = 3;
static const uint UnifiedAtmosphereBelowGround = 4;
static const uint UnifiedAtmosphereGroundBlocked = 5;
static const uint UnifiedAtmosphereInvalidInput = 6;
static const uint UnifiedAtmospherePrecisionLoss = 7;

// Bitwise finite checks remain explicit even under default fast shader math.
bool UnifiedAtmosphereFinite(float value)
{
    return (asuint(value) & 0x7f800000u) != 0x7f800000u;
}

bool UnifiedAtmosphereGeometry(UnifiedPlanetAtmosphereFrame f)
{
    return f.Enabled == 1 && UnifiedAtmosphereFinite(f.GroundRadiusMetres) &&
           UnifiedAtmosphereFinite(f.ThicknessMetres) && UnifiedAtmosphereFinite(f.MetresPerWorldUnit) &&
           UnifiedAtmosphereFinite(f.AltitudeMetres) && f.GroundRadiusMetres >= 1.0f && f.GroundRadiusMetres <= 1e9f &&
           f.ThicknessMetres >= 0.01f && f.ThicknessMetres <= f.GroundRadiusMetres &&
           f.MetresPerWorldUnit >= 1e-6f && f.MetresPerWorldUnit <= 1e6f &&
           abs(f.AltitudeMetres) <= 1e12f;
}

bool UnifiedAtmosphereNormalize(float3 p, out float3 unit)
{
    unit = 0.0f;
    if (any((asuint(p) & 0x7f800000u) == 0x7f800000u))
        return false;
    const float maximum = max(abs(p.x), max(abs(p.y), abs(p.z)));
    // Keep the reciprocal normal even on desktop GPU FTZ mode.
    if (!(maximum >= 1e-18f && maximum <= 1e18f))
        return false;
    const float3 reduced = p / maximum;
    unit = reduced / length(reduced);
    return true;
}

uint UnifiedAtmosphereMap(UnifiedPlanetAtmosphereFrame f, float legacyCameraY, float3 worldView, float3 worldSun,
                          out UnifiedPlanetAtmosphereMapped mapped)
{
    mapped = (UnifiedPlanetAtmosphereMapped)0;
    if (f.Enabled == 0)
    {
        mapped.View = worldView;
        mapped.Sun = worldSun;
        mapped.LegacyOrigin = float3(0.0f, 6360000.0f + max(legacyCameraY, 2.0f), 0.0f);
        mapped.LegacyLutCompatible = true;
        return UnifiedAtmosphereOk;
    }

    float3 up, view, sun;
    if (!UnifiedAtmosphereGeometry(f) || !UnifiedAtmosphereNormalize(f.Up, up) ||
        !UnifiedAtmosphereNormalize(worldView, view) || !UnifiedAtmosphereNormalize(worldSun, sun))
        return UnifiedAtmosphereInvalidInput;
    const float3 reference = abs(up.y) < 0.9f ? float3(0, 1, 0) : float3(0, 0, 1);
    float3 x;
    if (!UnifiedAtmosphereNormalize(cross(up, reference), x))
        return UnifiedAtmosphereInvalidInput;
    const float3 z = cross(x, up);
    mapped.View = float3(dot(view, x), dot(view, up), dot(view, z));
    mapped.Sun = float3(dot(sun, x), dot(sun, up), dot(sun, z));
    // Disabled is the *only* path permitted to sample the old fixed-radius
    // LUT. Even matching radius doesn't update altitude/sun/table signatures.
    return UnifiedAtmosphereOk;
}

uint UnifiedAtmosphereSphereRoots(UnifiedPlanetAtmosphereFrame f, float3 unit, float height,
                                  out float2 roots)
{
    roots = 0.0f;
    const float r = f.GroundRadiusMetres, h = f.AltitudeMetres;
    const float mu = unit.y;
    const float horizontal = min(1.0f, length(unit.xz));
    // Do not compute rs*rs - b*b or R+h then subtract R for altitude.
    // Stable 1-horizontal = mu²/(1+horizontal) retains grazing precision.
    precise float uplift = r * (mu * mu / (1.0f + horizontal));
    precise float altitudeTerm = h * horizontal;
    precise float gap = uplift + (height - altitudeTerm);
    const float guard = 1.9073486328125e-6f * (abs(uplift) + abs(height) + abs(altitudeTerm));
    if (gap < -guard)
        return UnifiedAtmosphereMiss;
    if (!(gap > guard))
        return UnifiedAtmosphereAmbiguousLimb;
    const float sum = (r + height) + (r * horizontal + altitudeTerm);
    const float root = sqrt(gap * sum);
    const float b = r * mu + h * mu;
    const float c = (h - height) * (2.0f * r + h + height);
    const float q = b >= 0.0f ? -b - root : -b + root;
    const float other = c / q;
    if (!UnifiedAtmosphereFinite(q) || !UnifiedAtmosphereFinite(other))
        return UnifiedAtmospherePrecisionLoss;
    roots = float2(min(q, other), max(q, other));
    return UnifiedAtmosphereOk;
}

// Result is in metres along a unit ray. MaximumWorldDistance is the caller's
// scene/opaque clip distance expressed in world units, *not* absolute radius.
// Legacy means leave old cloud, atmospheric and fog code paths in control.
uint UnifiedAtmosphereClip(UnifiedPlanetAtmosphereFrame f, float3 localRay, float maximumWorldDistance,
                           out UnifiedPlanetAtmosphereInterval result)
{
    result = (UnifiedPlanetAtmosphereInterval)0;
    if (f.Enabled == 0)
        return UnifiedAtmosphereLegacy;
    float3 unit;
    if (!UnifiedAtmosphereGeometry(f) || !UnifiedAtmosphereNormalize(localRay, unit) ||
        !UnifiedAtmosphereFinite(maximumWorldDistance) || maximumWorldDistance < 0.0f)
        return UnifiedAtmosphereInvalidInput;
    const float limit = maximumWorldDistance * f.MetresPerWorldUnit;
    if (!UnifiedAtmosphereFinite(limit) || (limit == 0.0f && maximumWorldDistance > 0.0f))
        return UnifiedAtmospherePrecisionLoss;
    if (f.AltitudeMetres < 0)
        return UnifiedAtmosphereBelowGround;
    if (f.AltitudeMetres == 0 && unit.y < 0)
        return UnifiedAtmosphereGroundBlocked;
    if (limit == 0 || (f.AltitudeMetres >= f.ThicknessMetres && unit.y >= 0))
        return UnifiedAtmosphereMiss;

    float2 outer;
    const uint shellStatus = UnifiedAtmosphereSphereRoots(f, unit, f.ThicknessMetres, outer);
    if (shellStatus != UnifiedAtmosphereOk)
        return shellStatus;
    if (!(outer.y > outer.x))
        return UnifiedAtmospherePrecisionLoss;
    const float start = max(0.0f, outer.x);
    float end = min(limit, outer.y);
    if (!(end > start))
        return UnifiedAtmosphereMiss;
    bool hitGround = false;
    if (unit.y <= 0)
    {
        float2 ground;
        const uint groundStatus = UnifiedAtmosphereSphereRoots(f, unit, 0.0f, ground);
        if (groundStatus != UnifiedAtmosphereOk && groundStatus != UnifiedAtmosphereMiss)
            return groundStatus;
        if (groundStatus == UnifiedAtmosphereOk && ground.x >= 0.0f && ground.x <= end)
        {
            end = ground.x;
            hitGround = true;
            if (!(end > start))
                return UnifiedAtmospherePrecisionLoss;
        }
    }
    result.StartMetres = start;
    result.EndMetres = end;
    result.GroundHit = hitGround;
    return UnifiedAtmosphereOk;
}
#endif
