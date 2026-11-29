#ifndef NEURAL_RAY_SAMPLING_INCLUDED
#define NEURAL_RAY_SAMPLING_INCLUDED

// Trained on the eight disk taps with synthetic straight and curved blockers.
// Input: angular emitter size, grazing angle, and unanimous outer visibility.
bool PredictUniformShadowInterior(float3 features)
{
    const float3 hidden = max(0, float3(
        dot(features, float3(-.299518, .206589, .752883)) + .489570,
        dot(features, float3(-1.067553, -.127358, 1.399992)) + 1.054840,
        dot(features, float3(.749648, -.019741, -.622473)) - .125130));
    const float logit = dot(hidden, float3(.660158, 1.484128, -.540167)) + 1.769845;
    return logit >= 3.48; // sigmoid(logit) >= .97
}

// Trained to estimate reflected lobe overlap under synthetic reprojection error.
// Input: roughness, motion, maximum normal deviation, and maximum depth residual.
float PredictReflectionHistoryConfidence(float4 features)
{
    const float3 hidden = max(0, float3(
        dot(features, float4(.334388, .192079, .204931, .327664)) - .348878,
        dot(features, float4(-.981712, .149921, .185715, .253033)) + .369659,
        dot(features, float4(.968939, -.303189, -.379702, -.564629)) + .310972));
    return saturate(dot(hidden, float3(.364233, -.785168, .669472)) + .264517);
}

// Learned from simulated changes in tile visibility and reprojection motion.
// Input: observed light coverage, motion, and the fraction of occupied hash bits.
float PredictLightGuideConfidence(float3 features)
{
    const float2 hidden = max(0, float2(
        dot(features, float3(.641966, -.792043, -.565131)) + .385203,
        dot(features, float3(-.246377, .604287, .218613)) - .249664));
    return saturate(dot(hidden, float2(.597768, -.422907)) + .223187);
}

#endif
