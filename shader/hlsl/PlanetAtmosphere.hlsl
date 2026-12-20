#include "noise.hlsl"
#include "CameraProjection.hlsli"

// =============================================================================================
// PlanetAtmosphere.hlsl
// Earth-scale physical planetary atmosphere, orbital limb, twilight scattering,
// spherical aerial perspective, starfield, and full-planet spherical volumetric clouds
// wrapping the 6,371 km Earth seamlessly from ground level to deep-space orbit.
//
// All surface reconstruction uses camera-relative invRotProjection so there is zero FP32
// catastrophic cancellation at Earth radius (even 1 mm above the Equator).
// =============================================================================================

static const float kPi = 3.14159265359f;
static const float kSeaRadiusKm = 6371.0f;
static const float kAtmosphereHeightKm = 100.0f;
static const float kCloudBottomKm = 3.2f;
static const float kCloudTopKm = 7.8f;
static const float kSunAngularRadius = 0.00465f;
static const float3 kSunPower = float3(3.75f, 3.55f, 3.25f);
static const float3 kNightGlow = float3(0.0012f, 0.0018f, 0.0032f);

static const uint2 kTransmittanceSize = uint2(256u, 64u);
static const uint2 kMultiScatterSize = uint2(32u, 32u);

cbuffer AtmosphereConstants : register(b0)
{
    row_major float4x4 invRotProjection;
    float3 cameraUp;
    float cameraAltitudeKm;
    float3 sunDirection;
    float metresPerUnit;
    float3 sunColor;
    float hazeDensity;
    float2 viewportSize;
    float atmosphereIntensity;
    float cloudCoverage;
    float timeSeconds;
    uint flags; // bit 0: enable atmosphere, bit 1: enable planetary clouds
    float padding0;
    float padding1;
};

static const uint kFlagAtmosphere = 1u;
static const uint kFlagPlanetaryClouds = 2u;

RWTexture2D<float4> transmittanceOut : register(u0);
RWTexture2D<float4> multiScatterOut : register(u1);

Texture2D<float4> transmittanceLut : register(t0);
Texture2D<float4> multiScatterLut : register(t1);
Texture2D<float4> sceneColorTex : register(t2);
Texture2D<float> sceneDepthTex : register(t3);
Texture2D<float4> gbufferNormalTex : register(t4);
Texture2D<float4> gbufferMaterialTex : register(t5);

SamplerState linearClamp : register(s0);

struct Medium
{
    float3 gas;
    float dust;
    float3 lost;
};

Medium EvaluateMedium(float heightKm)
{
    float h = max(heightKm, 0.0f);
    float3 gas = float3(0.005802f, 0.013558f, 0.033100f) * exp(-h / 8.0f);
    float dust = 0.003996f * exp(-h / 1.2f) * max(hazeDensity, 0.0f);
    float3 ozone = float3(0.000650f, 0.001881f, 0.000085f) * max(0.0f, 1.0f - abs(h - 25.0f) / 15.0f);

    Medium result;
    result.gas = gas;
    result.dust = dust;
    result.lost = gas + dust * 1.11f + ozone;
    return result;
}

float RayleighPhase(float cosTheta)
{
    return (3.0f / (16.0f * kPi)) * (1.0f + cosTheta * cosTheta);
}

float MiePhase(float cosTheta, float g)
{
    float g2 = g * g;
    float denom = max(1.0f + g2 - 2.0f * g * cosTheta, 1e-4f);
    return (3.0f / (8.0f * kPi)) * (1.0f - g2) * (1.0f + cosTheta * cosTheta) /
           ((2.0f + g2) * denom * sqrt(denom));
}

// Precision-safe altitude along ray at distance t (km) using rationalized difference of squares.
float HeightAfterKm(float heightKm, float mu, float tKm)
{
    float r = kSeaRadiusKm + heightKm;
    float more = tKm * tKm + 2.0f * r * tKm * mu + heightKm * (2.0f * kSeaRadiusKm + heightKm);
    return more / (sqrt(max(more + kSeaRadiusKm * kSeaRadiusKm, 0.0f)) + kSeaRadiusKm);
}

// Unit sphere direction at ray distance tKm from camera (avoiding absolute R subtraction).
float3 SphereDirectionAfterKm(float heightKm, float3 viewDir, float tKm)
{
    float r = kSeaRadiusKm + heightKm;
    return normalize(cameraUp * r + viewDir * tKm);
}

