#define SHADER_POSTPROCESS
#include "common.hlsl"

Texture2D<float> DepthTexture : register(t2);
SamplerState PointSampler : register(s0);

cbuffer VelocityConstants : register(b4)
{
    float4x4 PrevViewProjection; // Camera-relative clip-to-previous-clip reprojection matrix
    float2 RcpVelocitySize;
    float DepthIndependent; // Root constant 18: exact, finite reprojection test at draw setup
    float VelocityPadding;
};

float4 EncodeVelocity(float2 velocity)
{
    float2 displayVelocity = sign(velocity) * saturate(sqrt(abs(velocity) * 100.0f));
    return float4(displayVelocity * 0.5f + 0.5f, velocity);
}

float4 main(PSInputPostProcess input) : SV_Target
{
    // Only clip XY/W contribute to velocity. For this draw, the finite depth
    // attachment cannot affect any of them if their Z coefficients are exact
    // signed zeros (e.g. a perspective camera turning in place). Never apply
    // an epsilon: even tiny camera translations can move near-field pixels.
    float depth = 0.0f;
    [branch]
    if (DepthIndependent == 0.0f)
    {
        depth = DepthTexture.SampleLevel(PointSampler, input.TexCoord, 0);
    }
    float2 ndc = input.TexCoord * float2(2.0f, -2.0f) + float2(-1.0f, 1.0f);
    float sampleDepth = max(depth, 0.0f);
    float4 previousClip = mul(float4(ndc, sampleDepth, 1.0f), PrevViewProjection);
    if (previousClip.w <= 0.00001f)
    {
        return EncodeVelocity(0.0f);
    }

    float2 previousNdc = previousClip.xy / previousClip.w;
    float2 previousUv = previousNdc * float2(0.5f, -0.5f) + 0.5f;
    return EncodeVelocity(input.TexCoord - previousUv);
}
