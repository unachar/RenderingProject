// =============================================================================================
// AtmosphereLutCS.hlsl - 物理的な空の LUT（利用可能なら非同期コンピュートキューで実行）
// TransmittanceLut：(r, mu) から大気上端までの光学的厚さ（レイリー、ミー）。
// 惑星の形状だけに依存するため、一度だけ構築する。
// MultiScatterLut：Hillaire 2020 の等方的な多重散乱伝達 Psi_ms(h, mu_s)。
// 大気の係数が変化したときに再構築する。
// SkyViewLut：このフレームのカメラ高度と太陽方向に対する入射散乱の放射輝度（rgb）と
// 視線方向の透過率（rgb）。毎フレーム構築する。
// 密度モデルと係数は EvaluatePhysicalSky（SkyAtmosphere.hlsli）と同一。
// =============================================================================================
#include "AtmosphereLutCommon.hlsli"

cbuffer AtmosphereLutConstants : register(b0)
{
    float4 SunDirection; // xyz = 正規化済み
    float4 Coefficients; // x = レイリー散乱の強度、y = ミー散乱の強度、z = 密度、w = ミー散乱の g
    float4 Parameters;   // x = カメラ高度（m）、y = 多重散乱の強度、z = 地表のアルベド
};

Texture2D<float4> TransmittanceLut : register(t0);
Texture2D<float4> MultiScatterLut : register(t1);
RWTexture2D<float4> Output0 : register(u0);
RWTexture2D<float4> Output1 : register(u1);
RWTexture2D<float4> OutputDepth : register(u2);
RWTexture3D<float4> OutputAerial : register(u3);
SamplerState LinearClamp : register(s0);

float2 RaySphere(float3 origin, float3 direction, float radius)
{
    float projected = dot(origin, direction);
    float discriminant = projected * projected - dot(origin, origin) + radius * radius;
    if (discriminant < 0.0f)
    {
        return float2(-1, -1);
    }
    float root = sqrt(discriminant);
    return float2(-projected - root, -projected + root);
}

float3 Density(float3 position)
{
    float altitude = max(length(position) - kLutGroundRadius, 0.0f);
    return AtmosphereDensityAtAltitude(altitude);
}

void Betas(out float3 betaRayleigh, out float3 betaMieScatter, out float3 betaMieExtinction, out float3 betaOzone)
{
    float densityScale = max(Coefficients.z, 0.0f) / 0.36f;
    betaRayleigh = kBaseBetaRayleigh * max(Coefficients.x, 0.0f) / 0.42f * densityScale;
    betaMieScatter = kBaseBetaMie * max(Coefficients.y, 0.0f) / 0.075f * densityScale;
    betaMieExtinction = betaMieScatter * kMieExtinctionScale;
    betaOzone = kBaseBetaOzone * densityScale;
}

float3 SunOpticalDepth(float3 position, float3 sun)
{
    float radius = length(position);
    float mu = dot(position / radius, sun);
    return TransmittanceLut.SampleLevel(LinearClamp, TransmittanceLutUv(radius, mu), 0).xyz;
}

// ---------------------------------------------------------------------------------------------
[numthreads(8, 8, 1)]
void BuildTransmittance(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= kTransmittanceLutSize))
    {
        return;
    }
    float radius, mu;
    TransmittanceLutParameters((id.xy + 0.5f) / float2(kTransmittanceLutSize), radius, mu);
    float3 origin = float3(0, radius, 0);
    float3 direction = float3(sqrt(saturate(1.0f - mu * mu)), mu, 0);
    float distance = max(RaySphere(origin, direction, kLutAtmosphereRadius).y, 0.0f);
    // 2次分布で低高度の密な大気層を細かく積分する。
    const int steps = 48;
    float3 depth = 0.0f;
    [loop] for (int index = 0; index < steps; ++index)
    {
        float t0 = (float)index / (float)steps;
        float t1 = (float)(index + 1) / (float)steps;
        float d0 = t0 * t0 * distance;
        float d1 = t1 * t1 * distance;
        float segmentLength = d1 - d0;
        float midDistance = 0.5f * (d0 + d1);
        depth += Density(origin + direction * midDistance) * segmentLength;
    }
    OutputDepth[id.xy] = float4(depth, 0.0f);
}

