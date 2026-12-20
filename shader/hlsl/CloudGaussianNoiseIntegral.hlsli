#ifndef CLOUD_GAUSSIAN_NOISE_INTEGRAL
#define CLOUD_GAUSSIAN_NOISE_INTEGRAL
#include "CloudGaussianNoise.hlsli"

// Relative-density line integral and its physical first-moment depth. The
// analytic lobe is the control variate, not a second cloud added to the noise.
float2 CloudGaussianNoiseLine(CloudGaussianLobe l, float3 eye, float3 unitRay,
                             float2 interval, float4 shape, float4 gaussian)
{
    const float2 clean = CloudGaussianLine(l, eye, unitRay, interval);
    [branch] if (!(shape.z > 0)) return clean;
    if (!(clean.x > 0) || !all(l.sigma > 0)) return 0;

    // The quadrature must not sample the AABB outside the ellipsoid, a near
    // receiver, or the far side of a depth clip. Use CloudGaussianLine's roots.
    const float3 invSigma = rcp(l.sigma);
    const float3 d = unitRay * invSigma, o = (eye - l.center) * invSigma;
    const float invA = rcp(dot(d,d));
    const float tc = -dot(o,d) * invA;
    const float3 qNear = mad(d,tc,o);
    const float halfChord = sqrt(max(0.0, (16.0 - dot(qNear,qNear)) * invA));
    const float lo = max(interval.x, tc - halfChord), hi = min(interval.y, tc + halfChord);
    if (!(hi > lo)) return 0;
    const float halfLen = 0.5 * (hi - lo), mid = lo + halfLen;
    const float invLen = rsqrt(invA), zm = (mid-tc) * invLen;
    // 1-3 mirrored pairs of panels, two Gauss-Legendre nodes per panel.
    // Fractional panel widths shrink smoothly to zero instead of switching
    // between unrelated quadratures when a receiver or a silhouette moves.
    const float panelCount = clamp(halfLen * invLen, 1.0, 3.0);
    float4 sums = 0; // envelope weight, eroded weight, and centered moments
    [loop] for (uint k = 0; k < (uint)ceil(panelCount); ++k)
    {
        const float a = (float)k / panelCount, b = min(1.0, (float)(k+1u) / panelCount);
        const float halfPanel = (b-a)*0.5, center = a+halfPanel;
        [unroll] for (uint j = 0; j < 4u; ++j)
        {
            const float absX = center + ((j & 1u) ? 0.5773502692 : -0.5773502692)*halfPanel;
            const float x = (j & 2u) ? absX : -absX;
            const float z = mad(x, halfLen * invLen, zm);
            const float w = halfPanel * exp(-0.5*z*z);
            const float t = mad(x,halfLen,mid);
            const float f = CloudGaussianNoiseFactor(l, mad(unitRay,t,eye), shape, gaussian);
            sums += w * float4(1, f, x, x*f);
        }
    }
    if (!(sums.y > 0) || !(sums.x > 0)) return 0;
    // Positive normalized weights keep the mass inside the un-eroded envelope.
    // Correct only the centroid shift from erosion (zero for constant noise).
    const float ratio = saturate(sums.y/sums.x);
    const float shift = halfLen * (sums.w/sums.y - sums.z/sums.x);
    return float2(clean.x*ratio, clamp(clean.y+shift,lo,hi));
}
#endif