float DistanceToSeaKm(float heightKm, float mu)
{
    float b = (kSeaRadiusKm + heightKm) * mu;
    float c = max(heightKm, 0.0f) * (2.0f * kSeaRadiusKm + heightKm);
    float disc = b * b - c;
    if (mu >= 0.0f || disc < 0.0f)
    {
        return -1.0f;
    }
    return c / max(-b + sqrt(disc), 1e-6f);
}

// Intersects ray with concentric sphere at shellHeightKm above sea level.
// Returns float2(entryKm, exitKm); entry > exit means no intersection in front of ray.
float2 IntersectShellKm(float heightKm, float mu, float shellHeightKm)
{
    float b = (kSeaRadiusKm + heightKm) * mu;
    float disc = b * b + (shellHeightKm - heightKm) * (2.0f * kSeaRadiusKm + shellHeightKm + heightKm);
    if (disc < 0.0f)
    {
        return float2(1.0f, 0.0f);
    }
    float root = sqrt(disc);
    return float2(max(0.0f, -b - root), -b + root);
}

float2 InsetUv(float2 uv, float2 size)
{
    return (clamp(uv, 0.0f, 1.0f) * (size - 1.0f) + 0.5f) / size;
}

float2 TransmittanceUvFromHeightMu(float heightKm, float mu)
{
    float h = clamp(heightKm, 0.0f, kAtmosphereHeightKm);
    float horizonTotal = sqrt(kAtmosphereHeightKm * (2.0f * kSeaRadiusKm + kAtmosphereHeightKm));
    float rho = sqrt(h * (2.0f * kSeaRadiusKm + h));
    float dist = IntersectShellKm(h, mu, kAtmosphereHeightKm).y;
    float least = kAtmosphereHeightKm - h;
    float u = (dist - least) / max(rho + horizonTotal - least, 1e-5f);
    float v = rho / max(horizonTotal, 1e-5f);
    return float2(u, v);
}

void HeightMuFromTransmittanceUv(float2 uv, out float outHeightKm, out float outMu)
{
    float horizonTotal = sqrt(kAtmosphereHeightKm * (2.0f * kSeaRadiusKm + kAtmosphereHeightKm));
    float rho = horizonTotal * uv.y;
    outHeightKm = (rho * rho) / (sqrt(rho * rho + kSeaRadiusKm * kSeaRadiusKm) + kSeaRadiusKm);

    float least = kAtmosphereHeightKm - outHeightKm;
    float most = rho + horizonTotal;
    float dist = least + uv.x * (most - least);
    if (dist <= 1e-5f)
    {
        outMu = 1.0f;
    }
    else
    {
        float r = kSeaRadiusKm + outHeightKm;
        outMu = clamp((horizonTotal * horizonTotal - rho * rho - dist * dist) / (2.0f * r * dist), -1.0f, 1.0f);
    }
}

float3 SampleSunTransmittance(float heightKm, float mu)
{
    float h = max(heightKm, 0.0f);
    float horizonMu = -sqrt(h * (2.0f * kSeaRadiusKm + h)) / (kSeaRadiusKm + h);
    float risen = smoothstep(-kSunAngularRadius, kSunAngularRadius, mu - horizonMu);
    if (risen <= 0.0f)
    {
        return float3(0.0f, 0.0f, 0.0f);
    }

    float2 uv = InsetUv(TransmittanceUvFromHeightMu(h, max(mu, horizonMu + 1e-4f)), float2(kTransmittanceSize));
    float3 trans = transmittanceLut.SampleLevel(linearClamp, uv, 0.0f).rgb;
    return trans * risen;
}

float3 SampleMultiScatter(float heightKm, float sunMu)
{
    float2 uv = InsetUv(float2(sunMu * 0.5f + 0.5f, sqrt(clamp(heightKm / kAtmosphereHeightKm, 0.0f, 1.0f))),
                        float2(kMultiScatterSize));
    return multiScatterLut.SampleLevel(linearClamp, uv, 0.0f).rgb;
}