// ---------------------------------------------------------------------------------------------
[numthreads(8, 8, 1)]
void BuildMultiScatter(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= kMultiScatterLutSize))
    {
        return;
    }
    float2 uv = id.xy / (float2(kMultiScatterLutSize) - 1.0f);
    float sunCos = uv.x * 2.0f - 1.0f;
    float radius = kLutGroundRadius + max(uv.y * (kLutAtmosphereRadius - kLutGroundRadius), 10.0f);
    float3 origin = float3(0, radius, 0);
    float3 sun = float3(sqrt(saturate(1.0f - sunCos * sunCos)), sunCos, 0);
    float3 betaRayleigh, betaMieScatter, betaMieExtinction, betaOzone;
    Betas(betaRayleigh, betaMieScatter, betaMieExtinction, betaOzone);
    const float isotropicPhase = 1.0f / (4.0f * kLutPi);
    const uint directionCount = 64;
    const float goldenAngle = 2.39996323f;
    const int steps = 16;
    float3 secondOrder = 0.0f;
    float3 transfer = 0.0f;
    [loop] for (uint sample = 0; sample < directionCount; ++sample)
    {
        // フィボナッチ球面格子で極付近の偏りを防ぎ、等方的な多重散乱の精度を高める。
        float cosTheta = 1.0f - 2.0f * ((sample + 0.5f) / (float)directionCount);
        float sinTheta = sqrt(saturate(1.0f - cosTheta * cosTheta));
        float phi = goldenAngle * (float)sample;
        float3 direction = float3(sinTheta * cos(phi), cosTheta, sinTheta * sin(phi));
        float groundDistance = RaySphere(origin, direction, kLutGroundRadius).x;
        bool hitsGround = groundDistance > 0.0f;
        float distance = hitsGround ? groundDistance : max(RaySphere(origin, direction, kLutAtmosphereRadius).y, 0.0f);
        float3 throughput = 1.0f;
        float3 luminance = 0.0f;
        float3 multiScatterAsOne = 0.0f;
        [loop] for (int index = 0; index < steps; ++index)
        {
            float t0 = (float)index / (float)steps;
            float t1 = (float)(index + 1) / (float)steps;
            float d0 = t0 * t0 * distance;
            float d1 = t1 * t1 * distance;
            float stepLength = d1 - d0;
            float3 position = origin + direction * (0.5f * (d0 + d1));
            float3 density = Density(position);
            float3 scattering = betaRayleigh * density.x + betaMieScatter * density.y;
            float3 extinction =
                max(betaRayleigh * density.x + betaMieExtinction * density.y + betaOzone * density.z, 1e-9f);
            float3 stepTransmittance = exp(-extinction * stepLength);
            float3 sunTransmittance = 0.0f;
            if (RaySphere(position, sun, kLutGroundRadius).x <= 0.0f)
            {
                float3 sunDepth = SunOpticalDepth(position, sun);
                sunTransmittance =
                    exp(-betaRayleigh * sunDepth.x - betaMieExtinction * sunDepth.y - betaOzone * sunDepth.z);
            }
            float3 source = sunTransmittance * scattering * isotropicPhase;
            float3 integrated = (source - source * stepTransmittance) / extinction;
            luminance += throughput * integrated;
            multiScatterAsOne += throughput * (scattering - scattering * stepTransmittance) / extinction;
            throughput *= stepTransmittance;
        }
        if (hitsGround)
        {
            float3 groundPoint = origin + direction * groundDistance;
            float3 groundNormal = normalize(groundPoint);
            float3 sunDepth = SunOpticalDepth(groundPoint, sun);
            float3 sunTransmittance =
                exp(-betaRayleigh * sunDepth.x - betaMieExtinction * sunDepth.y - betaOzone * sunDepth.z);
            luminance += throughput * sunTransmittance * saturate(dot(groundNormal, sun)) * Parameters.z / kLutPi;
        }
        secondOrder += luminance;
        transfer += multiScatterAsOne;
    }
    const float sampleWeight = 4.0f * kLutPi / (float)directionCount;
    float3 inScattered = secondOrder * sampleWeight * isotropicPhase;
    float3 multiScatterAs1 = transfer * sampleWeight * isotropicPhase;
    float3 psi = inScattered / max(1.0f - multiScatterAs1, 0.001f);
    Output0[id.xy] = float4(psi, 1.0f);
}

