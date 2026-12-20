#ifndef GLASS_HIT_LIGHTING_INCLUDED
#define GLASS_HIT_LIGHTING_INCLUDED

// 二次ヒットの照明は、ラスタライズされたガラスのマテリアル、モニターやデカールのテクスチャ、
// 主ピクセルのライトタイル、デノイズ済みの太陽光から意図的に独立させる。

float3 GlassEvaluateWorldLight(float3 P, float3 N, float3 V, float3 color, float metallic, float roughness, float f0,
                               float diffuseWeight, float4 directionRange, float4 positionType, float4 extra,
                               float4 lightColor, bool castsShadow, PbrSurfacePrecomputed pbr, float sourceRadius,
                               bool reflectedSun = false)
{
    float3 L;
    float attenuation, volume;
    ResolveSingleLightCommon(P, directionRange, positionType, extra, L, attenuation, volume);
    const bool rectangle = abs(positionType.w - 4.0f) < 0.5f && extra.z >= 0.0f;
    if (rectangle)
    {
        float3 toCenter = positionType.xyz - P;
        L = SafeNormalizeCommon(toCenter, N);
        float fade = saturate(1 - length(toCenter) / max(directionRange.w, 0.01f));
        attenuation = fade * fade;
    }
    if (attenuation <= 1e-6f || lightColor.a <= 0 || dot(N, L) <= 0)
    {
        return 0.0f;
    }
    float3 brdf;
    if (rectangle)
    {
        float3 emitNormal = SafeNormalizeCommon(directionRange.xyz, float3(0, -1, 0));
        brdf = EvaluateRectLightLtcTinted(N, V, P, positionType.xyz, emitNormal, extra.x, extra.y, color,
                                          float3(metallic, roughness, f0), saturate(diffuseWeight).xxx, 1.0f, pbr.F0);
    }
    else
    {
        brdf = EvaluatePbrLobes(N, V, L, pbr, (ShadingModelData)0);
    }
    if (max(brdf.x, max(brdf.y, brdf.z)) <= 1e-6f)
    {
        return 0.0f;
    }
    float3 visibility = 1;
    if (castsShadow && SceneRayFlags.x > 0.5f && SceneRayFlags.z > 0.5f)
    {
        if (positionType.w < 0.5f)
            visibility = TraceSceneDirectionalShadowColor(P, N, L);
        else
            visibility = TraceSceneLocalShadowColor(P, N, L, positionType.xyz, sourceRadius);
    }
    // Match the direct sun at the reflected hit, not the camera-to-surface fog.
    [branch] if (reflectedSun && any(visibility > 0))
    {
        visibility *= CloudSunVisibility(P) * HeightFogLightTransmittance(P, L);
    }
    return brdf * max(lightColor.rgb, 0) * max(lightColor.a, 0) * attenuation * visibility;
}

float3 GlassEvaluateWorldDirect(float3 P, float3 N, float3 V, float3 color, float metallic, float roughness, float f0,
                                float diffuseWeight, bool reflectedHit = false)
{
    float3 result = 0;
    // The primary raster surface's film is not a property of the secondary hit.
    PbrSurfacePrecomputed pbr = BuildPbrSurfacePrecomputed(N, V, color, float3(metallic, roughness, f0), 0.0f, false);
    pbr.DiffuseAlbedoOverPi *= saturate(diffuseWeight);
    bool megaActive = MLForwardGridActive();
    const int reflectedSunIndex = reflectedHit ? CloudSunIndex() : -1;
    uint count = (uint)clamp((int)round(LightCount.x), 0, MAX_SHADER_LIGHTS);
    [loop] for (uint i = 0; i < count; ++i)
    {
        // デカールやモニターのライトにはラスターピクセルが必要なので、別のヒット面で
        // ガラス描画時の座標を使ってサンプリングしない。
        if (LightFlags[i].x < 0.5f || LightFlags[i].w >= 0.5f)
        {
            continue;
        }
        if (megaActive && LightFlags[i].x > 1.5f)
        {
            continue;
        }
        bool shadow = SceneLightCastsShadowCommon(i, LightShadowData[i].x >= -0.5f);
        result += GlassEvaluateWorldLight(P, N, V, color, metallic, roughness, f0, diffuseWeight, LightDirections[i],
                                          LightPositionTypes[i], LightExtras[i], LightColors[i], shadow, pbr,
                                          LightIesProfiles[i].z, (int)i == reflectedSunIndex);
    }
    if (megaActive)
    {
        // セルは主ガラスピクセルではなく、二次ヒットのワールド位置から求める。
        // 画面外のヒットではライトリスト全体へフォールバックする。
        uint cellIndex = MLCellIndexFromWorld(P);
        uint2 cell = uint2(0, MLCounts.x);
        bool hasCell = cellIndex != ML_INVALID_CELL;
        if (hasCell)
        {
            cell = MegaLightCells[cellIndex];
        }
        [loop] for (uint j = 0; j < cell.y; ++j)
        {
            uint index = hasCell ? MegaLightIndices[cell.x + j] : j;
            if (index >= MLCounts.x)
            {
                continue;
            }
            MegaLightData light = MegaLightBuffer[index];
            if (!MLLightAffectsForward(light))
            {
                continue;
            }
            result +=
                GlassEvaluateWorldLight(P, N, V, color, metallic, roughness, f0, diffuseWeight, light.DirectionRange,
                                        light.PositionType, light.Extra, light.Color, MLLightCastsShadow(light), pbr,
                                        light.IesProfile.z);
        }
    }
    return max(result, 0.0f);
}
#endif
