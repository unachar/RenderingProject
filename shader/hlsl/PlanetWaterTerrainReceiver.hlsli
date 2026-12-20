// Finite mesh receiver for a local underwater ray. Both endpoints, maxDistance
// and geometry must use the same metre-based origin. This direct search is for
// prevalidated finite, nonnegative-radiance, small local patches only, not a
// global terrain accelerator. Vertices are an expanded triangle list, up to 256
// triangles. The hit interval (0,maxDistance) excludes the origin/end plane.
// Like the other field preview helpers it is not a watertight DXR oracle. Missing inputs
// do not fall back to the camera-ray color. Supply raw, unfogged radiance.
#ifndef PLANET_WATER_TERRAIN_RECEIVER_HLSLI
#define PLANET_WATER_TERRAIN_RECEIVER_HLSLI

struct PlanetWaterTerrainVertex
{
    float4 position;
    float4 radiance;
};

bool PlanetWaterTraceTerrain(StructuredBuffer<PlanetWaterTerrainVertex> terrain,
                             float3 origin, float3 unitRay, float maxDistance,
                             out float3 radiance, out float distance)
{
    radiance = 0;
    distance = 0;
    uint count, stride;
    terrain.GetDimensions(count, stride);
    if (stride != 32u || count < 3u || count > 3u * 256u || count % 3u != 0u ||
        !all(isfinite(origin)) || !all(isfinite(unitRay)) ||
        abs(dot(unitRay,unitRay)-1.f) > 1e-4f ||
        !isfinite(maxDistance) || maxDistance <= 0.f)
        return false;

    float closest = maxDistance;
    bool found = false;
    [loop] for (uint first = 0; first < count; first += 3)
    {
        PlanetWaterTerrainVertex a = terrain[first], b = terrain[first+1], c = terrain[first+2];
        float3 ab = b.position.xyz - a.position.xyz, ac = c.position.xyz - a.position.xyz;
        float3 p = cross(unitRay,ac);
        float det = dot(ab,p);
        // Reject near-parallel/degenerate input relative to its two edge lengths.
        // The finite fixture has no grazing/edge tie rays near this tolerance.
        float scale = dot(ab,ab) * dot(ac,ac);
        if (!(scale > 0.f && det*det > 1e-12f*scale))
            continue;
        float3 fromA = origin - a.position.xyz, q = cross(fromA,ab);
        float inv = rcp(det);
        float u = dot(fromA,p)*inv, v = dot(unitRay,q)*inv;
        float t = dot(ac,q)*inv;
        if (!(u >= 0.f && v >= 0.f && u+v <= 1.f && t > 0.f && t < closest))
            continue;
        found = true;
        closest = t;
        radiance = a.radiance.rgb + u*(b.radiance.rgb-a.radiance.rgb) + v*(c.radiance.rgb-a.radiance.rgb);
    }
    if (found && all(isfinite(radiance)) && all(radiance >= 0.f))
    {
        distance = closest;
        return true;
    }
    radiance = 0;
    return false;
}
#endif
