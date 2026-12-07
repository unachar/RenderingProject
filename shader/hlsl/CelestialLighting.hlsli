#ifndef CELESTIAL_LIGHTING
#define CELESTIAL_LIGHTING
#include "AtmosphereLutCommon.hlsli"

// 月はワールドの +Z 方向、仰角 35 度に固定する。全パスで共有する。
float3 VirtualMoonDirection()
{
    return float3(0.0f, 0.5735764f, 0.8191520f);
}

float3 VirtualMoonIrradiance()
{
    const float3 sun = SkySunDirection.xyz;
    const float lengthSquared = dot(sun, sun);
    if (lengthSquared < 0.00000001f || SkyParameters.x <= 0.0f)
    {
        return 0.0f;
    }
    const float sunElevationSine = sun.y * rsqrt(lengthSquared);
    // 薄明で徐々に見え始め、太陽高度が -12 度で夜の明るさに達する。
    const float nightVisibility = 1.0f - smoothstep(-0.2079117f, -0.0174524f, sunElevationSine);
    return float3(0.55f, 0.65f, 0.80f) * nightVisibility;
}

// 球状の大気。浅い角度のレイでは受光点付近を密にサンプリングする。
float3 CelestialAtmosphereTransmission(float altitude, float3 direction)
{
    const float radius = 6360000.0;
    float3 origin = float3(0, radius + max(altitude, 2.0), 0);
    float projection = dot(origin, direction);
    float groundDiscriminant = projection * projection - dot(origin, origin) + radius * radius;
    if (groundDiscriminant >= 0 && -projection - sqrt(groundDiscriminant) > 0)
    {
        return 0;
    }
    float distance = -projection + sqrt(max(projection * projection - dot(origin, origin) + 6460000.0 * 6460000.0, 0));
    float3 depth = 0.0f;
    [unroll] for (uint i = 0; i < 8; ++i)
    {
        float a = float(i) / 8.0f;
        float b = float(i + 1) / 8.0f;
        float height = max(length(origin + direction * (0.5f * (a * a + b * b) * distance)) - radius, 0.0f);
        depth += AtmosphereDensityAtAltitude(height) * ((b * b - a * a) * distance);
    }
    float scale = max(AtmosphereParams0.w, 0.0f) / 0.36f;
    float3 rayleigh = kBaseBetaRayleigh * max(AtmosphereParams0.y, 0.0f) / 0.42f * scale;
    float mieExtinction = kBaseBetaMie * kMieExtinctionScale * max(AtmosphereParams0.z, 0.0f) / 0.075f * scale;
    float3 ozone = kBaseBetaOzone * scale;
    return exp(-rayleigh * depth.x - mieExtinction * depth.y - ozone * depth.z);
}
#endif
