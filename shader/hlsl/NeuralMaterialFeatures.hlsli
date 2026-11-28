#ifndef NEURAL_MATERIAL_FEATURES
#define NEURAL_MATERIAL_FEATURES

#define NM_FEATURES 16
#define NM_PLANES 4
#define NM_PROGRAM_FLAG 4u

#ifndef __cplusplus
void NeuralMaterialFeatures(float2 uv, out float basis[NM_FEATURES])
{
    float4 frequency = float4(0, 1, 2, 3) * 3.14159265358979;
    float4 u = cos(uv.x * frequency);
    float4 v = cos(uv.y * frequency);
    [unroll]
    for (uint i = 0; i < NM_FEATURES; ++i)
        basis[i] = u[i % 4] * v[i / 4];
}
#endif

#endif
