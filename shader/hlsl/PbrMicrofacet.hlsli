#ifndef PBR_MICROFACET_INCLUDED
#define PBR_MICROFACET_INCLUDED

// alpha2 = roughness^4。呼び出し側で roughness を [0.04, 1] に制限する。
float PbrGgxDistribution(float noH, float alpha2)
{
    float d = (1.0f - noH * noH) + alpha2 * noH * noH;
    return alpha2 / (3.14159265359f * d * d);
}

float PbrSmithRoot(float cosine, float alpha2)
{
    return sqrt(alpha2 + (1.0f - alpha2) * cosine * cosine);
}

float PbrSmithVisibility(float noV, float noL, float alpha2, float viewRoot)
{
    return 0.5f / max(noL * viewRoot + noV * PbrSmithRoot(noL, alpha2), 1e-6f);
}
#endif
