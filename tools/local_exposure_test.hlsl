// WARP fixture: four 32-pixel tiles plus a partial tile, half-rate histogram.
// The guide reconstruction and gain are the production HLSL.
static const uint kHistogramBins = 64;
groupshared uint SharedHistogram[kHistogramBins];
RWStructuredBuffer<float> ExposureState : register(u0);
RWStructuredBuffer<float4> Output : register(u1);
static const float4 ExposureParams = float4(-10, 16, 0, 2.5);
cbuffer Params : register(b0)
{
    float4 LocalExposureParams;
    uint Pattern;
};
#include "../shader/hlsl/LocalExposure.hlsli"

float Scene(uint x)
{
    if (Pattern == 0) return 0.18;
    if (Pattern == 1) return x < 57 ? 0.008 : 6.0;
    if (Pattern == 2) return x == 64 ? 400.0 : 0.18;
    if (Pattern == 3) return x == 64 ? 0.0 : 0.18;
    // Same center pixel, two different neighborhoods.
    if (Pattern == 4) return x == 48 ? 0.05 : 0.08;
    return 0.05;
}

[numthreads(16, 16, 1)]
void Build(uint3 id : SV_DispatchThreadID, uint3 group : SV_GroupID, uint index : SV_GroupIndex)
{
    if (index < kHistogramBins) SharedHistogram[index] = 0;
    GroupMemoryBarrierWithGroupSync();
    if (id.x * 2 < 131)
    {
        float y = Scene(id.x * 2);
        uint bin = y > 1e-6 ? 1 + uint(saturate((log2(y) + 10) / 16) * 62) : 0;
        InterlockedAdd(SharedHistogram[bin], 1);
    }
    GroupMemoryBarrierWithGroupSync();
    if (index == 0 && LocalExposureParams.z > 0)
        StoreLocalExposureTile(group.xy);
}

[numthreads(1, 1, 1)]
void Probe(uint3 id : SV_DispatchThreadID)
{
    float y = Scene(id.x);
    float3 color = y * float3(1.5, 0.9, 0.5);
    float gain = LocalExposureGain(id.xy, color);
    Output[id.x] = float4(color * gain, gain);
}
