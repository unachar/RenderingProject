#ifndef REFLECTION_MEDIA_HLSLI
#define REFLECTION_MEDIA_HLSLI
// =============================================================================================
// 反射レイの霧：水面などから反射先（物体または空）までの区間にある媒質を、その先の光に掛ける。
//   画面ではカメラから水面までの霧を大気パスとフロクセルフォグが掛けるので、ここでは反射側の区間だけを扱う。
//   ・高さフォグ（HeightFog.hlsli）… 区間を 1 つの代表点で照らす近似（大気パスの解析的な区間と同じ光源）
//   ・大気の媒質（AtmosphereParams）… 画面ではフロクセルフォグが積分する。同じ消散と散乱の式で、
//     カメラ → 水面 → 反射先の道のりのうちフロクセルの範囲（HeightFogParams4.y）に入る分だけ掛ける。
//   ・遠景の大気のかすみ（Aerial perspective）… 画面では大気パスが 3D LUT で物体に掛ける。反射のヒットには
//     地表付近の消散係数と地平線方向の空の色から、閉じた式で近似して掛ける（空のミスは空の色が含む）。
//   局所フォグ、ライトのボリューム密度、MegaLights の光芒、シーンの影は扱わない。
//   前提：common.hlsl、SkyAtmosphere.hlsli（EvaluatePhysicalSkyFast）、CloudMedium.hlsli（CloudSunVisibility）、
//   HeightFog.hlsli。sunIrradiance はシーンの Sun の照度（地表の照明と同じ色と強さ）。
// =============================================================================================
#include "HeightFog.hlsli"

float3 ApplyReflectionHeightFog(float3 origin, float3 direction, float distance, float3 sunIrradiance,
                                float3 radiance)
{
    [branch] if (!HeightFogEnabled() || distance <= 0.0f)
    {
        return radiance;
    }
    float startHeight = origin.y - HeightFogParams0.z;
    float endHeight = startHeight + direction.y * distance;
    float segmentTransmittance = exp(-HeightFogOpticalDepth(startHeight, endHeight, distance));
    [branch] if (segmentTransmittance > 0.999f)
    {
        return radiance; // 霧がほとんど無い区間では光源の評価を省く
    }

    float3 towardSun = SafeNormalizeCommon(SkySunDirection.xyz, float3(0.0f, 1.0f, 0.0f));
    float3 representative = origin + direction * (min(distance, 2000.0f) * 0.5f);
    float3 sunScattering = 0.0f;
    [branch] if (any(sunIrradiance > 0.0f) && towardSun.y > -0.02f)
    {
        float response = HeightFogSunResponse(HeightFogSunPhases(dot(direction, towardSun)),
                                              HeightFogLightOpticalDepth(representative, towardSun), 1.0f);
        sunScattering = sunIrradiance * response * CloudSunVisibility(representative);
    }

    // 空と地表の照り返し（影を追わない光）と月。
    float3 upperSky = 0.0f;
    [unroll] for (int s = 0; s < kHeightFogSkySampleCount; ++s)
    {
        upperSky += EvaluatePhysicalSkyFast(kHeightFogSkyDirections[s], 0.01f, false);
    }
    upperSky *= max(HeightFogParams2.w, 0.0f) / (float)kHeightFogSkySampleCount;
    float3 moonDirection = VirtualMoonDirection();
    float3 moonIrradiance =
        VirtualMoonIrradiance() * CelestialAtmosphereTransmission(max(origin.y, 0.0f), moonDirection);
    float3 unshadowed = HeightFogAmbientFromSky(upperSky, towardSun, sunIrradiance) +
                        moonIrradiance * HeightFogPhase(dot(direction, moonDirection), HeightFogParams1.w);

    float3 albedo = saturate(HeightFogParams1.rgb);
    float3 inScattering = albedo * (sunScattering + unshadowed) * (1.0f - segmentTransmittance);
    return radiance * segmentTransmittance + inScattering;
}

// 大気の媒質（密度 = AtmosphereParams0.w · exp(-AtmosphereParams1.x · 高さ)）の、直線区間に沿った密度の積分。
float ReflectionAtmosphereColumn(float startHeight, float endHeight, float pathLength)
{
    float density = max(AtmosphereParams0.w, 0.0f);
    float falloff = max(AtmosphereParams1.x, 0.0f);
    float low = max(min(startHeight, endHeight), 0.0f);
    float high = max(max(startHeight, endHeight), 0.0f);
    float heightChange = high - low;
    // 高さ 0 より下は密度一定（AtmosphereDensityCommon と同じ）。ほぼ水平なら中点の密度で近似する。
    [branch] if (falloff * heightChange < 0.001f)
    {
        return density * exp(-falloff * 0.5f * (low + high)) * pathLength;
    }
    float belowFraction = 0.0f;
    if (min(startHeight, endHeight) < 0.0f)
    {
        belowFraction = -min(startHeight, endHeight) / abs(endHeight - startHeight);
    }
    float aboveLength = pathLength * (1.0f - belowFraction);
    float above = aboveLength * (exp(-falloff * low) - exp(-falloff * high)) / (falloff * heightChange);
    return density * (pathLength * belowFraction + above);
}