// =============================================================================================
// Compute Pass 1: Precompute Transmittance LUT (256 x 64)
// =============================================================================================
[numthreads(8, 8, 1)]
void BuildTransmittance(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= kTransmittanceSize.x || id.y >= kTransmittanceSize.y)
    {
        return;
    }

    float2 uv = float2(id.xy) / float2(kTransmittanceSize - 1u);
    float heightKm;
    float mu;
    HeightMuFromTransmittanceUv(uv, heightKm, mu);

    float endKm = max(IntersectShellKm(heightKm, mu, kAtmosphereHeightKm).y, 0.0f);
    const uint steps = 40u;
    float3 opticalDepth = float3(0.0f, 0.0f, 0.0f);
    float lastT = 0.0f;

    [loop]
    for (uint i = 0u; i < steps; ++i)
    {
        float s = float(i + 1u) / float(steps);
        float nextT = endKm * s * s;
        float midT = 0.5f * (lastT + nextT);
        float sampleH = HeightAfterKm(heightKm, mu, midT);
        Medium m = EvaluateMedium(sampleH);
        opticalDepth += m.lost * (nextT - lastT);
        lastT = nextT;
    }

    transmittanceOut[id.xy] = float4(exp(-opticalDepth), 1.0f);
}

// =============================================================================================
// Compute Pass 2: Precompute Multiple-Scattering LUT (32 x 32)
// =============================================================================================
[numthreads(8, 8, 1)]
void BuildMultiScatter(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= kMultiScatterSize.x || id.y >= kMultiScatterSize.y)
    {
        return;
    }

    float2 uv = float2(id.xy) / float2(kMultiScatterSize - 1u);
    float sunMu = uv.x * 2.0f - 1.0f;
    float heightKm = uv.y * uv.y * kAtmosphereHeightKm;
    float3 sunDir = float3(sqrt(saturate(1.0f - sunMu * sunMu)), sunMu, 0.0f);

    const uint dirCount = 64u;
    const uint marchSteps = 16u;
    const float goldenAngle = 2.39996323f;
    const float isoPhase = 1.0f / (4.0f * kPi);
    const float3 groundAlbedo = float3(0.24f, 0.22f, 0.19f);

    float3 lumSum = float3(0.0f, 0.0f, 0.0f);
    float3 fmsSum = float3(0.0f, 0.0f, 0.0f);

    [loop]
    for (uint d = 0u; d < dirCount; ++d)
    {
        float cosTheta = 1.0f - 2.0f * ((float(d) + 0.5f) / float(dirCount));
        float sinTheta = sqrt(saturate(1.0f - cosTheta * cosTheta));
        float phi = goldenAngle * float(d);
        float3 rayDir = float3(sinTheta * cos(phi), cosTheta, sinTheta * sin(phi));

        float mu = rayDir.y;
        float nu = dot(rayDir, sunDir);
        float seaDist = DistanceToSeaKm(heightKm, mu);
        bool hitsGround = (seaDist > 0.0f);
        float endKm = max(IntersectShellKm(heightKm, mu, kAtmosphereHeightKm).y, 0.0f);
        if (hitsGround)
        {
            endKm = min(endKm, seaDist);
        }

        float3 throughput = float3(1.0f, 1.0f, 1.0f);
        float3 luminance = float3(0.0f, 0.0f, 0.0f);
        float3 transfer = float3(0.0f, 0.0f, 0.0f);
        float lastT = 0.0f;

        [loop]
        for (uint stepIdx = 0u; stepIdx < marchSteps; ++stepIdx)
        {
            float s = float(stepIdx + 1u) / float(marchSteps);
            float nextT = endKm * s * s;
            float dt = nextT - lastT;
            float midT = 0.5f * (lastT + nextT);
            float sampleH = HeightAfterKm(heightKm, mu, midT);
            Medium m = EvaluateMedium(sampleH);

            float sunMuHere = clamp(((kSeaRadiusKm + heightKm) * sunMu + midT * nu) / (kSeaRadiusKm + sampleH), -1.0f, 1.0f);
            float3 sunTrans = SampleSunTransmittance(sampleH, sunMuHere);
            float3 scatterCoeff = m.gas + m.dust;
            float3 stepTrans = exp(-m.lost * dt);
            float3 invExt = (1.0f - stepTrans) / max(m.lost, float3(1e-7f, 1e-7f, 1e-7f));

            luminance += throughput * sunTrans * scatterCoeff * isoPhase * invExt;
            transfer += throughput * scatterCoeff * invExt;
            throughput *= stepTrans;
            lastT = nextT;
        }

        if (hitsGround)
        {
            float sunMuGround = clamp(((kSeaRadiusKm + heightKm) * sunMu + seaDist * nu) / kSeaRadiusKm, -1.0f, 1.0f);
            float3 groundSun = SampleSunTransmittance(0.0f, sunMuGround);
            luminance += throughput * groundSun * max(sunMuGround, 0.0f) * (groundAlbedo / kPi);
        }

        lumSum += luminance;
        fmsSum += transfer;
    }

    float weight = (4.0f * kPi) / float(dirCount);
    float3 secondOrder = lumSum * weight * isoPhase;
    float3 fms = fmsSum * weight * isoPhase;
    float3 psi = secondOrder / max(1.0f - fms, float3(0.01f, 0.01f, 0.01f));
    multiScatterOut[id.xy] = float4(psi, 1.0f);
}

