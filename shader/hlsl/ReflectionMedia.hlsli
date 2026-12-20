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
//   前提：common.hlsl、SkyAtmosphere.hlsli（EvaluatePhysicalSkyFast）、CloudMedium.hlsli（CloudShaftSunVisibility）、
//   HeightFog.hlsli。sunIrradiance はシーンの Sun の照度（地表の照明と同じ色と強さ）。
// =============================================================================================
#include "HeightFog.hlsli"

// The camera pass already covers [0, cameraDistance]. For a miss spend only
// the remaining sky budget; a hit always uses its actual reflected length.
float ReflectionSkyFogDistance(float cameraDistance)
{
    // AdvancedEffects composites the full sky froxel range even if the
    // distant height-fog integration limit is shorter than that range.
    return max(max(HeightFogParams2.y, HeightFogParams4.z) - cameraDistance, 0.0f);
}

float ReflectionHeightFogTransmittance(float3 origin, float3 direction, float distance, float cameraDistance)
{
    [branch] if (!HeightFogEnabled() || distance <= 0.0f)
    {
        return 1.0f;
    }
    float startHeight = origin.y - HeightFogParams0.z;
    float endHeight = startHeight + direction.y * distance;
    float tau = HeightFogOpticalDepth(startHeight, endHeight, distance);
    // Match the world-space variation of the near froxel/ray-march path.
    // One stable midpoint is enough for a short reflection; blend back to the
    // analytic mean across many noise cells instead of aliasing one cell.
    float noiseEnd = max(HeightFogParams2.x, HeightFogParams4.y);
    float nearLength = min(distance, max(noiseEnd - cameraDistance, 0.0f));
    [branch] if (HeightFogParams3.x > 0.0f && nearLength > 0.0f)
    {
        float cellSpan = nearLength * HeightFogParams3.y * length(direction * float3(1, 2.5f, 1));
        float weight = rcp(max(1.0f, cellSpan));
        float nearTau = HeightFogOpticalDepth(startHeight, startHeight + direction.y * nearLength, nearLength);
        float variation = HeightFogDensityVariation(origin + direction * (nearLength * 0.5f));
        tau += nearTau * weight * (variation - 1.0f);
    }
    return exp(-max(tau, 0.0f));
}

float3 ReflectionHeightFogSource(float3 origin, float3 direction, float distance, float3 sunIrradiance)
{
    float3 towardSun = SafeNormalizeCommon(SkySunDirection.xyz, float3(0.0f, 1.0f, 0.0f));
    float3 representative = origin + direction * (min(distance, 2000.0f) * 0.5f);
    float3 sunScattering = 0.0f;
    [branch] if (any(sunIrradiance > 0.0f) && towardSun.y > -0.02f)
    {
        float response = HeightFogSunResponse(HeightFogSunPhases(dot(direction, towardSun)),
                                              HeightFogLightOpticalDepth(representative, towardSun), 1.0f);
        sunScattering = sunIrradiance * response * CloudShaftSunVisibility(representative);
    }

    // 空と地表の照り返し（影を追わない光）と月。
    float3 upperSky = 0.0f;
#if defined(SHADER_FORWARD_LIGHTING) && defined(SHADER_RAYTRACING)
    // Sky directions and camera altitude are uniform across the wave. Rank
    // only active pixels so even a partially covered quad evaluates all five.
    const uint lanes = max(WaveActiveCountBits(true), 1u);
    const uint rank = WavePrefixCountBits(true);
    [loop] for (uint s = rank; s < kHeightFogSkySampleCount; s += lanes)
    {
        upperSky += EvaluatePhysicalSkyFast(kHeightFogSkyDirections[s], 0.01f, false);
    }
    upperSky = WaveActiveSum(upperSky);
#else
    [unroll] for (int s = 0; s < kHeightFogSkySampleCount; ++s)
    {
        upperSky += EvaluatePhysicalSkyFast(kHeightFogSkyDirections[s], 0.01f, false);
    }
#endif
    upperSky *= max(HeightFogParams2.w, 0.0f) / (float)kHeightFogSkySampleCount;
    float3 moonDirection = VirtualMoonDirection();
    float3 moonIrradiance =
        VirtualMoonIrradiance() * CelestialAtmosphereTransmission(max(origin.y, 0.0f), moonDirection);
    float3 unshadowed = HeightFogAmbientFromSky(upperSky, towardSun, sunIrradiance) +
                        moonIrradiance * HeightFogPhase(dot(direction, moonDirection), HeightFogParams1.w);

    float3 albedo = saturate(HeightFogParams1.rgb);
    return albedo * (sunScattering + unshadowed);
}

