#ifndef HEIGHT_FOG_SHADOW_SAMPLING_HLSLI
#define HEIGHT_FOG_SHADOW_SAMPLING_HLSLI

// Four shadow queries should represent the *visible* scattering mass T(s) sigma(s) ds,
// not equal world distances. The height profile is constant below the base, exponential above.
struct HeightFogShadowMeasure
{
    float tau;
    float opacity;
    float splitU;       // Fraction of the ray inside the below-base part (at either endpoint).
    float splitMass;    // Fraction of the total optical depth in that part.
    float heightDelta;  // Signed above-base height change in scale heights.
    float decay;        // exp(-abs(heightDelta)), finite even on steep descending rays.
};

HeightFogShadowMeasure HeightFogPrepareShadowMeasure(float y0, float y1, float distance)
{
    HeightFogShadowMeasure m;
    m.tau = max(0.0f, HeightFogOpticalDepth(y0, y1, distance));
    m.opacity = m.tau >= 18.0f ? 1.0f : 1.0f - exp(-m.tau);
    float low = min(y0, y1), high = max(y0, y1);
    m.splitU = high <= 0.0f ? 1.0f : saturate(-low / max(high - low, 1e-20f));
    m.splitMass = saturate((HeightFogParams0.y * distance * m.splitU) / max(m.tau, 1e-30f));
    m.heightDelta = (max(y1, 0.0f) - max(y0, 0.0f)) / HeightFogParams0.w;
    m.decay = exp(-abs(m.heightDelta));
    return m;
}

float HeightFogShadowSample(HeightFogShadowMeasure m, float u)
{
    // Inverse CDF of the absorbed fraction 1-exp(-tau). Small-tau series
    // avoids dividing two values rounded close to zero. u is inside (0,1).
    float q = m.tau <= 0.01f ? u * (1.0f - 0.5f * (1.0f - u) * m.tau)
                              : -log(max(1.0f - u * m.opacity, 1e-30f)) / m.tau;
    if (m.splitU >= 1.0f) return saturate(q);
    float below = m.splitMass;
    bool ascending = m.heightDelta >= 0.0f;
    if (below > 0.0f)
    {
        if (ascending && q <= below) return m.splitU * (q / below);
        if (!ascending && q >= 1.0f-below) return 1.0f - m.splitU * ((1.0f - q) / below);
    }
    q = saturate((q - (ascending ? below : 0.0f)) / max(1.0f-below, 1e-30f));
    float x = q;
    if (abs(m.heightDelta) < 0.01f)
        x -= 0.5f * m.heightDelta * q * (1.0f-q);
    else if (ascending)
    {
        float a = q * (1.0f - m.decay);
        // A long optically thick ray can put its first shadow taps within
        // centimeters of the start. Avoid rounding 1-a back to 1.
        x = a < 0.001f ? a * (1.0f + 0.5f * a) / m.heightDelta
                       : -log(max(lerp(1.0f, m.decay, q), 1e-30f)) / m.heightDelta;
    }
    else
    {
        float a = q * (1.0f - m.decay);
        if (a < 0.01f * m.decay)
        {
            float ratio = a / m.decay;
            x = ratio * (1.0f - ratio * (0.5f - ratio / 3.0f)) / -m.heightDelta;
        }
        else
        {
            x = 1.0f + log(max(lerp(m.decay, 1.0f, q), 1e-30f)) / -m.heightDelta;
        }
    }
    return saturate((ascending ? m.splitU : 0.0f) + (1.0f - m.splitU) * x);
}

#endif
