#ifndef CLOUD_GAUSSIAN_NOISE
#define CLOUD_GAUSSIAN_NOISE

#include "CloudGaussian4D.hlsli"
#include "noise.hlsl"

// Cloud lobes describe the large shape, support and motion. The existing
// procedural value-noise primitive supplies fine erosion in each lobe's
// advecting local coordinates. These limits keep authored high frequencies
// inside the bounded integration's useful band, including very thin layers.
float CloudGaussianNoiseFactor(CloudGaussianLobe l, float3 position, float4 shape, float4 gaussian)
{
    const float strength = saturate(shape.z);
    if (strength <= 0) return 1;
    const float3 q = (position - l.center) / l.sigma;
    const float3 coarseScale = clamp(l.sigma * shape.x, 0.005, 0.70);
    const float3 detailScale = clamp(l.sigma * shape.y, coarseScale, 1.45);
    const float phase = frac(gaussian.y * (1.0 / 128.0)) * 6.28318530718;
    float sy, cy;
    sincos(phase, sy, cy);
    const float k = gaussian.w * (1.0 / 65536.0);
    // Offset by seed in a continuous, small coordinate range; no time reseeding.
    const float3 seed = float3(17.3, 11.1, 23.9) * k + float3(0.63, 5.21, 11.7);
    const float broad = ValueNoiseCommon(q * coarseScale + seed + float3(sy, cy, 0) * .38);
    const float detail = ValueNoiseCommon(q * detailScale + seed.yzx + float3(cy, 0, sy) * .61);
    const float edge = smoothstep(1.0, 12.25, dot(q,q));
    const float erode = saturate((0.50 + .46 * edge) * (1 - broad) + .36 * (1 - detail));
    return 1 - strength * erode;
}

#endif
