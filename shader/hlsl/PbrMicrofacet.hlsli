#ifndef PBR_MICROFACET_INCLUDED
#define PBR_MICROFACET_INCLUDED

// alpha2 = roughness^4。呼び出し側で roughness を [0.04, 1] に制限する。
float PbrGgxDistribution(float noH, float alpha2)
{
    float d = (1.0f - noH * noH) + alpha2 * noH * noH;
    return alpha2 / (3.14159265359f * d * d);
}

// Widen the normalized GGX lobe by the small-angle projection of a finite Sun
// and the pixel box onto the half-vector plane. Grazing views widen the lobe
// more in one axis; isotropic roughness inflation would blur the other axis.
float PbrSunSpecularDistribution(float3 N, float3 H, float3 L, float noH, float alpha2,
                                  float3 viewDx, float3 viewDy, float angularRadius)
{
    const float3 T = normalize(cross(abs(N.y) < 0.95f ? float3(0, 1, 0) : float3(1, 0, 0), N));
    const float3 B = cross(N, T);
    const float2 h = float2(dot(H, T), dot(H, B));
    const float2 l = float2(dot(L, T), dot(L, B));
    const float2 dx = float2(dot(viewDx, T), dot(viewDx, B));
    const float2 dy = float2(dot(viewDy, T), dot(viewDy, B));

    // Near the lobe peak, |L+V| is 2 NoL. Bound the linear approximation near
    // the horizon; the existing NoL response still drives lighting to zero.
    const float noL = max(dot(N, L), .01f);
    const float halfVectorScale2 = .25f / (noL * noL);
    const float sunVariance = .25f * angularRadius * angularRadius;
    const float pixelVariance = 1.0f / 12.0f; // unit-width pixel box
    const float xx = alpha2 + halfVectorScale2 *
        (sunVariance * max(1.0f - l.x * l.x, 0.0f) + pixelVariance * (dx.x * dx.x + dy.x * dy.x));
    const float yy = alpha2 + halfVectorScale2 *
        (sunVariance * max(1.0f - l.y * l.y, 0.0f) + pixelVariance * (dx.y * dx.y + dy.y * dy.y));
    const float xy = halfVectorScale2 *
        (-sunVariance * l.x * l.y + pixelVariance * (dx.x * dx.y + dy.x * dy.y));
    const float determinant = max(xx * yy - xy * xy, alpha2 * alpha2);
    const float projected = max((yy * h.x * h.x + xx * h.y * h.y - 2.0f * xy * h.x * h.y) / determinant, 0.0f);
    const float d = noH * noH + projected;
    return 1.0f / (3.14159265359f * sqrt(determinant) * d * d);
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
