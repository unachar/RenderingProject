#if defined(RP_SSGI_SOURCE_GEOMETRY)
Texture2D<float> SsgiFullDepth : register(t0);
Texture2D<float4> SsgiFullNormal : register(t1);
#else
Texture2DArray<float> DeinterleavedDepth : register(t0);
Texture2DArray<float4> DeinterleavedNormal : register(t1);
#endif
Texture2DArray<float4> DeinterleavedLighting : register(t2);
#if !defined(RP_SSGI_LOCAL_ORDER)
StructuredBuffer<uint> RayOrder : register(t3);
#endif
#if defined(RP_SSGI_DIRECT)
RWTexture2D<float4> OutIndirect : register(u0);
#else
RWTexture2DArray<float4> OutIndirect : register(u0);
#endif

SamplerState LinearClampSampler : register(s0);

cbuffer ScreenSpaceConstants : register(b0)
{
    float4x4 InvViewProjection;
    uint2 FullExtent;
    uint2 DeinterleavedExtent;
    float4 EffectParams;
    uint4 FeatureFlags;
};

#if defined(RP_SSGI_LOCAL_ORDER) && !defined(RP_SSGI_IDENTITY_ORDER)
#include "RayBinningCS.hlsl"
#endif

float3 DecodeNormal(float3 value)
{
    return normalize(value * 2.0f - 1.0f);
}

float SsgiGatherDepth(uint2 dePixel, uint slice)
{
#if defined(RP_SSGI_SOURCE_GEOMETRY)
    uint2 p = dePixel * 4u + uint2(slice & 3u, slice >> 2u);
    // The private 16-slice source wrote zero in the padding of an odd extent.
    return all(p < FullExtent) ? SsgiFullDepth.Load(int3(p, 0)) : 0.0f;
#else
    return DeinterleavedDepth.Load(int4(dePixel, slice, 0));
#endif
}

float3 SsgiGatherNormal(uint2 dePixel, uint slice)
{
#if defined(RP_SSGI_SOURCE_GEOMETRY)
    // A center/tap reaches this read only after its depth is positive.
    uint2 p = dePixel * 4u + uint2(slice & 3u, slice >> 2u);
    return SsgiFullNormal.Load(int3(p, 0)).xyz;
#else
    return DeinterleavedNormal.Load(int4(dePixel, slice, 0)).xyz;
#endif
}

void StoreIndirect(uint2 pixel, uint2 dePixel, uint slice, float4 color)
{
#if defined(RP_SSGI_DIRECT)
    // Match SsgiResolveCS, including opaque alpha on background pixels.
    OutIndirect[pixel] = float4(color.rgb, 1.0f);
#else
    OutIndirect[uint3(dePixel, slice)] = color;
#endif
}

