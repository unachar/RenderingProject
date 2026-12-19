#include "UnifiedFieldOpticalTexture.hlsli"

cbuffer Controls : register(b0)
{
    float4 Low;
    float4 High;
    uint4 ShapeCount;
};
StructuredBuffer<uint2> OpticalPacked : register(t0);
StructuredBuffer<float4> Queries : register(t1);
Texture3D<float4> OpticalTexture : register(t2);
SamplerState LinearClamp : register(s0);
RWStructuredBuffer<float4> Results : register(u0);

float4 MixWithExistingFroxel(float4 value, float mixValue)
{
    return UnifiedOpticalAddToFroxel(mixValue * float4(.125f, .25f, .5f, .0625f), value);
}

[numthreads(64, 1, 1)]
void ProbePacked(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= ShapeCount.w)
        return;
    const float4 p = Queries[id.x];
    Results[id.x] = MixWithExistingFroxel(
        UnifiedOpticalSamplePacked(OpticalPacked, p.xyz, Low.xyz, High.xyz, ShapeCount.xyz), p.w);
}

[numthreads(64, 1, 1)]
void ProbeTexture(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= ShapeCount.w)
        return;
    const float4 p = Queries[id.x];
    Results[id.x] = MixWithExistingFroxel(
        UnifiedOpticalSampleTexture(OpticalTexture, LinearClamp, p.xyz, Low.xyz, High.xyz, ShapeCount.xyz), p.w);
}
