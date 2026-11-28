#include "../hlsl/NeuralMaterialFeatures.hlsli"

struct TrainerSettings
{
    uint step;
    uint resolution;
    float learningRate;
    uint unused;
};

ConstantBuffer<TrainerSettings> settings : register(b0);
StructuredBuffer<float4> reference : register(t0);
RWStructuredBuffer<float4> model : register(u0);

struct Weights : IDifferentiable
{
    float4 coefficients[NM_FEATURES];
};

[Differentiable]
float fit(Weights weights, no_diff float basis[NM_FEATURES], no_diff float4 target)
{
    float4 prediction = 0;
    [ForceUnroll]
    for (uint i = 0; i < NM_FEATURES; ++i)
        prediction += weights.coefficients[i] * basis[i];
    float4 residual = prediction - target;
    return dot(residual, residual) * 0.25;
}

groupshared float4 gradients[NM_FEATURES][32];
groupshared float losses[32];

[shader("compute")]
[numthreads(32, 1, 1)]
void train(uint plane : SV_GroupID, uint lane : SV_GroupIndex)
{
    const uint count = settings.resolution * settings.resolution;
    uint sampleIndex = (settings.step * 32 + lane) * 0x9e3779b9u;
    sampleIndex ^= sampleIndex >> 16;
    sampleIndex %= count;
    uint2 pixel = uint2(sampleIndex % settings.resolution, sampleIndex / settings.resolution);
    // The odd checkerboard remains exclusively for validation.
    pixel.x = (pixel.x & ~1u) | (pixel.y & 1u);
    float basis[NM_FEATURES];
    NeuralMaterialFeatures((float2(pixel) + 0.5) / float(settings.resolution), basis);
    float4 target = reference[plane * count + pixel.y * settings.resolution + pixel.x];
    Weights weights = {};
    if (settings.step != 0)
    {
        [ForceUnroll]
        for (uint i = 0; i < NM_FEATURES; ++i)
            weights.coefficients[i] = model[plane * NM_FEATURES + i];
    }
    var pair = diffPair(weights);
    bwd_diff(fit)(pair, basis, target, 1.0);
    losses[lane] = fit(weights, basis, target);
    [ForceUnroll]
    for (uint i = 0; i < NM_FEATURES; ++i)
        gradients[i][lane] = pair.d.coefficients[i];
    GroupMemoryBarrierWithGroupSync();

    if (lane < NM_FEATURES)
    {
        float4 sum = 0;
        for (uint i = 0; i < 32; ++i)
            sum += gradients[lane][i];
        model[plane * NM_FEATURES + lane] = weights.coefficients[lane] -
            clamp(sum / 32.0, -8.0, 8.0) * settings.learningRate;
    }
    if (lane == 0)
    {
        float loss = 0;
        for (uint i = 0; i < 32; ++i)
            loss += losses[i];
        model[NM_PLANES * NM_FEATURES + plane] = float4(loss / 32.0, 0, 0, 0);
    }
}