// =============================================================================================
// Atmospheric Ray Integration (mote sky.wgsl: air_along)
// =============================================================================================
struct AtmosphereGlow
{
    float3 light;
    float3 left;
};

AtmosphereGlow IntegrateAtmosphereSegment(float heightKm, float mu, float sunMu, float nu,
                                          float fromKm, float toKm, uint steps, int clusterMode)
{
    AtmosphereGlow result;
    result.light = float3(0.0f, 0.0f, 0.0f);
    result.left = float3(1.0f, 1.0f, 1.0f);

    if (toKm <= fromKm + 1e-5f)
    {
        return result;
    }

    float gasPhase = RayleighPhase(nu);
    float dustPhase = MiePhase(nu, 0.78f);
    float lastT = fromKm;

    [loop]
    for (uint i = 0u; i < steps; ++i)
    {
        float s = float(i + 1u) / float(steps);
        float warpedS = s;
        if (clusterMode > 0)
        {
            warpedS = s * s;
        }
        else if (clusterMode < 0)
        {
            float invS = 1.0f - s;
            warpedS = 1.0f - invS * invS;
        }

        float nextT = lerp(fromKm, toKm, warpedS);
        float dt = nextT - lastT;
        float midT = 0.5f * (lastT + nextT);
        float sampleH = HeightAfterKm(heightKm, mu, midT);
        Medium m = EvaluateMedium(sampleH);

        float sunMuHere = clamp(((kSeaRadiusKm + heightKm) * sunMu + midT * nu) / (kSeaRadiusKm + sampleH), -1.0f, 1.0f);
        float3 directScatter = SampleSunTransmittance(sampleH, sunMuHere) * (m.gas * gasPhase + m.dust * dustPhase);
        float3 multiScatter = SampleMultiScatter(sampleH, sunMuHere) * (m.gas + m.dust);
        float3 stepLeft = exp(-m.lost * dt);
        float3 stepIntegral = (1.0f - stepLeft) / max(m.lost, float3(1e-7f, 1e-7f, 1e-7f));

        result.light += result.left * (kSunPower * sunColor * atmosphereIntensity) * (directScatter + multiScatter) * stepIntegral;
        result.left *= stepLeft;
        lastT = nextT;
    }

    return result;
}

// =============================================================================================
// Starfield & Milky Way for Space and Night Skies
// =============================================================================================
float3 EvaluateStars(float3 dir)
{
    float3 p = dir * 220.0f;
    int3 cell = int3(floor(p));
    float3 fracPos = p - float3(cell);
    uint h = TextureNoise::Hash3(cell, 0x57a213u);
    float chance = TextureNoise::Unit(h);

    float3 radiance = float3(0.0f, 0.0f, 0.0f);
    if (chance > 0.965f)
    {
        float3 center = float3(
            TextureNoise::Unit(TextureNoise::Hash(h + 11u)),
            TextureNoise::Unit(TextureNoise::Hash(h + 23u)),
            TextureNoise::Unit(TextureNoise::Hash(h + 37u)));
        float3 delta = fracPos - center;
        float d2 = dot(delta, delta);
        float starMask = exp(-d2 * 48.0f);
        float temp = TextureNoise::Unit(TextureNoise::Hash(h + 59u));
        float3 starColor = lerp(float3(1.0f, 0.72f, 0.48f), float3(0.70f, 0.85f, 1.0f), temp);
        float brightness = lerp(0.25f, 2.2f, pow(TextureNoise::Unit(TextureNoise::Hash(h + 83u)), 3.0f));
        radiance += starColor * starMask * brightness;
    }

    float galacticLat = dot(dir, normalize(float3(0.28f, 0.62f, -0.73f)));
    float band = exp(-galacticLat * galacticLat * 70.0f);
    radiance += float3(0.002f, 0.003f, 0.006f) * band;
    return radiance;
}

