#include "NeuralModelLayout.h"
import NeuralMlp;
import Optimizers;

struct Settings
{
    uint width;
    uint height;
    uint display;
    uint reserved;
    float learningRate;
    float roughness;
    float metallic;
    float lightIntensity;
    float4 baseColor;
    float yaw;
    float pitch;
    float zoom;
    float specularF0;
};

ConstantBuffer<Settings> settings : register(b0);
RWByteAddressBuffer model : register(u0);
RWTexture2D<float4> preview : register(u1);

static const int batchSize = 64;
static const float pi = 3.14159265359;
groupshared float gradients[NEURAL_PARAMETER_COUNT][batchSize];
groupshared float trainingLoss[batchSize];
groupshared float validationLoss[batchSize];
groupshared uint invalidSample[batchSize];

struct AdamMoments : optimizers::IBufferAccessor
{
    RWByteAddressBuffer buffer;
    uint firstWord;

    __init(RWByteAddressBuffer storage, uint offset)
    {
        buffer = storage;
        firstWord = offset;
    }

    float get(uint index)
    {
        return asfloat(buffer.Load(4 * (firstWord + index)));
    }

    void set(uint index, float value)
    {
        buffer.Store(4 * (firstWord + index), asuint(value));
    }
};

MlpParameters readParameters()
{
    MlpParameters parameters;
    [ForceUnroll]
    for (int index = 0; index < NEURAL_PARAMETER_COUNT; ++index)
        parameters.values[index] = asfloat(model.Load(4 * index));
    return parameters;
}

float teacher(float input)
{
    return log2(1.0 + exp2(-12.0 * input));
}

[Differentiable]
float squaredError(MlpParameters parameters, no_diff float input, no_diff float target)
{
    float difference = evaluate(parameters, input) - target;
    return difference * difference;
}

uint hashSample(uint value)
{
    value ^= value >> 16;
    value *= 0x7feb352du;
    value ^= value >> 15;
    value *= 0x846ca68bu;
    return value ^ (value >> 16);
}

[shader("compute")]
[numthreads(batchSize, 1, 1)]
void train(uint lane : SV_GroupIndex)
{
    if (model.Load(4 * NEURAL_INVALID_INDEX) != 0)
        return;

    uint step = model.Load(4 * NEURAL_STEP_INDEX) + 1;
    uint randomBits = hashSample((step * batchSize + lane) ^ 0x6d2b79f5u);
    float jitter = (float(randomBits >> 8) + 0.5) / 16777216.0;
    float u = (float(lane) + jitter) / batchSize;
    // Concentrate samples where both terms contribute to the GGX denominator.
    float input = u * u;
    float heldOut = (float(lane) + 0.5) / batchSize;
    MlpParameters weights = readParameters();
    var parameters = diffPair(weights);
    bwd_diff(squaredError)(parameters, input, teacher(input), 1.0);
    float loss = squaredError(weights, input, teacher(input));
    float validation = squaredError(weights, heldOut, teacher(heldOut));
    bool invalid = !isfinite(loss) || !isfinite(validation);

    [ForceUnroll]
    for (int parameter = 0; parameter < NEURAL_PARAMETER_COUNT; ++parameter)
    {
        float gradient = parameters.d.values[parameter];
        bool finiteGradient = isfinite(gradient);
        gradients[parameter][lane] = finiteGradient ? gradient : 0.0;
        invalid = invalid || !finiteGradient;
    }
    trainingLoss[lane] = loss;
    validationLoss[lane] = validation;
    invalidSample[lane] = invalid ? 1 : 0;
    GroupMemoryBarrierWithGroupSync();

    [unroll]
    for (uint stride = batchSize / 2; stride > 0; stride /= 2)
    {
        if (lane < stride)
        {
            trainingLoss[lane] += trainingLoss[lane + stride];
            validationLoss[lane] += validationLoss[lane + stride];
            invalidSample[lane] |= invalidSample[lane + stride];
        }
        GroupMemoryBarrierWithGroupSync();
    }

    if (invalidSample[0] != 0)
    {
        if (lane == 0)
            model.Store(4 * NEURAL_INVALID_INDEX, 1);
        return;
    }

    if (lane < NEURAL_PARAMETER_COUNT)
    {
        float gradient = 0.0;
        for (int sampleIndex = 0; sampleIndex < batchSize; ++sampleIndex)
            gradient += gradients[lane][sampleIndex];
        gradient = clamp(gradient / batchSize, -1.0, 1.0);

        AdamMoments moment1 = AdamMoments(model, NEURAL_PARAMETER_COUNT);
        AdamMoments moment2 = AdamMoments(model, 2 * NEURAL_PARAMETER_COUNT);
        var optimizer = optimizers::AdamAccessor<AdamMoments>(moment1, moment2, settings.learningRate, 1.0);
        float updated = optimizer.step(weights.values[lane], lane, gradient, float(step));
        model.Store(4 * lane, asuint(clamp(updated, -16.0, 16.0)));
    }
    if (lane == 0)
    {
        model.Store(4 * NEURAL_STEP_INDEX, step);
        model.Store(4 * NEURAL_TRAIN_LOSS_INDEX, asuint(trainingLoss[0] / batchSize));
        model.Store(4 * NEURAL_VALIDATION_LOSS_INDEX, asuint(validationLoss[0] / batchSize));
    }
}

