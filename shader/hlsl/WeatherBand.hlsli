// World-anchored compact precipitation bands. Input positions are relative to the CPU
// observer in world metres, NOT camera-space or absolute floats. See WeatherField::Snapshot.
#ifndef RP_WEATHER_BAND_HLSLI
#define RP_WEATHER_BAND_HLSLI

float WeatherRainBandPhase(float2 relativeXZ, float4 fieldA, float4 fieldB)
{
    float2 axis = fieldA.xy;
    float side = dot(relativeXZ, float2(-axis.y, axis.x)) * fieldA.z;
    float bend = .13 * sin(side * 1.5707963267948966 + fieldB.y) +
                 .045 * sin(side * 3.6959913571644626 + fieldB.z);
    return fieldB.x + dot(relativeXZ, axis) * (fieldA.z / 3.0) + bend;
}

// x: compact support half width; y: centre offset within the nearest cell.
float2 WeatherRainBandShape(uint absoluteCell, uint seed)
{
    uint state = (seed + absoluteCell * 747796405u) * 2891336453u + 277803737u;
    uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 747796405u;
    uint bits = word ^ (word >> 22u);
    return float2(.21 + .10 * float(bits >> 16u) / 65535.0,
                  .14 * (float(bits & 65535u) / 65535.0 - .5));
}

float WeatherRainBandWeight(float2 relativeXZ, float4 fieldA, float4 fieldB, uint2 identity)
{
    if (fieldA.z <= 0) return 0;
    float phase = WeatherRainBandPhase(relativeXZ, fieldA, fieldB);
    float nearest = floor(phase + .5);
    float2 shape = WeatherRainBandShape(identity.y + asuint(int(nearest)), identity.x);
    float t = saturate((shape.x - abs((phase - nearest) - shape.y)) / (.70 * shape.x));
    return t * t * (3.0 - 2.0 * t);
}

float WeatherRainBandAmount(float2 relativeXZ, float4 fieldA, float4 fieldB, uint2 identity)
{
    return fieldA.w * WeatherRainBandWeight(relativeXZ, fieldA, fieldB, identity);
}
#endif
