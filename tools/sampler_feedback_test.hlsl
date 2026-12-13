// Tier 0.9: full-chain SRV, unclamped feedback, point/clamp sampler.
// The host checks the decoded addresses and queues the exact tile uploads
// before setting detailedReady. Never sample a requested but absent tile.
Texture2D<float4> material : register(t0);
FeedbackTexture2D<SAMPLER_FEEDBACK_MIN_MIP> demand : register(u0);
SamplerState pointClamp : register(s0);
RWStructuredBuffer<uint> samples : register(u1);
cbuffer Pass : register(b0)
{
    uint detailedReady;
};

// Repeat each tap across a full group. This exercises duplicate requests
// and avoids inactive lanes contributing a spurious (0,0) request on WARP.
[numthreads(32, 1, 1)]
void main(uint lane : SV_GroupIndex)
{
    uint index = lane % 3;
    const float2 uv[] = { float2(0.1875, 0.3125), float2(0.9375, 0.9375), float2(0.5625, 0.5625) };
    demand.WriteSamplerFeedbackLevel(material, pointClamp, uv[index], float(index));
    float safeLevel = detailedReady ? float(index) : 2.0;
    if (lane < 3)
        samples[index] = uint(round(255.0 * material.SampleLevel(pointClamp, uv[index], safeLevel).r));
}