enum Inference
{
    Float32,
    Float16,
    LinAlg
};

#ifdef NEURAL_ENABLE_LINALG
RWByteAddressBuffer packedMatrices : register(u2);
ByteAddressBuffer inferenceMatrices : register(t0);

uint packHalfPair(float low, float high)
{
    return f32tof16(low) | (f32tof16(high) << 16);
}

[shader("compute")]
[numthreads(NEURAL_HIDDEN_WIDTH, 1, 1)]
void packLinAlgWeights(uint row : SV_GroupIndex)
{
    const float weight = asfloat(model.Load(4 * row));
    const float bias = asfloat(model.Load(4 * (NEURAL_HIDDEN_WIDTH + row)));
    uint inputPair = packHalfPair(weight, bias);
    packedMatrices.Store4(NEURAL_INPUT_MATRIX_OFFSET + row * NEURAL_MATRIX_ROW_BYTES, uint4(inputPair, 0, 0, 0));

    // The output layer has one live row. Pad the matrix to the same 8x8 shape.
    uint4 outputRow = 0;
    if (row == 0)
    {
        [ForceUnroll]
        for (int pair = 0; pair < NEURAL_HIDDEN_WIDTH / 2; ++pair)
        {
            int offset = 4 * (2 * NEURAL_HIDDEN_WIDTH + 2 * pair);
            float2 outputWeights = asfloat(model.Load2(offset));
            outputRow[pair] = packHalfPair(outputWeights.x, outputWeights.y);
        }
    }
    packedMatrices.Store4(NEURAL_OUTPUT_MATRIX_OFFSET + row * NEURAL_MATRIX_ROW_BYTES, outputRow);
}

float evaluateLinAlg(float input)
{
    CoopVec<half, NEURAL_HIDDEN_WIDTH> features = CoopVec<half, NEURAL_HIDDEN_WIDTH>(half(0));
    features[0] = half(input);
    features[1] = half(1);
    var hidden = coopVecMatMul<half, NEURAL_HIDDEN_WIDTH, NEURAL_HIDDEN_WIDTH>(
        features, CoopVecComponentType::Float16, inferenceMatrices, NEURAL_INPUT_MATRIX_OFFSET,
        CoopVecComponentType::Float16, CoopVecMatrixLayout::RowMajor, false, NEURAL_MATRIX_ROW_BYTES);
    [ForceUnroll]
    for (int neuron = 0; neuron < NEURAL_HIDDEN_WIDTH; ++neuron)
        hidden[neuron] = max(hidden[neuron], half(0.05) * hidden[neuron]);
    let output = coopVecMatMul<half, NEURAL_HIDDEN_WIDTH, NEURAL_HIDDEN_WIDTH>(
        hidden, CoopVecComponentType::Float16, inferenceMatrices, NEURAL_OUTPUT_MATRIX_OFFSET,
        CoopVecComponentType::Float16, CoopVecMatrixLayout::RowMajor, false, NEURAL_MATRIX_ROW_BYTES);
    float bias = asfloat(model.Load(4 * 3 * NEURAL_HIDDEN_WIDTH));
    return float(output[0]) + bias;
}
#endif

