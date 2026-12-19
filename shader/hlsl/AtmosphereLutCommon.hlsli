#ifndef ATMOSPHERE_LUT_COMMON_HLSLI
#define ATMOSPHERE_LUT_COMMON_HLSLI
// 大気 LUT の共通パラメーター化（Hillaire 2020、論文「A Scalable and Production
// Ready Sky and Atmosphere Rendering Technique」）。構築側の AtmosphereLutCS.hlsl と
// 参照側の SkyAtmosphere.hlsli が使うため、両者で同一に保つ。

static const float kLutGroundRadius = 6360000.0f;
static const float kLutAtmosphereRadius = 6460000.0f;
static const float kLutPi = 3.14159265f;
static const uint2 kTransmittanceLutSize = uint2(256, 64);
static const uint2 kMultiScatterLutSize = uint2(32, 32);
static const uint2 kSkyViewLutSize = uint2(192, 108);

// 地球大気の物理定数（Hillaire 2020 / Bruneton 2017 準拠）
static const float kRayleighScaleHeight = 8000.0f;
static const float kMieScaleHeight = 1200.0f;
static const float kOzoneCenterAltitude = 25000.0f;
static const float kOzoneHalfWidth = 15000.0f;
static const float3 kBaseBetaRayleigh = float3(5.8e-6f, 13.5e-6f, 33.1e-6f);
static const float kBaseBetaMie = 21.0e-6f;
// エアロゾルの単一散乱アルベド（約 0.9）に対応する消散倍率。
static const float kMieExtinctionScale = 1.11f;
// オゾン層（シャピュイ吸収帯）による波長別吸収係数 [1/m]。夕焼け・薄明の深い青と茜色を再現する。
static const float3 kBaseBetaOzone = float3(0.650e-6f, 1.881e-6f, 0.085e-6f);

float3 AtmosphereDensityAtAltitude(float altitude)
{
    float clampedAltitude = max(altitude, 0.0f);
    float rayleigh = exp(-clampedAltitude / kRayleighScaleHeight);
    float mie = exp(-clampedAltitude / kMieScaleHeight);
    float ozone = max(0.0f, 1.0f - abs(clampedAltitude - kOzoneCenterAltitude) / kOzoneHalfWidth);
    return float3(rayleigh, mie, ozone);
}

// Cornette-Shanks 位相関数：Henyey-Greenstein より物理的に自然で、g -> 0 で Rayleigh へ滑らかに帰着する。
float CornetteShanksMiePhase(float cosine, float g)
{
    float gClamped = clamp(g, -0.95f, 0.95f);
    float g2 = gClamped * gClamped;
    float numerator = 3.0f * (1.0f - g2) * (1.0f + cosine * cosine);
    float denomBase = max(1.0f + g2 - 2.0f * gClamped * cosine, 0.0001f);
    float denominator = 8.0f * kLutPi * (2.0f + g2) * denomBase * sqrt(denomBase);
    return numerator / denominator;
}

// --- 透過率（光学的厚さ）LUT：Bruneton の (r, mu) マッピング ---
float2 TransmittanceLutUv(float radius, float mu)
{
    float H = sqrt(kLutAtmosphereRadius * kLutAtmosphereRadius - kLutGroundRadius * kLutGroundRadius);
    float rho = sqrt(max(radius * radius - kLutGroundRadius * kLutGroundRadius, 0.0f));
    float discriminant = radius * radius * (mu * mu - 1.0f) + kLutAtmosphereRadius * kLutAtmosphereRadius;
    float d = max(-radius * mu + sqrt(max(discriminant, 0.0f)), 0.0f);
    float dMin = kLutAtmosphereRadius - radius;
    float dMax = rho + H;
    float xMu = (d - dMin) / max(dMax - dMin, 1.0f);
    float xR = rho / H;
    return float2(xMu, xR);
}

void TransmittanceLutParameters(float2 uv, out float radius, out float mu)
{
    float H = sqrt(kLutAtmosphereRadius * kLutAtmosphereRadius - kLutGroundRadius * kLutGroundRadius);
    float rho = H * uv.y;
    radius = sqrt(rho * rho + kLutGroundRadius * kLutGroundRadius);
    float dMin = kLutAtmosphereRadius - radius;
    float dMax = rho + H;
    float d = dMin + uv.x * (dMax - dMin);
    mu = d == 0.0f ? 1.0f : (H * H - rho * rho - d * d) / (2.0f * radius * d);
    mu = clamp(mu, -1.0f, 1.0f);
}

