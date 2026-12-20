// Test-only group-shared candidate. This file is not an engine entry.
Texture2D<float> InputDepth : register(t0);
Texture2D<float4> InputNormal : register(t1);
RWTexture2D<float> OutOcclusion : register(u0);

cbuffer ScreenSpaceConstants : register(b0)
{
    float4x4 InvViewProjection;
    uint2 FullExtent;
    uint2 DeinterleavedExtent;
    float4 EffectParams;
    uint4 FeatureFlags;
};

float3 ReconstructWorldPosition(float2 uv, float depth)
{
    float2 ndc = float2(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f);
    float4 world = mul(float4(ndc, depth, 1.0f), InvViewProjection);
    return world.xyz / max(abs(world.w), 1e-6f);
}

// The central world positions are already needed for distance fade. Nearby AO
// taps in the same group reuse them; taps outside the group still use full depth.
groupshared float4 GroupSurface[64];
[numthreads(8, 8, 1)] void main(uint3 dispatchThreadId : SV_DispatchThreadID, uint3 lane : SV_GroupThreadID) {
    uint2 pixel = dispatchThreadId.xy;
    bool validPixel = all(pixel < FullExtent);
    float centerDepth = validPixel ? InputDepth.Load(int3(pixel, 0)) : 0.0f;
    float2 invExtent = rcp(max((float2)FullExtent, float2(1.0f, 1.0f)));
    float2 centerUv = ((float2)pixel + 0.5f) * invExtent;
    float3 centerWorld = 0.0f;
    if (validPixel && !(centerDepth <= 0.0f))
        centerWorld = ReconstructWorldPosition(centerUv, centerDepth);
    GroupSurface[lane.y * 8u + lane.x] = float4(centerWorld, centerDepth);
    GroupMemoryBarrierWithGroupSync();
    if (!validPixel)
        return;
    if (centerDepth <= 0.0f)
    {
        OutOcclusion[pixel] = 1.0f;
        return;
    }

    float3 rightWorld = ReconstructWorldPosition(centerUv + float2(invExtent.x, 0.0f), centerDepth);
    float pixelWorldSize = length(rightWorld - centerWorld);

    float aoRadius = max(EffectParams.x, 0.1f);
    // 1 画素のワールド幅が AO 半径を超える遠景では、画面空間 AO がサブピクセルの縁で
    // ちらつくため滑らかにフェードアウトする。
    float distanceFade = 1.0f - smoothstep(aoRadius * 0.55f, aoRadius * 1.85f, pixelWorldSize);
    if (distanceFade <= 0.001f)
    {
        OutOcclusion[pixel] = 1.0f;
        return;
    }

    float3 normal = normalize(InputNormal.Load(int3(pixel, 0)).xyz * 2.0f - 1.0f);
    static const int2 directions[8] = {int2(1, 0),  int2(1, 1),   int2(0, 1),  int2(-1, 1),
                                       int2(-1, 0), int2(-1, -1), int2(0, -1), int2(1, -1)};
    float coveredSectors = 0.0f;
    float accumulatedOcclusion = 0.0f;
    uint rotation = ((pixel.x ^ pixel.y) + (pixel.x >> 3u)) & 7u;
    int stepPixels = max((int)round(EffectParams.x * 2.0f), 1);
    float worldMaxRange = aoRadius * 2.4f;
    float worldMinDist = max(pixelWorldSize * 0.35f, 0.01f);

    [unroll] for (uint directionIndex = 0u; directionIndex < 8u; ++directionIndex)
    {
        int2 direction = directions[(directionIndex + rotation) & 7u];
        float directionalOcclusion = 0.0f;
        [unroll] for (uint stepIndex = 1u; stepIndex <= 3u; ++stepIndex)
        {
            int2 samplePixel = int2(pixel) + direction * (int)stepIndex * stepPixels;
            samplePixel = clamp(samplePixel, int2(0, 0), int2(FullExtent) - 1);
            uint2 local = uint2(samplePixel) - (pixel - lane.xy);
            float3 sampleWorld;
            [branch] if (all(local < 8u))
            {
                float4 cached = GroupSurface[local.y * 8u + local.x];
                if (cached.w <= 0.0f)
                    continue;
                sampleWorld = cached.xyz;
            }
            else
            {
                float sampleDepth = InputDepth.Load(int3(samplePixel, 0));
                if (sampleDepth <= 0.0f)
                    continue;
                float2 sampleUv = ((float2)samplePixel + 0.5f) * invExtent;
                sampleWorld = ReconstructWorldPosition(sampleUv, sampleDepth);
            }
            float3 delta = sampleWorld - centerWorld;
            float dist = length(delta);
            if (dist <= worldMinDist || dist >= worldMaxRange)
            {
                continue;
            }
            float rangeWeight = 1.0f - smoothstep(aoRadius * 0.35f, worldMaxRange, dist);
            float elevation = dot(delta / dist, normal);
            float horizon = smoothstep(0.10f, 0.58f, elevation) * rangeWeight;
            directionalOcclusion = max(directionalOcclusion, horizon);
        }
        // 二値ビット判定によるカメラ移動時のフリッカーを避け、連続的なセクター被覆率を使う。
        coveredSectors += smoothstep(0.04f, 0.18f, directionalOcclusion);
        accumulatedOcclusion += directionalOcclusion;
    }

    float sectorRatio = coveredSectors / 8.0f;
    float horizonStrength = accumulatedOcclusion / 8.0f;
    float occlusion = saturate(sectorRatio * 0.55f + horizonStrength * 0.45f) * distanceFade;
    float visibility = 1.0f - occlusion;
    OutOcclusion[pixel] = pow(saturate(visibility), EffectParams.y);
}