// =============================================================================================
// Full-Planet Earth-Wrapping Spherical Volumetric Clouds (3.2 km .. 7.8 km)
// Works continuously from ground looking up, flying through peaks, to space orbit looking down.
// =============================================================================================
float EvaluatePlanetaryCloudDensity(float3 sphereDir, float heightKm, bool highDetail)
{
    float heightNorm = saturate((heightKm - kCloudBottomKm) / (kCloudTopKm - kCloudBottomKm));
    float verticalProfile = smoothstep(0.0f, 0.22f, heightNorm) * (1.0f - smoothstep(0.55f, 1.0f, heightNorm));
    if (verticalProfile <= 0.001f)
    {
        return 0.0f;
    }

    // Zonal trade-wind drift around the Earth's axis
    float windAngle = timeSeconds * 0.00014f;
    float sinW;
    float cosW;
    sincos(windAngle, sinW, cosW);
    float3 rotDir = float3(sphereDir.x * cosW - sphereDir.z * sinW, sphereDir.y,
                           sphereDir.x * sinW + sphereDir.z * cosW);

    // Synoptic weather fronts & cyclonic swirls (visible across continents from orbit)
    float3 macroQ = rotDir * 3.6f;
    float wx = TextureNoise::Perlin(macroQ.x, macroQ.y, macroQ.z, 1901u, 0);
    float wy = TextureNoise::Perlin(macroQ.x + 11.3f, macroQ.y - 5.7f, macroQ.z + 3.1f, 2903u, 0);
    float wz = TextureNoise::Perlin(macroQ.x - 4.1f, macroQ.y + 8.2f, macroQ.z - 9.4f, 3907u, 0);
    float3 warped = rotDir + 0.22f * float3(wx, wy, wz);

    float macro = 0.0f;
    float amp = 0.55f;
    float freq = 5.4f;
    [unroll]
    for (uint oct = 0u; oct < 3u; ++oct)
    {
        float3 cq = warped * freq;
        macro += amp * (0.5f + 0.5f * TextureNoise::Perlin(cq.x, cq.y, cq.z, 5101u + oct * 977u, 0));
        freq *= 2.15f;
        amp *= 0.48f;
    }

    // Fine cumulus puffs visible from ground and low-altitude flight (wavelength ~6 km -> 1.5 km)
    float cumulus = 0.5f;
    if (highDetail)
    {
        float3 billowA = rotDir * 320.0f + float3(0.0f, heightNorm * 0.6f, 0.0f);
        float3 billowB = rotDir * 840.0f;
        float nA = 0.5f + 0.5f * TextureNoise::Perlin(billowA.x, billowA.y, billowA.z, 8111u, 0);
        float nB = 0.5f + 0.5f * TextureNoise::Perlin(billowB.x, billowB.y, billowB.z, 9221u, 0);
        cumulus = 0.65f * nA + 0.35f * nB;
    }

    float combined = macro;
    if (highDetail)
    {
        combined = macro * 0.58f + cumulus * 0.42f;
    }
    float threshold = lerp(0.76f, 0.32f, saturate(cloudCoverage));
    float density = smoothstep(threshold, threshold + 0.24f, combined) * verticalProfile;
    return density;
}

struct CloudLayerResult
{
    float3 radiance;
    float transmittance;
    float avgDistKm;
};