// --- 空の表示 LUT：（太陽の相対方位角の平方根、地平線付近の非線形な天頂角）---
void SkyViewHorizon(float viewHeight, out float beta, out float zenithHorizonAngle)
{
    float vHorizon = sqrt(max(viewHeight * viewHeight - kLutGroundRadius * kLutGroundRadius, 0.0f));
    beta = acos(clamp(vHorizon / viewHeight, -1.0f, 1.0f));
    zenithHorizonAngle = kLutPi - beta;
}

float2 SkyViewLutUv(float3 direction, float3 sun, float viewHeight)
{
    float beta, zenithHorizonAngle;
    SkyViewHorizon(viewHeight, beta, zenithHorizonAngle);
    float viewZenith = acos(clamp(direction.y, -1.0f, 1.0f));
    float v;
    if (viewZenith < zenithHorizonAngle)
    {
        float coord = 1.0f - sqrt(max(1.0f - viewZenith / zenithHorizonAngle, 0.0f));
        v = coord * 0.5f;
    }
    else
    {
        v = sqrt(saturate((viewZenith - zenithHorizonAngle) / max(beta, 0.00001f))) * 0.5f + 0.5f;
    }
    float2 view = direction.xz;
    float2 light = sun.xz;
    float viewLength = length(view);
    float lightLength = length(light);
    float cosAzimuth =
        viewLength > 0.00001f && lightLength > 0.00001f ? dot(view / viewLength, light / lightLength) : 1.0f;
    float u = sqrt(acos(clamp(cosAzimuth, -1.0f, 1.0f)) / kLutPi);
    // [0,1] が最初から最後のテクセル中心を覆うように再マッピングする。
    float2 size = float2(kSkyViewLutSize);
    return (float2(u, v) * (size - 1.0f) + 0.5f) / size;
}

float3 SkyViewLutDirection(float2 texel, float3 sun, float viewHeight)
{
    float2 size = float2(kSkyViewLutSize);
    float2 uv = texel / (size - 1.0f); // テクセル番号 → テクセル中心における [0,1]
    float beta, zenithHorizonAngle;
    SkyViewHorizon(viewHeight, beta, zenithHorizonAngle);
    float viewZenith;
    if (uv.y < 0.5f)
    {
        float coord = 1.0f - 2.0f * uv.y;
        viewZenith = zenithHorizonAngle * (1.0f - coord * coord);
    }
    else
    {
        float coord = uv.y * 2.0f - 1.0f;
        viewZenith = zenithHorizonAngle + beta * coord * coord;
    }
    float relativeAzimuth = uv.x * uv.x * kLutPi;
    float sunAzimuth = length(sun.xz) > 0.00001f ? atan2(sun.z, sun.x) : 0.0f;
    float azimuth = sunAzimuth + relativeAzimuth;
    float sinZenith = sin(viewZenith);
    return float3(sinZenith * cos(azimuth), cos(viewZenith), sinZenith * sin(azimuth));
}

// --- 遠景の大気のかすみ（Aerial Perspective）LUT：（太陽との相対方位、視線の天頂角、距離）---
// 大気は水平方向に一様なので、カメラ高度と太陽方向が同じならカメラの向きによらず使い回せる。
// 各テクセル：rgb = カメラからその距離までの入射散乱（空と同じく SkyParameters.z を掛ける前の値）、
// a = 1 - 平均透過率（null 記述子の 0 がそのまま「かすみ無し」になるように不透明度で持つ）。
static const uint3 kAerialLutSize = uint3(32, 64, 32);
static const float kAerialMaxDistance = 50000.0f; // [m]

// u = sqrt(太陽との相対方位 / π)、v = 0.5 + 0.5·sign(cosθ)·sqrt(|cosθ|)（地形が並ぶ地平線付近を密に）。
float2 AerialLutDirectionUv(float3 direction, float3 sun)
{
    float2 view = direction.xz;
    float2 light = sun.xz;
    float viewLength = length(view);
    float lightLength = length(light);
    float cosAzimuth =
        viewLength > 0.00001f && lightLength > 0.00001f ? dot(view / viewLength, light / lightLength) : 1.0f;
    float u = sqrt(acos(clamp(cosAzimuth, -1.0f, 1.0f)) / kLutPi);
    float cosZenith = clamp(direction.y, -1.0f, 1.0f);
    float v = 0.5f + 0.5f * sign(cosZenith) * sqrt(abs(cosZenith));
    return float2(u, v);
}

