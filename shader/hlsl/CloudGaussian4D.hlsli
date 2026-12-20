#ifndef CLOUD_GAUSSIAN_4D
#define CLOUD_GAUSSIAN_4D
#include "UnifiedGaussian4DTime.hlsli"

// A procedural, finite cloud bank around world XZ = 0, evaluated without a cloud mesh.
// Distances and sigmas are in world units. peak is relative density, NOT opacity.
static const uint CloudGaussianCount = 16u;
struct CloudGaussianLobe
{
    float3 center;
    float3 sigma;
    float peak;
};

// One inexpensive deterministic integer sequence per cloud record. Only exactly
// representable mantissa bits are scaled; no large world coordinates enter the seed.
uint CloudGaussianMix(uint n)
{
    n ^= n >> 16; n *= 0x7feb352du;
    n ^= n >> 15; n *= 0x846ca68bu;
    return n ^ (n >> 16);
}
float4 CloudGaussianLanes(uint n)
{
    return float4(n & 255u, (n >> 8) & 255u, (n >> 16) & 255u, n >> 24) * (1.0 / 255.0);
}

float2 CloudGaussianBank(uint seed, uint group)
{
    float4 g = CloudGaussianLanes(CloudGaussianMix(seed + group + 0xa2603du));
    return (float2(group & 1u, group >> 1) - 0.5) * 0.31 + (g.xy - 0.5) * 0.06;
}

// Conservatively bound the clipped segment (or a single lighting sample).
// Each bank owns every fourth lobe. Keep the original accumulation order.
uint CloudGaussianCandidates(float2 a, float2 b, float4 gaussian)
{
    uint seed = (uint)clamp(gaussian.w, 0.0, 65535.0) * 17u;
    // Initial scatter + 64 seconds of drift + four sigma, rounded outward.
    float2 extent = gaussian.z * (0.045 + 64.0 * float2(0.00045, 0.00017)
                                  + 4.0 * float2(0.060, 0.052) + 0.001);
    uint mask = 0;
    [unroll] for (uint group = 0; group < 4u; ++group)
    {
        float2 center = gaussian.z * CloudGaussianBank(seed, group);
        if (all(min(a,b) <= center + extent) && all(max(a,b) >= center - extent))
            mask |= 0x1111u << group;
    }
    return mask;
}

CloudGaussianLobe CloudGaussianAt(uint i, float4 layer, float4 shape, float4 gaussian)
{
    CloudGaussianLobe l = (CloudGaussianLobe)0;
    const float h = layer.y - layer.x, w = gaussian.z;
    if (i >= CloudGaussianCount || gaussian.x < 0.5 || h <= 0 || w <= 0 ||
        layer.z <= 0 || layer.w <= 0) return l;

    // Interleave the four groups, rather than extinguishing a whole group together.
    uint group = i & 3u;
    uint seed = (uint)clamp(gaussian.w, 0.0, 65535.0) * 17u;
    uint key = seed + i + 1u;
    float4 r = CloudGaussianLanes(CloudGaussianMix(key));
    float4 s = CloudGaussianLanes(CloudGaussianMix(key + 0x738b57u));
    float4 v = CloudGaussianLanes(CloudGaussianMix(key + 0x95da37u));

    // Joint covariance has a spatial/temporal cross-term v*sigmaT^2. Its slice
    // is a translating 3D Gaussian. Cut off before the closest epoch changes
    // (4*sigmaT <= 60 < 128/2) so drift and extinction never visibly reset.
    float epoch = i * 8.0 + (v.w - 0.5) * 6.0;
    float phase = frac(gaussian.y * (1.0 / 128.0)) * 128.0;
    float age = (frac((phase - epoch) * (1.0 / 128.0) + 0.5) - 0.5) * 128.0;
    float weight = Gaussian4DTemporalWeight(age / lerp(12.0, 15.0, r.w));

    float2 bank = CloudGaussianBank(seed, group);
    float2 xz = bank + (r.xy - 0.5) * 0.09;
    xz += float2(lerp(0.00018, 0.00045, v.x), lerp(-0.00017, 0.00017, v.y)) * age;
    float y = lerp(0.43, 0.58, r.z) + lerp(0.0001, 0.00048, v.z) * age;
    l.center = float3(xz.x * w, layer.x + h * y, xz.y * w);
    // Bounds of the four-sigma spatial support fit wholly inside the patch
    // and height interval, also at maximum drift and full coverage.
    float cover = saturate(layer.z);
    l.sigma = float3(w * lerp(0.040, 0.060, s.x), h * lerp(0.066, 0.088, s.y),
                     w * lerp(0.034, 0.052, s.z)) * lerp(0.70, 1.0, cover);
    l.peak = layer.w * cover * lerp(0.75, 1.30, s.w) * weight;
    return l;
}