float3 ApplyReflectionHeightFog(float3 origin, float3 direction, float distance, float3 sunIrradiance,
                                float3 radiance, float cameraDistance = 0.0f)
{
    float transmittance = ReflectionHeightFogTransmittance(origin, direction, distance, cameraDistance);
    [branch] if (transmittance >= 1.0f)
    {
        return radiance;
    }
    float3 source = ReflectionHeightFogSource(origin, direction, distance, sunIrradiance);
    return radiance * transmittance + source * (1.0f - transmittance);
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
                                       float3 sunIrradiance, float3 radiance, bool sky = false)
{
    [branch] if (AtmosphereParams0.x < 0.5f || AtmosphereParams0.w <= 0.0f)
    {
        return radiance;
    }
    // Physical sky already includes atmospheric extinction. A disabled sky
    // froxel range (.z) is meaningful even when geometry froxels (.y) are on.
    bool froxel = HeightFogParams4.y > 0.0f;
    float farDistance = sky ? HeightFogParams4.z : HeightFogParams4.y;
    if (!froxel)
    {
        // AtmosphereGBufferPS: the legacy near pass adds light shafts only,
        // out to 100 units, and skips the physical sky entirely.
        if ((sky && SkyParameters.x > 0.5f) || AtmosphereColor0.a <= 0.0001f)
            return radiance;
        farDistance = 100.0f;
    }
    float pathLength = min(distance, max(farDistance - cameraDistance, 0.0f));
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
    float3 source = froxel ? ambientColor * max(AtmosphereColor1.a, 0.0f) : 0.0f;
    float shaftStrength = max(AtmosphereColor0.a, 0.0f);
    [branch] if (shaftStrength > 0.0f && any(sunIrradiance > 0.0f))
    {
        float3 towardSun = SafeNormalizeCommon(SkySunDirection.xyz, float3(0.0f, 1.0f, 0.0f));
        float3 midpoint = origin + direction * (0.5f * pathLength);
        source += AtmosphereSingleScatterFromDensityCommon(1.0f, -direction, towardSun, sunIrradiance) *
                  shaftStrength * CloudShaftSunVisibility(midpoint);
    }
    // 散乱は区間の手前ほど多く届く：∫ σs e^{-τ(s)} ds = σs · L · (1 - T) / τ（密度に比例する散乱）。
    float escape = opticalDepth > 1e-4f ? (1.0f - transmittance) / opticalDepth : 1.0f - 0.5f * opticalDepth;
    return radiance * (froxel ? transmittance : 1.0f) + source * scaledColumn * escape;
}

float3 ApplyReflectionSkyAtmosphere(float3 origin, float3 direction, float cameraDistance,
                                    float3 sunIrradiance, float3 radiance)
{
    float range = HeightFogParams4.y > 0.0f ? HeightFogParams4.z : 100.0f;
    return ApplyReflectionAtmosphereMedium(origin, direction, range, cameraDistance, sunIrradiance, radiance, true);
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
    float3 tau = extinction * (distance * distanceScale);
    [branch] if (!any(tau > 0.0f))
    {
        return radiance;
    }
    float3 transmittance = exp(-tau);
    // 1-exp(-τ) は短い区間で桁落ちする。閾値で散乱を捨てると反射面からの距離で色が跳ねる。
    float3 opacity = float3(tau.x < 0.001f ? tau.x * (1.0f - 0.5f * tau.x) : 1.0f - transmittance.x,
                            tau.y < 0.001f ? tau.y * (1.0f - 0.5f * tau.y) : 1.0f - transmittance.y,
                            tau.z < 0.001f ? tau.z * (1.0f - 0.5f * tau.z) : 1.0f - transmittance.z);
    float3 horizon = normalize(float3(direction.x, clamp(direction.y, 0.02f, 0.2f), direction.z));
    // 空そのものではなく大気内で散乱した光を使う。星・月の円盤を霧の色に混ぜない。
    float viewHeight = kLutGroundRadius + max(AtmosphereCamera.y, 2.0f);
    float3 sun = SafeNormalizeCommon(SkySunDirection.xyz, float3(0, 1, 0));
    float3 sky, viewTransmission;
#ifdef SKY_LUT
    [branch] if (!SampleSkyViewLut(horizon, sun, viewHeight, sky, viewTransmission))
#endif
    {
        float3 eye = float3(0, viewHeight, 0);
        float endDistance = max(SkySphereIntersection(eye, horizon, kLutAtmosphereRadius).y, 0.0f);
        MarchPhysicalSky(horizon, eye, sun, endDistance, 8, 2, sky, viewTransmission);
    }
    return radiance * transmittance + max(sky, 0.0f) * max(SkyParameters.z, 0.0f) * opacity;
}

// 物体に当たった反射レイ：奥から順に、大気のかすみ、区間 [0, distance] の高さフォグ、大気の媒質を掛ける
// （大気パスの合成順と同じ）。
float3 ApplyReflectionMedia(float3 origin, float3 direction, float distance, float cameraDistance,
                            float3 sunIrradiance, float3 radiance)
{
    radiance = ApplyReflectionAerialPerspective(origin, direction, distance, radiance);
    radiance = ApplyReflectionHeightFog(origin, direction, distance, sunIrradiance, radiance, cameraDistance);
    return ApplyReflectionAtmosphereMedium(origin, direction, distance, cameraDistance, sunIrradiance, radiance);
}
#endif
