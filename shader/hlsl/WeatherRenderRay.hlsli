#ifndef WEATHER_RENDER_RAY_HLSLI
#define WEATHER_RENDER_RAY_HLSLI
// Inverse of the jittered camera-relative view-projection. All output points
// are in metres relative to the observer; translation never enters FP32 matrix arithmetic.
bool WeatherBuildRay(float2 uv, float reverseDepth, float4x4 inverseViewProjection, bool orthographic,
                     float metersPerUnit, out float3 origin, out float3 direction, out float distanceMeters)
{
    origin = 0; direction = float3(0, 0, 1); distanceMeters = 0;
    float2 ndc = uv * float2(2, -2) + float2(-1, 1);
    float4 nearPoint = mul(float4(ndc, 1, 1), inverseViewProjection);
    float4 middlePoint = mul(float4(ndc, 0.5f, 1), inverseViewProjection);
    if (abs(nearPoint.w) < 1e-10f || abs(middlePoint.w) < 1e-10f || !(metersPerUnit > 0))
        return false;
    float3 nearPosition = nearPoint.xyz / nearPoint.w;
    float3 middlePosition = middlePoint.xyz / middlePoint.w;
    float3 vector = orthographic ? middlePosition - nearPosition : nearPosition;
    float lengthSq = dot(vector, vector);
    if (!(lengthSq > 1e-16f) || !isfinite(lengthSq))
        return false;
    direction = vector * rsqrt(lengthSq);
    origin = orthographic ? nearPosition * metersPerUnit : 0.0f;
    distanceMeters = 24000.0f;
    if (reverseDepth > 0.0f || orthographic)
    {
        float4 endpoint = mul(float4(ndc, saturate(reverseDepth), 1), inverseViewProjection);
        if (abs(endpoint.w) > 1e-10f)
        {
            float3 endPosition = endpoint.xyz / endpoint.w * metersPerUnit;
            float d = dot(endPosition - origin, direction);
            if (isfinite(d)) distanceMeters = clamp(d, 0.0f, distanceMeters);
        }
    }
    return all(isfinite(origin)) && all(isfinite(direction));
}
#endif