// ---------------------------------------------------------------------------------------------
void IntegrateSkyViewRay(float3 origin, float3 direction, float3 sun, out float3 scatter, out float3 throughput)
{
    float endDistance = max(RaySphere(origin, direction, kLutAtmosphereRadius).y, 0.0f);
    float groundDistance = RaySphere(origin, direction, kLutGroundRadius).x;
    if (groundDistance > 0.0f)
    {
        endDistance = min(endDistance, groundDistance);
    }
    float3 betaRayleigh, betaMieScatter, betaMieExtinction, betaOzone;
    Betas(betaRayleigh, betaMieScatter, betaMieExtinction, betaOzone);

    float cosine = dot(direction, sun);
    float rayleighPhase = 3.0f / (16.0f * kLutPi) * (1.0f + cosine * cosine);
    float miePhase = CornetteShanksMiePhase(cosine, Coefficients.w);
    float multiScatterStrength = max(Parameters.y, 0.0f);

    // 2次分布 24 ステップ + ステップ内解析積分により、従来の均等 32 ステップより低コストかつ地平線のバンディングを抑える。
    const int steps = 24;
    throughput = 1.0f;
    scatter = 0.0f;
    [loop] for (int index = 0; index < steps; ++index)
    {
        float t0 = (float)index / (float)steps;
        float t1 = (float)(index + 1) / (float)steps;
        float d0 = t0 * t0 * endDistance;
        float d1 = t1 * t1 * endDistance;
        float stepDistance = d1 - d0;
        float3 position = origin + direction * (0.5f * (d0 + d1));
        float3 density = Density(position);
        float3 rayleighScatter = betaRayleigh * density.x;
        float3 mieScatter = betaMieScatter * density.y;
        float3 totalScatter = rayleighScatter + mieScatter;
        float3 extinction = max(rayleighScatter + betaMieExtinction * density.y + betaOzone * density.z, 1e-9f);
        float3 stepTransmittance = exp(-extinction * stepDistance);

        float3 inScatter = 0.0f;
        if (RaySphere(position, sun, kLutGroundRadius).x <= 0.0f)
        {
            float3 sunDepth = SunOpticalDepth(position, sun);
            float3 sunTransmittance =
                exp(-betaRayleigh * sunDepth.x - betaMieExtinction * sunDepth.y - betaOzone * sunDepth.z);
            inScatter += (rayleighScatter * rayleighPhase + mieScatter * miePhase) * sunTransmittance;
        }
        // 多重散乱は全方向から到来するため、惑星による影を適用しない。
        float radius = length(position);
        float3 psi =
            MultiScatterLut.SampleLevel(LinearClamp, MultiScatterLutUv(radius, dot(position / radius, sun)), 0).rgb;
        inScatter += totalScatter * psi * multiScatterStrength;

        float3 integrated = (inScatter - inScatter * stepTransmittance) / extinction;
        scatter += throughput * integrated;
        throughput *= stepTransmittance;
    }
}