#if defined(RP_TILED_DISPATCH)
#define SSGI_ENTRY main2D
#else
#define SSGI_ENTRY main
#endif
#if defined(RP_SSGI_LOCAL_ORDER)
[numthreads(64, 1, 1)] void main(uint3 group : SV_GroupID, uint lane : SV_GroupIndex) {
    uint sourceLane = lane;
#if !defined(RP_SSGI_IDENTITY_ORDER)
    // Padding participates in all collective operations. The identity PSO
    // needs neither a global index stream nor any group memory or barriers.
    BuildLocalRayOrder(group.xy, lane);
    GroupMemoryBarrierWithGroupSync();
    sourceLane = LocalRayOrder[lane];
    if (sourceLane == 0xffffffffu)
    {
        return;
    }
#endif
    uint2 pixel = group.xy * 8u + uint2(sourceLane & 7u, sourceLane >> 3u);
#else
[numthreads(64, 1, 1)] void SSGI_ENTRY(uint3 dispatchThreadId : SV_DispatchThreadID) {
    uint tilesX = (FullExtent.x + 7u) / 8u;
    uint linearIndex = RayOrder[dispatchThreadId.y * (tilesX * 64u) + dispatchThreadId.x];
    if (linearIndex == 0xffffffffu)
    {
        return;
    }
    uint2 pixel = uint2(linearIndex % FullExtent.x, linearIndex / FullExtent.x);
#endif
    if (any(pixel >= FullExtent))
    {
        return;
    }

    uint slice = (pixel.x & 3u) | ((pixel.y & 3u) << 2u);
    uint2 dePixel = pixel >> 2u;
    float centerDepth = SsgiGatherDepth(dePixel, slice);
    bool background = centerDepth <= 0.0f;
    if (background || EffectParams.z == 0.0f)
    {
        // Preserve background alpha in the layered fallback (the direct output is always opaque).
        StoreIndirect(pixel, dePixel, slice, float4(0, 0, 0, background ? 0.0f : 1.0f));
        return;
    }
    float3 normal = DecodeNormal(SsgiGatherNormal(dePixel, slice));

    // Conservative facing bound over all 40 taps. Every accepted toSample
    // has forward Z >= 0.05 and an XY direction of length 1 (up to rounding).
    // At normal.z < -0.999 its unit normal has XY length < 0.04472: even
    // the best aligned tap faces away. Keep a margin from the tangent cone.
    [branch] if (normal.z < -0.999f)
    {
        StoreIndirect(pixel, dePixel, slice, float4(0, 0, 0, 1));
        return;
    }

    float3 indirect = 0.0f;
    float weightSum = 0.0f;
    int2 maxDePixel = int2(DeinterleavedExtent) - 1;
    float rotation = frac(dot(float2(pixel), float2(0.754877666f, 0.569840296f))) * 6.28318530718f;
    float sinBase, cosBase;
    sincos(rotation, sinBase, cosBase);
    // 8 方向（45 度刻み）を 1 回の sincos から構築し、sin/cos の反復計算を省く。
    const float invSqrt2 = 0.70710678118f;
    float2 dir0 = float2(cosBase, sinBase);
    float2 dir1 = float2(cosBase - sinBase, cosBase + sinBase) * invSqrt2;
    float2 directions[8] = {
        dir0,
        dir1,
        float2(-dir0.y, dir0.x),
        float2(-dir1.y, dir1.x),
        -dir0,
        -dir1,
        float2(dir0.y, -dir0.x),
        float2(dir1.y, -dir1.x),
    };
    [unroll] for (uint directionIndex = 0u; directionIndex < 8u; ++directionIndex)
    {
        float2 direction = directions[directionIndex];
        [unroll] for (uint stepIndex = 1u; stepIndex <= 5u; ++stepIndex)
        {
            int2 samplePixel = int2(dePixel) + int2(round(direction * (float)stepIndex));
            samplePixel = clamp(samplePixel, int2(0, 0), maxDePixel);
            float sampleDepth = SsgiGatherDepth(samplePixel, slice);
            if (sampleDepth <= 0.0f)
            {
                continue;
            }
            float depthDelta = sampleDepth - centerDepth;
            float absDepthDelta = abs(depthDelta);
            // 深度差が大きく exp2(-absDepthDelta * 320) が実質 0 のサンプルでは法線・輝度読み取りを省く。
            if (absDepthDelta > 0.06f)
            {
                continue;
            }
            float zForward = max(depthDelta * 180.0f, 0.05f);
            float3 toSample = float3(direction, zForward) * rsqrt(1.0f + zForward * zForward);
            float centerFacing = saturate(dot(normal, toSample));
            if (centerFacing <= 0.0f)
            {
                continue;
            }
            float3 sampleNormal = DecodeNormal(SsgiGatherNormal(samplePixel, slice));
            float zBackward = min(depthDelta * 180.0f, -0.05f);
            float3 fromSample = float3(direction, zBackward) * rsqrt(1.0f + zBackward * zBackward);
            float facing = centerFacing * saturate(dot(sampleNormal, -fromSample));
            if (facing <= 0.0f)
            {
                continue;
            }
            float proximity = exp2(-absDepthDelta * 320.0f) * rcp(1.0f + (float)stepIndex);
            float weight = facing * proximity;
            indirect += DeinterleavedLighting.Load(int4(samplePixel, slice, 0)).rgb * weight;
            weightSum += weight;
        }
    }
    if (weightSum > 1.0e-4f)
    {
        indirect /= weightSum;
    }
    else
    {
        indirect = 0.0f;
    }
    StoreIndirect(pixel, dePixel, slice, float4(max(indirect, 0.0f) * EffectParams.z, 1.0f));
}
