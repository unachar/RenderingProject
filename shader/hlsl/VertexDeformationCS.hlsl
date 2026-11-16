#include "noise.hlsl"

ByteAddressBuffer BaseVertices : register(t0);
Texture2D<float> HeightMap : register(t1);
SamplerState HeightSampler : register(s0);
RWByteAddressBuffer CurrentVertices : register(u0);
RWByteAddressBuffer PreviousVertices : register(u1);

struct MotionData
{
    float4 AmplitudeAndPhase;
    float4 Parameters;
};

cbuffer DeformationConstants : register(b0)
{
    MotionData Current;
    MotionData Previous;
    uint4 Geometry;
    float4 Displacement;
    float4 DisplacementPrevious;
};

float3 SpatialOffset(float3 position, MotionData motion, bool rest)
{
    float phase = rest ? 0 : motion.AmplitudeAndPhase.w;
    float frequency = motion.Parameters.x;
    float3 phases =
        float3(position.y * 0.73f + position.z, position.x + position.z * 0.61f, position.x * 0.83f + position.y) *
        frequency;
    int method = int(motion.Parameters.z);
    if (method == 0)
    {
        return sin(phases + phase);
    }
    if (method == 1)
    {
        return float3(cos(phases.y + phase), sin(phases.x + phase), sin(phases.z + phase));
    }
    float time = rest ? 0 : motion.Parameters.y;
    uint seed = asuint(motion.Parameters.w);
    return float3(DeformationNoise::Perlin(float2(position.y + time, position.z + 11.2f), frequency, seed),
                  DeformationNoise::Perlin(float2(position.x + time, position.z + 37.9f), frequency, seed),
                  DeformationNoise::Perlin(float2(position.x + 93.1f, position.y + time), frequency, seed));
}

float3 DeformPosition(float3 position, MotionData motion)
{
    return position + motion.AmplitudeAndPhase.xyz *
                          (SpatialOffset(position, motion, false) - SpatialOffset(position, motion, true));
}

float3 DeformNormal(float3 position, float3 normal, MotionData motion)
{
    normal = dot(normal, normal) > 1e-16f ? normalize(normal) : float3(0, 1, 0);
    float3 axis = abs(normal.y) > 0.9f ? float3(1, 0, 0) : float3(0, 1, 0);
    float3 tangent = normalize(cross(axis, normal));
    float3 bitangent = cross(normal, tangent);
    float stepSize = 0.001f / max(1.0f, motion.Parameters.x);
    float3 deltaT =
        DeformPosition(position + tangent * stepSize, motion) - DeformPosition(position - tangent * stepSize, motion);
    float3 deltaB = DeformPosition(position + bitangent * stepSize, motion) -
                    DeformPosition(position - bitangent * stepSize, motion);
    float3 transformed = cross(deltaT, deltaB);
    return dot(transformed, transformed) > 1e-16f ? normalize(transformed) : normal;
}

float3 PlaneSubdivisionWeights(uint faceIndex, uint corner, uint grid)
{
    uint row = 0;
    uint rowTriangles = 2 * grid - 1;
    while (faceIndex >= rowTriangles)
    {
        faceIndex -= rowTriangles;
        rowTriangles -= 2;
        ++row;
    }
    uint2 coordinate = uint2(row, faceIndex / 2);
    if ((faceIndex & 1u) != 0)
    {
        coordinate += uint2(corner != 2, corner != 0);
    }
    else
    {
        coordinate += uint2(corner == 1, corner == 2);
    }
    const float2 weights = float2(coordinate) / grid;
    return float3(1 - weights.x - weights.y, weights);
}

[numthreads(64, 1, 1)] void main(uint3 group : SV_GroupID, uint thread : SV_GroupIndex) {
    uint vertex = (group.x + group.y * 65535u) * 64u + thread;
    if (vertex >= Geometry.x)
    {
        return;
    }
    uint address = vertex * Geometry.y;
    uint source = address;
    float3 weights = float3(1, 0, 0);
    if (Geometry.w > 1)
    {
        const uint trianglesPerFace = Geometry.w * Geometry.w;
        const uint faceIndex = vertex / 3;
        source = (faceIndex / trianglesPerFace) * 3 * Geometry.y;
        weights = PlaneSubdivisionWeights(faceIndex % trianglesPerFace, vertex % 3, Geometry.w);
    }
    float3 position = asfloat(BaseVertices.Load3(source));
    float3 normal = asfloat(BaseVertices.Load3(source + 12));
    float2 uv = asfloat(BaseVertices.Load2(source + 24));
    if (Geometry.w > 1)
    {
        const uint b = source + Geometry.y;
        const uint c = b + Geometry.y;
        position = position * weights.x + asfloat(BaseVertices.Load3(b)) * weights.y +
                   asfloat(BaseVertices.Load3(c)) * weights.z;
        normal = normal * weights.x + asfloat(BaseVertices.Load3(b + 12)) * weights.y +
                 asfloat(BaseVertices.Load3(c + 12)) * weights.z;
        uv = uv * weights.x + asfloat(BaseVertices.Load2(b + 24)) * weights.y +
             asfloat(BaseVertices.Load2(c + 24)) * weights.z;
    }
    float3 currentPosition = DeformPosition(position, Current);
    float3 previousPosition = DeformPosition(position, Previous);
    float3 currentNormal = DeformNormal(position, normal, Current);
    float3 previousNormal = DeformNormal(position, normal, Previous);
    if (Geometry.z != 0)
    {
        const float height = HeightMap.SampleLevel(HeightSampler, uv + Displacement.yz, 0);
        const float previousHeight = HeightMap.SampleLevel(HeightSampler,
            uv + float2(Displacement.w, DisplacementPrevious.x), 0);
        currentPosition += currentNormal * (Displacement.x * height);
        previousPosition += previousNormal * (Displacement.x * previousHeight);
    }
    CurrentVertices.Store3(address, asuint(currentPosition));
    CurrentVertices.Store3(address + 12, asuint(currentNormal));
    PreviousVertices.Store3(address, asuint(previousPosition));
    PreviousVertices.Store3(address + 12, asuint(previousNormal));
    const uint4 color = BaseVertices.Load4(source + 32);
    CurrentVertices.Store2(address + 24, asuint(uv));
    PreviousVertices.Store2(address + 24, asuint(uv));
    CurrentVertices.Store4(address + 32, color);
    PreviousVertices.Store4(address + 32, color);
}
