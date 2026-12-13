#include "../shader/hlsl/ThinFilm.hlsli"
RWStructuredBuffer<float4> Results : register(u0);

// X: all 32 thickness codes at both film indices. Y: incident angle sweep.
[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    const float3 f0 = float3(0.04f, 0.25f, 0.81f);
    uint model = 6u + id.x / 32u;
    float strength = (id.x & 31u) / 31.0f;
    float cosine = id.y / 7.0f;
    float3 applied = ThinFilmEffectiveF0(f0, cosine, model, strength);
    float3 airy = ThinFilmReflectance(f0, cosine, strength * 775.0f, model == 6u ? 1.33f : 2.0f);

    // Disabled models, zero thickness, invalid index/inputs: preserve uncoated F0.
    float nanValue = asfloat(0x7fc00000u);
    bool valid = all(ThinFilmEffectiveF0(f0, cosine, id.x % 6u, strength) == f0)
        && all(ThinFilmEffectiveF0(f0, cosine, model, 0.0f) == f0)
        && all(ThinFilmEffectiveF0(f0, nanValue, model, strength) == f0)
        && all(ThinFilmEffectiveF0(f0, cosine, model, asfloat(0x7f800000u)) == f0)
        && all(ThinFilmReflectance(f0, cosine, 300.0f, 0.0f) == f0)
        && all(ThinFilmReflectance(f0, cosine, 300.0f, nanValue) == f0)
        && all(ThinFilmReflectance(f0, cosine, 0.0f, 1.33f) == f0);
    uint index = (id.y * 64u + id.x) * 2u;
    Results[index] = float4(airy, valid ? 1.0f : 0.0f);
    Results[index + 1] = float4(applied, 1.0f);
}