float3 AerialLutDirection(float2 uv, float3 sun)
{
    float signedRoot = uv.y * 2.0f - 1.0f;
    float cosZenith = sign(signedRoot) * signedRoot * signedRoot;
    float sinZenith = sqrt(saturate(1.0f - cosZenith * cosZenith));
    float relativeAzimuth = uv.x * uv.x * kLutPi;
    float sunAzimuth = length(sun.xz) > 0.00001f ? atan2(sun.z, sun.x) : 0.0f;
    float azimuth = sunAzimuth + relativeAzimuth;
    return float3(sinZenith * cos(azimuth), cosZenith, sinZenith * sin(azimuth));
}

// スライス i（0 始まり）が表す距離。距離 ∝ スライス² で近距離を細かくする。
float AerialLutSliceDistance(float slice)
{
    float w = (slice + 1.0f) / (float)kAerialLutSize.z;
    return kAerialMaxDistance * w * w;
}

// --- 多重散乱 LUT：（太陽天頂角の cos、高度）---
float2 MultiScatterLutUv(float radius, float sunCosZenith)
{
    float2 uv = float2(sunCosZenith * 0.5f + 0.5f,
                       saturate((radius - kLutGroundRadius) / (kLutAtmosphereRadius - kLutGroundRadius)));
    float2 size = float2(kMultiScatterLutSize);
    return (uv * (size - 1.0f) + 0.5f) / size;
}

// Shared sun-relative 5-tap hemisphere integration for cloud lighting.
static const float4 kCloudSkyTaps[5] = { // xyz direction in the sun frame, w normalized solid angle
    float4(0.846466982, 0.211324865, 0.488707940, 1.0 / 6.0),
    float4(0.0,         0.211324865, 0.977415879, 1.0 / 6.0),
    float4(-0.846466982,0.211324865, 0.488707940, 1.0 / 6.0),
    float4(0.434736433, 0.788675135, 0.434736433, 0.25),
    float4(-0.434736433,0.788675135, 0.434736433, 0.25)};
// First 15 texels store upper-hemisphere mean radiance at these physical heights.
// The last texel stores ground sky irradiance / pi, a different angular moment.
static const uint kCloudSkyAltitudeCount = 15;
static const float kCloudSkyAltitudes[kCloudSkyAltitudeCount] = {
    2, 250, 500, 1000, 2000, 3500, 5000, 7000, 9000, 12000, 16000, 23000, 34000, 55000, 100000};

// Cloud ambient texture row 0 is the sky; row 1 stores the visible-solar-disc
// mean transmission for one solar elevation (rebuilt as its elevation changes).
static const uint kCloudSunDiscCount = 16;
static const float kCloudSunDiscRadius = 0.00465;
static const float kCloudSunDiscFadeEnd = 3.0;
static const float kCloudSunDiscDuskEnd = -0.087155743; // -5 degrees
static const float kCloudSunDiscDuskFull = -0.069756474; // -4 degrees

float CloudSunDiscSunWeight(float sunY)
{
    return smoothstep(kCloudSunDiscDuskEnd, kCloudSunDiscDuskFull, sunY) *
           (1 - smoothstep(0.0, kCloudSunDiscRadius, sunY));
}

float CloudSunDiscImmersionWeight(float immersion)
{
    // Match the fallback at first contact, including the tiny difference
    // between the old area approximation and the fitted horizon coordinate.
    return smoothstep(-1.0, -0.98, immersion) * (1 - smoothstep(1.0, kCloudSunDiscFadeEnd, immersion));
}

bool CloudSunDiscInAtmosphere(float altitude)
{
    return altitude >= 0 && altitude <= kLutAtmosphereRadius - kLutGroundRadius;
}

float CloudSunDiscHorizonImmersion(float altitude, float sunY)
{
    const float h = max(altitude, 0);
    const float tangent = sqrt(h * (2 * kLutGroundRadius + h));
    return (kLutGroundRadius * sunY + tangent * sqrt(saturate(1 - sunY * sunY))) /
           ((kLutGroundRadius + h) * kCloudSunDiscRadius);
}

float CloudSunDiscAltitude(float immersion, float sunY)
{
    const float s = immersion * kCloudSunDiscRadius;
    const float h = max(s * sqrt(saturate(1 - sunY * sunY)) - sunY * sqrt(saturate(1 - s * s)), 0);
    const float c = sqrt(saturate(1 - h * h));
    return kLutGroundRadius * h * h / max(c * (1 + c), 1e-6);
}
#endif