[numthreads(8, 8, 1)]
void BuildSkyView(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= kSkyViewLutSize))
    {
        return;
    }
    float altitude = max(Parameters.x, 2.0f);
    float3 origin = float3(0, kLutGroundRadius + altitude, 0);
    float3 sun = normalize(SunDirection.xyz);
    float3 direction = SkyViewLutDirection(float2(id.xy), sun, origin.y);
    float3 scatter, throughput;
    IntegrateSkyViewRay(origin, direction, sun, scatter, throughput);
    Output0[id.xy] = float4(scatter, 1.0f);
    Output1[id.xy] = float4(throughput, 1.0f);
}


// The atmosphere is axially symmetric about the vertical. At solar-disc scale,
// horizontal azimuth contributes only at second order; integrate vertical rows
// weighted by their lengths. Applying the geometric fraction later preserves
// the zero-area limit instead of interpolating flux through the dark boundary.
float3 CloudMeanDiscTransmission(float altitude, float sunY)
{
    const float radius = kLutGroundRadius + max(altitude, 2);
    const float cut = clamp(-CloudSunDiscHorizonImmersion(altitude, sunY), -1.0, 1.0);
    const float edge = asin(cut);
    const float width = (1.570796327 - edge) * 0.5;
    const float sunXZ = sqrt(saturate(1.0 - sunY * sunY));
    float3 betaR, betaM, betaE, betaO;
    Betas(betaR, betaM, betaE, betaO);
    const float4 x = float4(-0.8611363116, -0.3399810436, 0.3399810436, 0.8611363116);
    const float4 w = float4(0.3478548451, 0.6521451549, 0.6521451549, 0.3478548451);
    float3 sum = 0;
    float norm = 0;
    [unroll] for (uint i = 0; i < 4; ++i)
    {
        const float angle = edge + width * (1 + x[i]);
        const float y = sin(angle);
        const float elevation = y * kCloudSunDiscRadius;
        const float mu = sqrt(saturate(1 - elevation * elevation)) * sunY + elevation * sunXZ;
        const float3 opticalDepth = TransmittanceLut.SampleLevel(LinearClamp, TransmittanceLutUv(radius, mu), 0).xyz;
        const float3 transmission = exp(-betaR * opticalDepth.x - betaE * opticalDepth.y - betaO * opticalDepth.z);
        // At immersion -1, use the limiting limb transmission for interpolation.
        const float cz = cos(angle);
        const float weight = w[i] * (width > 1e-6 ? cz * cz : 1);
        sum += weight * transmission;
        norm += weight;
    }
    return sum / max(norm, 1e-15);
}

// Cloud-local ambient light deliberately does not depend on Parameters.x (camera altitude).
[numthreads(16, 1, 1)]
void BuildCloudSkyAmbient(uint3 id : SV_DispatchThreadID)
{
    const uint index = id.x;
    if (id.y == 1)
    {
        const float sunY = clamp(SunDirection.y, -1.0, 1.0);
        [branch] if (CloudSunDiscSunWeight(sunY) > 0)
        {
            const float immersion = lerp(-1.0, kCloudSunDiscFadeEnd, float(index) / (kCloudSunDiscCount - 1));
            const float altitude = min(CloudSunDiscAltitude(immersion, sunY),
                                       kLutAtmosphereRadius - kLutGroundRadius);
            Output0[id.xy] = float4(CloudMeanDiscTransmission(altitude, sunY), 1);
        }
        else
        {
            Output0[id.xy] = 0;
        }
        return;
    }
    if (index > kCloudSkyAltitudeCount)
    {
        return;
    }
    const bool ground = index == kCloudSkyAltitudeCount;
    const float altitude = kCloudSkyAltitudes[ground ? 0 : index];
    const float3 origin = float3(0, kLutGroundRadius + altitude, 0);
    const float sunY = clamp(SunDirection.y, -1.0, 1.0);
    const float3 solarFrame = float3(sqrt(saturate(1.0 - sunY * sunY)), sunY, 0);
    float3 moment = 0;
    [loop] for (uint i = 0; i < 5; ++i)
    {
        const float4 tap = kCloudSkyTaps[i];
        float3 scatter, throughput;
        IntegrateSkyViewRay(origin, tap.xyz, solarFrame, scatter, throughput);
        moment += scatter * (tap.w * (ground ? 2.0 * tap.y : 1.0));
    }
    Output0[id.xy] = float4(moment, 1.0);
}