float CloudGaussianDensity(CloudGaussianLobe l, float3 position)
{
    if (l.peak <= 0) return 0;
    float3 q = (position - l.center) / l.sigma;
    float r2 = dot(q, q);
    return r2 < 16.0 ? l.peak * exp(-0.5 * r2) : 0.0;
}

// Rational fit to scaled erfc(x) = exp(x*x)*erfc(x) on [0,4/sqrt(2)].
// Fix numerator and denominator constants at 1; least-squares fit their
// coefficients to the double-precision erfc reference (max relative fit error
// 1.5e-7). Scaling preserves the tail and reuses both endpoint exponentials.
float CloudGaussianErfcScaled(float x)
{
    float p = ((0.07361566 * x + 0.40576321) * x + 0.92897417) * x + 1.0;
    float q = (((0.13059625 * x + 0.71722729) * x + 1.72730207) * x + 2.05734763) * x + 1.0;
    return p / q;
}

// Return integral of relative density over the clipped ray and its first-moment
// depth. Unit directions make the integral a physical path length. Both helpers
// truncate at the SAME Mahalanobis radius, so fog and shadow see the camera field.
float2 CloudGaussianLine(CloudGaussianLobe l, float3 eye, float3 unitRay, float2 interval)
{
    if (l.peak <= 0 || interval.y <= interval.x) return 0;
    float3 invSigma = rcp(l.sigma);
    float3 d = unitRay * invSigma;
    float invA = rcp(dot(d, d));
    float3 o = (eye - l.center) * invSigma;
    float tc = -dot(o, d) * invA;
    float3 offset = mad(d, tc, o);
    float perp2 = dot(offset, offset);
    if (perp2 >= 16.0) return 0;
    float halfSpan = sqrt((16.0 - perp2) * invA);
    float lo = max(interval.x, tc - halfSpan);
    float hi = min(interval.y, tc + halfSpan);
    if (lo >= hi) return 0;

    float invLen = rsqrt(invA);
    float mid = lo + 0.5 * (hi - lo);
    float zm = (mid - tc) * invLen;
    float dz = (hi - lo) * invLen;
    float base = l.peak * exp(-0.5 * perp2);
    if (dz <= 0.125)
    {
        // Midpoint series is stable when two CDFs coincide after rounding.
        float dz2 = dz * dz;
        float mass = base * exp(-0.5 * zm * zm) * (hi - lo) * (1 + (zm * zm - 1) * dz2 / 24.0);
        return float2(mass, clamp(mid - zm * dz * (hi - lo) / 12.0, lo, hi));
    }
    float z0 = (lo - tc) * invLen, z1 = (hi - tc) * invLen;
    float g0 = exp(-0.5*z0*z0), g1 = exp(-0.5*z1*z1);
    float e0 = g0 * CloudGaussianErfcScaled(abs(z0) * 0.7071067812);
    float e1 = g1 * CloudGaussianErfcScaled(abs(z1) * 0.7071067812);
    float area = 1.2533141373 * (z0 >= 0 ? e0-e1 : (z1 <= 0 ? e1-e0 : 2.0-e0-e1));
    if (area <= 0) return 0;
    float scale = sqrt(invA);
    float meanZ = (g0 - g1) / area;
    return float2(base * area * scale, clamp(mid + (meanZ-zm)*scale, lo, hi));
}
#endif