CloudLayerResult TracePlanetaryCloudShell(float3 viewDir, float mu, float sunMu, float nu,
                                          float maxSurfaceDistKm, float2 pixelCoord)
{
    CloudLayerResult result;
    result.radiance = float3(0.0f, 0.0f, 0.0f);
    result.transmittance = 1.0f;
    result.avgDistKm = 0.0f;

    if ((flags & kFlagPlanetaryClouds) == 0u || cloudCoverage <= 0.01f)
    {
        return result;
    }

    float2 outer = IntersectShellKm(cameraAltitudeKm, mu, kCloudTopKm);
    if (outer.y <= outer.x)
    {
        return result;
    }

    float2 inner = IntersectShellKm(cameraAltitudeKm, mu, kCloudBottomKm);
    float segStart = outer.x;
    float segEnd = outer.y;

    if (cameraAltitudeKm < kCloudBottomKm)
    {
        // Looking up from below the cloud deck: enter at inner shell exit, leave at outer shell exit.
        segStart = max(0.0f, inner.y);
        segEnd = outer.y;
    }
    else if (cameraAltitudeKm > kCloudTopKm)
    {
        // Looking down from above the cloud deck (high flight or space orbit).
        segStart = outer.x;
        if (inner.y > inner.x && inner.x > 0.0f)
        {
            segEnd = min(outer.y, inner.x);
        }
        else
        {
            segEnd = outer.y;
        }
    }
    else
    {
        // Inside the cloud layer: trace from camera out to whichever boundary is hit first.
        segStart = 0.0f;
        if (mu < 0.0f && inner.x > 0.0f && inner.y > inner.x)
        {
            segEnd = min(outer.y, inner.x);
        }
        else
        {
            segEnd = outer.y;
        }
    }

    segEnd = min(segEnd, maxSurfaceDistKm);
    if (segEnd <= segStart + 0.05f)
    {
        return result;
    }

    // Clamp extremely grazing near-horizon path length so steps stay well-resolved.
    float maxSpanKm = 140.0f;
    if (cameraAltitudeKm > 40.0f)
    {
        maxSpanKm = 60.0f;
    }
    segEnd = min(segEnd, segStart + maxSpanKm);

    bool highDetail = (cameraAltitudeKm < 80.0f);
    uint stepCount = 10u;
    if (cameraAltitudeKm > 120.0f)
    {
        stepCount = 6u;
    }

    // Interleaved gradient jitter to eliminate step banding
    float jitter = frac(52.9829189f * frac(dot(pixelCoord, float2(0.06711056f, 0.00583715f))));
    float stepKm = (segEnd - segStart) / float(stepCount);
    float phase = lerp(MiePhase(nu, 0.62f), MiePhase(nu, -0.22f), 0.35f) * 3.8f;
    float sigmaExt = lerp(1.15f, 0.65f, saturate((cameraAltitudeKm - 15.0f) / 80.0f));

    float transmittance = 1.0f;
    float3 scattered = float3(0.0f, 0.0f, 0.0f);
    float weightedDist = 0.0f;
    float weightSum = 0.0f;

    [loop]
    for (uint i = 0u; i < stepCount; ++i)
    {
        float tKm = segStart + (float(i) + jitter) * stepKm;
        float sampleH = HeightAfterKm(cameraAltitudeKm, mu, tKm);
        float3 sphereDir = SphereDirectionAfterKm(cameraAltitudeKm, viewDir, tKm);
        float density = EvaluatePlanetaryCloudDensity(sphereDir, sampleH, highDetail);
        if (density <= 0.002f)
        {
            continue;
        }

        // 2-tap sun self-shadow inside cloud layer for volumetric depth & silver lining
        float3 sunStepDir = SphereDirectionAfterKm(cameraAltitudeKm, viewDir, tKm) + sunDirection * (1.2f / kSeaRadiusKm);
        float sunSampleH = clamp(sampleH + max(dot(sphereDir, sunDirection), 0.1f) * 1.1f, kCloudBottomKm, kCloudTopKm);
        float sunDensity = EvaluatePlanetaryCloudDensity(normalize(sunStepDir), sunSampleH, false);
        float sunOpticalDepth = (density * 0.45f + sunDensity * 0.95f) * 2.2f;

        // Dual-octave Beer-Powder multiple scattering approximation
        float beer = exp(-sunOpticalDepth);
        float powder = 1.0f - exp(-sunOpticalDepth * 2.0f);
        float sunEnergy = max(beer, exp(-sunOpticalDepth * 0.25f) * 0.65f) * lerp(0.55f, 1.35f, powder);

        float sampleSunMu = dot(sphereDir, sunDirection);
        float3 directSun = SampleSunTransmittance(sampleH, sampleSunMu) * (kSunPower * sunColor * atmosphereIntensity);
        float3 skyAmbient = SampleMultiScatter(sampleH, sampleSunMu) * (kSunPower * sunColor * atmosphereIntensity) + kNightGlow;
        float heightTint = lerp(0.62f, 1.05f, saturate((sampleH - kCloudBottomKm) / (kCloudTopKm - kCloudBottomKm)));

        float3 localLight = (directSun * sunEnergy * (0.28f + 0.72f * phase) + skyAmbient * (0.85f * heightTint)) * 0.92f;
        float stepTau = density * sigmaExt * stepKm;
        float stepTrans = exp(-stepTau);

        float contribution = transmittance * (1.0f - stepTrans);
        scattered += localLight * contribution;
        weightedDist += tKm * contribution;
        weightSum += contribution;
        transmittance *= stepTrans;
        if (transmittance < 0.015f)
        {
            break;
        }
    }

    result.radiance = scattered;
    result.transmittance = transmittance;
    if (weightSum > 1e-5f)
    {
        result.avgDistKm = weightedDist / weightSum;
    }
    return result;
}