float3 shade<let inference : Inference>(float3 normal, float3 light, bool useNetwork, MlpParameters weights)
{
    float3 view = float3(0, 0, 1);
    float3 halfway = normalize(light + view);
    float noL = saturate(dot(normal, light));
    float noV = saturate(dot(normal, view));
    float noH = saturate(dot(normal, halfway));
    float voH = saturate(dot(view, halfway));
    float roughness = clamp(settings.roughness, 0.04, 1.0);
    float alpha = roughness * roughness;
    float alphaSquared = alpha * alpha;
    float normalFactor = noH * noH;
    // Algebraically the same isotropic GGX NDF used by SurfaceLighting.hlsli.
    float termA = 1.0 - normalFactor;
    float termB = normalFactor * alphaSquared;
    float denominator = termA + termB;
    float referenceD = alphaSquared / max(pi * denominator * denominator, 1e-5);
    float distribution = referenceD;
    if (useNetwork)
    {
        float ratio = abs(log2(max(termA, 1e-16)) - log2(max(termB, 1e-16)));
        if (ratio <= 12.0)
        {
            float prediction;
#ifdef NEURAL_ENABLE_LINALG
            if (inference == Inference::LinAlg)
                prediction = saturate(evaluateLinAlg(ratio / 12.0));
            else
#endif
            if (inference == Inference::Float16)
                prediction = saturate(evaluateHalf(weights, ratio / 12.0));
            else
                prediction = saturate(evaluate(weights, ratio / 12.0));
            float approximateDenominator = max(termA, termB) * exp2(prediction);
            float approximateD = alphaSquared / max(pi * approximateDenominator * approximateDenominator, 1e-5);
            if (isfinite(approximateD))
                distribution = min(referenceD, approximateD);
        }
    }

    float k = (roughness + 1.0) * (roughness + 1.0) / 8.0;
    float geometry = (noL / lerp(k, 1.0, noL)) * (noV / lerp(k, 1.0, noV));
    float3 albedo = saturate(settings.baseColor.rgb);
    float3 f0 = lerp(saturate(settings.specularF0), albedo, saturate(settings.metallic));
    float3 fresnel = lerp(f0, 1.0, pow(1.0 - voH, 5.0));
    float3 diffuse = (1.0 - fresnel) * (1.0 - saturate(settings.metallic)) * albedo / pi;
    float3 specular = distribution * geometry * fresnel / max(4.0 * noV * noL, 1e-5);
    return (diffuse + specular) * (noL * settings.lightIntensity);
}

float3 displayColor(float3 linear)
{
    return pow(saturate(linear / (1.0 + linear)), 1.0 / 2.2);
}

void writePreview<let inference : Inference>(uint2 pixel)
{
    if (pixel.x >= settings.width || pixel.y >= settings.height)
        return;

    float2 uv = (float2(pixel) + 0.5) / float2(settings.width, settings.height);
    bool neural = settings.display == 1;
    if (settings.display == 2)
    {
        neural = uv.x >= 0.5;
        uv.x = frac(uv.x * 2.0);
        uv.y = (uv.y - 0.5) * 2.0 + 0.5;
    }
    float2 local = (uv * 2.0 - 1.0) * float2(1, -1) * settings.zoom;
    if (dot(local, local) >= 1.0)
    {
        preview[pixel] = float4(0.12, 0.13, 0.16, 1);
        return;
    }
    float3 normal = float3(local, sqrt(1.0 - dot(local, local)));
    float3 light = normalize(float3(sin(settings.yaw) * cos(settings.pitch), sin(settings.pitch),
                                    cos(settings.yaw) * cos(settings.pitch) + 0.25));
    bool ready = model.Load(4 * NEURAL_STEP_INDEX) > 0 && model.Load(4 * NEURAL_INVALID_INDEX) == 0;
    MlpParameters weights = {};
    if (inference != Inference::LinAlg && ready && (neural || settings.display == 3))
        weights = readParameters();
    float3 color = shade<inference>(normal, light, neural && ready, weights);
    if (settings.display == 3 && ready)
    {
        float3 prediction = shade<inference>(normal, light, true, weights);
        float3 difference = abs(displayColor(color) - displayColor(prediction));
        float error = saturate(max(difference.r, max(difference.g, difference.b)) * 20.0);
        preview[pixel] = float4(error, error * error * 0.65, 0.05, 1);
        return;
    }
    preview[pixel] = float4(displayColor(color), 1);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void renderPreview(uint2 pixel : SV_DispatchThreadID)
{
    writePreview<Inference::Float32>(pixel);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void renderPreviewHalf(uint2 pixel : SV_DispatchThreadID)
{
    writePreview<Inference::Float16>(pixel);
}

#ifdef NEURAL_ENABLE_LINALG
[shader("compute")]
[numthreads(8, 8, 1)]
void renderPreviewLinAlg(uint2 pixel : SV_DispatchThreadID)
{
    writePreview<Inference::LinAlg>(pixel);
}
#endif