// cameraDistance：カメラから反射の始点（水面）までの距離。
float3 ApplyReflectionAtmosphereMedium(float3 origin, float3 direction, float distance, float cameraDistance,
                                       float3 sunIrradiance, float3 radiance)
{
    [branch] if (AtmosphereParams0.x < 0.5f || AtmosphereParams0.w <= 0.0f)
    {
        return radiance;
    }
    float froxelFar = HeightFogParams4.y;
    float pathLength = distance;
    if (froxelFar > 0.0f)
    {
        pathLength = min(distance, max(froxelFar - cameraDistance, 0.0f));
    }
    [branch] if (pathLength <= 0.0f)
    {
        return radiance;
    }
    float column = ReflectionAtmosphereColumn(origin.y, origin.y + direction.y * pathLength, pathLength);
    float scaledColumn = column * max(AtmosphereParams1.w, 0.0001f); // 消散と散乱に共通の距離スケール込み
    float opticalDepth = max(AtmosphereParams1.y, 0.0f) * scaledColumn;
    float transmittance = exp(-opticalDepth);

    // 密度 1 あたりの散乱光（フロクセルフォグと同じ式）。空の環境光は昼の明るさで変わる。
    float daylight = SkyParameters.y;
    float3 ambientColor = float3(0.35f * daylight + 0.01f, 0.45f * daylight + 0.012f, 0.6f * daylight + 0.02f);
    float3 source = ambientColor * max(AtmosphereColor1.a, 0.0f);
    float shaftStrength = max(AtmosphereColor0.a, 0.0f);
    [branch] if (shaftStrength > 0.0f && any(sunIrradiance > 0.0f))
    {
        float3 towardSun = SafeNormalizeCommon(SkySunDirection.xyz, float3(0.0f, 1.0f, 0.0f));
        float3 midpoint = origin + direction * (0.5f * pathLength);
        source += AtmosphereSingleScatterFromDensityCommon(1.0f, -direction, towardSun, sunIrradiance) *
                  shaftStrength * CloudSunVisibility(midpoint);
    }
    // 散乱は区間の手前ほど多く届く：∫ σs e^{-τ(s)} ds = σs · L · (1 - T) / τ（密度に比例する散乱）。
    float escape = opticalDepth > 1e-4f ? (1.0f - transmittance) / opticalDepth : 1.0f - 0.5f * opticalDepth;
    return radiance * transmittance + source * scaledColumn * escape;
}

// 遠景の大気のかすみ。反射の区間は地表付近でほぼ水平なので、密度は始点の高度で一定とみなし、
// 透過率 T = exp(-β·d)、散乱光 = (1 - T) · 同じ向きの地平線付近の空（十分長い水平な道のりの散乱光の極限）とする。
// d は大気パスと同じ換算（HeightFogParams2.z = Aerial Distance Scale、0 = 無効）。
float3 ApplyReflectionAerialPerspective(float3 origin, float3 direction, float distance, float3 radiance)
{
    float distanceScale = HeightFogParams2.z;
    [branch] if (distanceScale <= 0.0f || distance <= 0.0f || SkyParameters.x < 0.5f)
    {
        return radiance;
    }
    float densityScale = max(AtmosphereParams0.w, 0.0f) / 0.36f; // SkyAtmosphere.hlsli と同じ換算
    float3 density = AtmosphereDensityAtAltitude(max(origin.y, 0.0f));
    float3 extinction = (kBaseBetaRayleigh * max(AtmosphereParams0.y, 0.0f) / 0.42f * density.x +
                         kBaseBetaMie * kMieExtinctionScale * max(AtmosphereParams0.z, 0.0f) / 0.075f * density.y +
                         kBaseBetaOzone * density.z) *
                        densityScale;
    float3 transmittance = exp(-extinction * distance * distanceScale);
    [branch] if (all(transmittance > 0.999f))
    {
        return radiance;
    }
    float3 horizon = normalize(float3(direction.x, clamp(direction.y, 0.02f, 0.2f), direction.z));
    float3 horizonSky = EvaluatePhysicalSkyFast(horizon, 0.01f, false);
    return radiance * transmittance + horizonSky * (1.0f - transmittance);
}

// 物体に当たった反射レイ：奥から順に、大気のかすみ、区間 [0, distance] の高さフォグ、大気の媒質を掛ける
// （大気パスの合成順と同じ）。
float3 ApplyReflectionMedia(float3 origin, float3 direction, float distance, float cameraDistance,
                            float3 sunIrradiance, float3 radiance)
{
    radiance = ApplyReflectionAerialPerspective(origin, direction, distance, radiance);
    radiance = ApplyReflectionHeightFog(origin, direction, distance, sunIrradiance, radiance);
    return ApplyReflectionAtmosphereMedium(origin, direction, distance, cameraDistance, sunIrradiance, radiance);
}
#endif