// =============================================================================================
// Fullscreen Vertex & Pixel Shaders
// =============================================================================================
struct FullscreenVarying
{
    float4 clip : SV_Position;
    float2 uv : TEXCOORD0;
};

FullscreenVarying AtmosphereCompositeVS(uint vertexId : SV_VertexID)
{
    float posX = -1.0f;
    if (vertexId == 1u)
    {
        posX = 3.0f;
    }
    float posY = 1.0f;
    if (vertexId == 2u)
    {
        posY = -3.0f;
    }
    float2 pos = float2(posX, posY);

    FullscreenVarying o;
    o.clip = float4(pos, 0.0f, 1.0f);
    o.uv = float2(pos.x * 0.5f + 0.5f, 0.5f - pos.y * 0.5f);
    return o;
}

// Reconstructs camera-relative position in scene units without adding Earth-sized camera origin.
float3 ReconstructCameraRelativeScenePos(float2 uv, float depth)
{
    float2 ndc = float2(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f);
    float4 relH = mul(float4(ndc, depth, 1.0f), invRotProjection);
    return relH.xyz / relH.w;
}

float4 AtmosphereCompositePS(FullscreenVarying input) : SV_Target
{
    int3 pixelCoord = int3(int2(input.clip.xy), 0);
    float4 sceneSample = sceneColorTex.Load(pixelCoord);
    if ((flags & kFlagAtmosphere) == 0u)
    {
        return sceneSample;
    }

    float depth = sceneDepthTex.Load(pixelCoord);
    float4 material = gbufferMaterialTex.Load(pixelCoord);
    bool isBackground = (depth <= 0.0f || material.a < -0.5f);

    float3 viewDir = CameraRayDirection(input.uv, invRotProjection);
    float mu = dot(viewDir, cameraUp);
    float sunMu = dot(sunDirection, cameraUp);
    float nu = dot(viewDir, sunDirection);
    float2 airInterval = IntersectShellKm(cameraAltitudeKm, mu, kAtmosphereHeightKm);

    // -----------------------------------------------------------------------------------------
    // Background Sky / Space / Orbital Atmosphere Limb + Earth-Wrapping Clouds
    // -----------------------------------------------------------------------------------------
    if (isBackground)
    {
        AtmosphereGlow glow;
        glow.light = float3(0.0f, 0.0f, 0.0f);
        glow.left = float3(1.0f, 1.0f, 1.0f);

        if (airInterval.y > airInterval.x)
        {
            int clusterMode = 0;
            if (airInterval.x <= 1e-4f)
            {
                clusterMode = 1;
            }
            glow = IntegrateAtmosphereSegment(cameraAltitudeKm, mu, sunMu, nu,
                                              airInterval.x, airInterval.y, 24u, clusterMode);
        }

        float seaHit = DistanceToSeaKm(cameraAltitudeKm, mu);
        if (seaHit < 0.0f)
        {
            float offDisc = length(viewDir - sunDirection) / kSunAngularRadius;
            if (offDisc < 1.0f)
            {
                float limbDarkening = 0.4f + 0.6f * sqrt(max(1.0f - offDisc * offDisc, 0.0f));
                glow.light += glow.left * (kSunPower * sunColor) * 14.0f * limbDarkening;
            }
            float glare = 0.42f * exp(-0.48f * max(offDisc - 1.0f, 0.0f)) + 0.025f * exp(-0.06f * offDisc);
            glow.light += glow.left * (kSunPower * sunColor) * glare;

            float skyLuma = dot(glow.light, float3(0.2126f, 0.7152f, 0.0722f));
            float starVisibility = rcp(1.0f + skyLuma * 180.0f);
            glow.light += (EvaluateStars(viewDir) + kNightGlow) * glow.left * starVisibility;
        }
        else
        {
            glow.light += kNightGlow * glow.left;
        }

        float3 finalSky = glow.light;

        // Composite full-planet volumetric cloud shell into sky rays (ground looking up or limb clouds)
        float maxCloudDist = 1e6f;
        if (seaHit > 0.0f)
        {
            maxCloudDist = seaHit;
        }
        CloudLayerResult clouds = TracePlanetaryCloudShell(viewDir, mu, sunMu, nu, maxCloudDist, input.clip.xy);
        if (clouds.transmittance < 0.999f)
        {
            float segStart = max(0.0f, airInterval.x);
            float segEnd = min(clouds.avgDistKm, airInterval.y);
            AtmosphereGlow frontAir = IntegrateAtmosphereSegment(cameraAltitudeKm, mu, sunMu, nu,
                                                                 segStart, segEnd, 8u, 1);
            float3 cloudComposited = clouds.radiance * frontAir.left + frontAir.light * (1.0f - clouds.transmittance);
            finalSky = finalSky * clouds.transmittance + cloudComposited;
        }

        return float4(max(finalSky, 0.0f), 1.0f);
    }

    // -----------------------------------------------------------------------------------------
    // Planet Surface: Precision-Safe Camera-Relative Aerial Perspective + Planetary Clouds
    // -----------------------------------------------------------------------------------------
    float3 relScene = ReconstructCameraRelativeScenePos(input.uv, depth);
    float distKm = length(relScene) * (metresPerUnit * 0.001f);

    float surfaceAltKm = max(HeightAfterKm(cameraAltitudeKm, mu, distKm), 0.0f);
    float3 surfaceUp = SphereDirectionAfterKm(cameraAltitudeKm, viewDir, distKm);
    float surfaceSunMu = dot(surfaceUp, sunDirection);

    // Modulate planet surface lighting with true planetary solar transmittance & dusk sky bounce.
    float3 sunAtSurface = SampleSunTransmittance(surfaceAltKm, surfaceSunMu);
    float3 skyBounce = SampleMultiScatter(surfaceAltKm, surfaceSunMu) * (kSunPower * sunColor * 0.55f);
    float dayWeight = smoothstep(-0.06f, 0.14f, surfaceSunMu);
    float3 surfaceColor = sceneSample.rgb * lerp(float3(0.06f, 0.08f, 0.14f), max(sunAtSurface, float3(0.10f, 0.12f, 0.16f)), dayWeight);
    surfaceColor += skyBounce * 0.08f;

    // Soft cloud shadow on ground below cloud altitude
    if ((flags & kFlagPlanetaryClouds) != 0u && cloudCoverage > 0.01f && surfaceAltKm < kCloudBottomKm)
    {
        float3 shadowDir = normalize(surfaceUp + sunDirection * (5.0f / kSeaRadiusKm));
        float shadowDensity = EvaluatePlanetaryCloudDensity(shadowDir, 0.5f * (kCloudBottomKm + kCloudTopKm), false);
        surfaceColor *= (1.0f - 0.45f * shadowDensity * dayWeight);
    }

    // Full-planet spherical volumetric clouds between camera and terrain/ocean (e.g., from orbit or mountain peaks)
    CloudLayerResult clouds = TracePlanetaryCloudShell(viewDir, mu, sunMu, nu, distKm, input.clip.xy);

    // Integrate spherical aerial perspective from camera/atmosphere-entry to surface.
    float segStart = max(0.0f, airInterval.x);
    float segEnd = min(distKm, airInterval.y);
    if (segEnd > segStart + 1e-4f)
    {
        int clusterMode = 1;
        uint steps = 16u;
        if (cameraAltitudeKm > 30.0f)
        {
            clusterMode = -1;
            steps = 14u;
        }
        AtmosphereGlow aerial = IntegrateAtmosphereSegment(cameraAltitudeKm, mu, sunMu, nu,
                                                           segStart, segEnd, steps, clusterMode);
        surfaceColor = surfaceColor * aerial.left + aerial.light;
    }

    if (clouds.transmittance < 0.999f)
    {
        float cloudEnd = min(clouds.avgDistKm, airInterval.y);
        int cloudClusterMode = 1;
        if (cameraAltitudeKm > 30.0f)
        {
            cloudClusterMode = -1;
        }
        AtmosphereGlow frontAir = IntegrateAtmosphereSegment(cameraAltitudeKm, mu, sunMu, nu,
                                                             segStart, cloudEnd, 6u, cloudClusterMode);
        float3 cloudLit = clouds.radiance * frontAir.left + frontAir.light * (1.0f - clouds.transmittance);
        surfaceColor = surfaceColor * clouds.transmittance + cloudLit;
    }

    return float4(max(surfaceColor, 0.0f), 1.0f);
}