// ---------------------------------------------------------------------------------------------
// 遠景の大気のかすみ（Hillaire 2020 の Aerial Perspective を方向 × 距離で持つ版）。
// 1 スレッドが 1 方向を受け持ち、カメラから奥へ順に積分しながら各距離スライスへ書き出す。
// 積分は SkyView と同じ（単一散乱 + 多重散乱 LUT、太陽への透過率 LUT、惑星の影）。
[numthreads(8, 8, 1)]
void BuildAerialPerspective(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= kAerialLutSize.xy))
    {
        return;
    }
    float altitude = max(Parameters.x, 2.0f);
    float3 origin = float3(0, kLutGroundRadius + altitude, 0);
    float3 sun = normalize(SunDirection.xyz);
    float2 uv = float2(id.xy) / (float2(kAerialLutSize.xy) - 1.0f);
    float3 direction = AerialLutDirection(uv, sun);

    float3 betaRayleigh, betaMieScatter, betaMieExtinction, betaOzone;
    Betas(betaRayleigh, betaMieScatter, betaMieExtinction, betaOzone);
    float cosine = dot(direction, sun);
    float rayleighPhase = 3.0f / (16.0f * kLutPi) * (1.0f + cosine * cosine);
    float miePhase = CornetteShanksMiePhase(cosine, Coefficients.w);
    float multiScatterStrength = max(Parameters.y, 0.0f);

    const int subSteps = 2;
    float3 throughput = 1.0f;
    float3 scatter = 0.0f;
    float previousDistance = 0.0f;
    [loop] for (uint slice = 0; slice < kAerialLutSize.z; ++slice)
    {
        float sliceDistance = AerialLutSliceDistance((float)slice);
        float stepDistance = (sliceDistance - previousDistance) / (float)subSteps;
        [unroll] for (int subStep = 0; subStep < subSteps; ++subStep)
        {
            float3 position = origin + direction * (previousDistance + ((float)subStep + 0.5f) * stepDistance);
            // 下向きの視線が地表より下へ抜けても、地表の値で打ち切る（実際はその手前に地形がある）。
            float radius = max(length(position), kLutGroundRadius + 1.0f);
            position = normalize(position) * radius;

            float3 density = Density(position);
            float3 rayleighScatter = betaRayleigh * density.x;
            float3 mieScatter = betaMieScatter * density.y;
            float3 extinction = max(rayleighScatter + betaMieExtinction * density.y + betaOzone * density.z, 1e-9f);
            float3 stepTransmittance = exp(-extinction * stepDistance);

            float3 inScatter = 0.0f;
            if (RaySphere(position, sun, kLutGroundRadius).x <= 0.0f)
            {
                float3 sunDepth = SunOpticalDepth(position, sun);
                float3 sunTransmittance =
                    exp(-betaRayleigh * sunDepth.x - betaMieExtinction * sunDepth.y - betaOzone * sunDepth.z);
                inScatter += (rayleighScatter * rayleighPhase + mieScatter * miePhase) * sunTransmittance;
            }
            float3 psi =
                MultiScatterLut.SampleLevel(LinearClamp, MultiScatterLutUv(radius, dot(position / radius, sun)), 0).rgb;
            inScatter += (rayleighScatter + mieScatter) * psi * multiScatterStrength;

            scatter += throughput * (inScatter - inScatter * stepTransmittance) / extinction;
            throughput *= stepTransmittance;
        }
        previousDistance = sliceDistance;
        OutputAerial[uint3(id.xy, slice)] = float4(scatter, 1.0f - dot(throughput, 1.0f / 3.0f));
    }
}
