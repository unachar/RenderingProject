#ifndef NEURAL_DISPLACEMENT_INCLUDED
#define NEURAL_DISPLACEMENT_INCLUDED

#define NEURAL_DISPLACEMENT_FLAG 8u
#define NEURAL_DISPLACEMENT_SIDE 4
#define NEURAL_DISPLACEMENT_STEP_MIN (1.0f / 4096.0f)
#define NEURAL_DISPLACEMENT_STEP_MAX (1.0f / 64.0f)

#ifndef __cplusplus
// The hidden features are separable cosines. Take their forward differences
// analytically to avoid subtracting nearly equal heights at small footprints.
float2 EvaluateNeuralDisplacement(float4 weights[NEURAL_DISPLACEMENT_SIDE], float2 uv, float step)
{
    const float4 frequency = float4(0, 1, 2, 3) * 3.14159265358979f;
    const float4 halfStep = frequency * (step * 0.5f);
    const float4 scale = (-2.0f / step) * sin(halfStep);
    const float4 u = cos(uv.x * frequency);
    const float4 v = cos(uv.y * frequency);
    const float4 du = scale * sin(uv.x * frequency + halfStep);
    const float4 dv = scale * sin(uv.y * frequency + halfStep);
    float2 gradient = 0;
    [unroll] for (uint y = 0; y < NEURAL_DISPLACEMENT_SIDE; ++y)
    {
        gradient += float2(dot(weights[y], du) * v[y], dot(weights[y], u) * dv[y]);
    }
    return gradient;
}
#endif

#endif
