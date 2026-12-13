#ifndef RP_THIN_FILM_HLSLI
#define RP_THIN_FILM_HLSLI

// GBuffer Shadow.a: upper 3 bits = model; remaining 5 bits = thickness / 25 nm.
// Preserve the separate macroscopic glass IOR and optical path thickness.
static const uint kShadingThinFilmLowIor = 6u;
static const uint kShadingThinFilmHighIor = 7u;

// Airy reflectance for real refractive indices. Evaluate |(a + b exp(i delta)) /
// (1 + ab exp(i delta))|^2 without complex arithmetic, for one polarization.
float3 ThinFilmAiry(float ambient, float film, float3 substrate, float3 phaseCos)
{
    float a = (ambient - film) / (ambient + film);
    float3 b = (film - substrate) / (film + substrate);
    float3 ab = a * b;
    float3 interference = 2.0f * ab * phaseCos;
    return saturate((a * a + b * b + interference) / max(1.0f + ab * ab + interference, 1.0e-7f));
}

// RGB approximation of Science::Spectral::ThinFilmReflectanceAtAngle. Each F0
// channel gives an equivalent lossless substrate index, not a measured metal nk.
float3 ThinFilmReflectance(float3 baseF0, float cosine, float thicknessNm, float filmIor)
{
    if (!all(isfinite(baseF0)))
        return 0.04f;
    if (!all(isfinite(float3(cosine, thicknessNm, filmIor))) || thicknessNm <= 0.0f || filmIor <= 1.0f)
        return baseF0;

    float3 root = sqrt(saturate(baseF0));
    float3 substrate = (1.0f + root) / max(1.0f - root, 0.0001f);
    float3 substrate2 = substrate * substrate;
    float cosIn = saturate(cosine);
    float sin2 = 1.0f - cosIn * cosIn;
    float film2 = filmIor * filmIor;
    float filmNormal = sqrt(max(film2 - sin2, 0.0f));
    float3 substrateNormal = sqrt(max(substrate2 - sin2, 0.0f));
    float3 phaseCos = cos((12.56637061436f * thicknessNm * filmNormal) / float3(610.0f, 550.0f, 460.0f));
    float3 rs = ThinFilmAiry(cosIn, filmNormal, substrateNormal, phaseCos);
    float3 rp = ThinFilmAiry(cosIn, filmNormal / film2, substrateNormal / substrate2, phaseCos);
    return 0.5f * (rs + rp);
}

// Evaluate at the mirror direction once per surface, NOT per light. Invert
// Schlick at that angle to get a bounded effective F0 shared by GGX, DFG and LTC.
// Clamp only the inversion angle: Schlick itself still converges to 1 at grazing.
float3 ThinFilmEffectiveF0(float3 baseF0, float NdotV, uint model, float strength)
{
    [branch] if (model != kShadingThinFilmLowIor && model != kShadingThinFilmHighIor)
        return baseF0;
    if (!all(isfinite(float2(NdotV, strength))) || strength <= 0.0f)
        return baseF0;

    float cosine = clamp(NdotV, 0.05f, 1.0f);
    float filmIor = model == kShadingThinFilmLowIor ? 1.33f : 2.0f;
    float3 airy = ThinFilmReflectance(baseF0, cosine, saturate(strength) * 775.0f, filmIor);
    float x = 1.0f - cosine;
    float x2 = x * x;
    float grazing = x2 * x2 * x;
    return saturate((airy - grazing) / (1.0f - grazing));
}

#endif
