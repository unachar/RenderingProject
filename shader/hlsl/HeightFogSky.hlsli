#ifndef HEIGHT_FOG_SKY_HLSLI
#define HEIGHT_FOG_SKY_HLSLI
// =============================================================================================
// 高さフォグの照明と遠景の大気のかすみ（後処理用：AtmosphereGBufferPS、CloudCompositePS）
//   前提：common.hlsl（SHADER_POSTPROCESS）、SKY_LUT 付きの SkyAtmosphere.hlsli（t40/t41、s4）、
//   CloudMedium.hlsli（太陽の選択と雲の影）。遠景のかすみの 3D LUT は t40 space1。
//   入射光：
//     ・太陽 … シーンの太陽ライト × 位相関数 × 霧の自己遮蔽 × 雲の影（多重散乱の近似込み）
//     ・空   … 大気 LUT（SkyView）を上半球で平均した放射輝度と、地表の照り返し（等方位相で近似）
//     ・月   … 空と同じ仮想の月（影なし）
// =============================================================================================
#include "HeightFog.hlsli"
#include "HeightFogShadowSampling.hlsli"

Texture3D<float4> AerialPerspectiveLut : register(t40, space1);

float3 HeightFogSkyRadiance(float3 direction, float3 towardSun, float viewHeight)
{
    float3 sky;
    float3 viewTransmission;
    if (!SampleSkyViewLut(direction, towardSun, viewHeight, sky, viewTransmission))
    {
        // LUT が未構築・無効のときは解析的な単一散乱へフォールバックする（低品質で十分）。
        float3 origin = float3(0.0f, viewHeight, 0.0f);
        float endDistance = max(SkySphereIntersection(origin, direction, kLutAtmosphereRadius).y, 0.0f);
        MarchPhysicalSky(direction, origin, towardSun, endDistance, 4, 1, sky, viewTransmission);
    }
    return sky;
}

// 視線方位の地平線付近の物理空 LUT と上半球平均を結合した環境放射輝度。
// 太陽方向は暖色の大気光、反太陽方向は澄んだ青色の空気遠近となり、地平線の空へ自然に溶け込む。
float3 HeightFogAmbientRadiance(float3 viewDir, float3 towardSun, float3 sunIrradiance)
{
    float viewHeight = kLutGroundRadius + max(AtmosphereCamera.y, 2.0f);
    float3 upper = float3(0.0f, 0.0f, 0.0f);
    // Camera altitude and sun direction are uniform. Split the five fixed
    // directions over active lanes, including waves at the cloud silhouette.
    const uint active = max(WaveActiveCountBits(true), 1u);
    [loop] for (uint sampleIndex = WavePrefixCountBits(true); sampleIndex < kHeightFogSkySampleCount; sampleIndex += active)
    {
        upper += HeightFogSkyRadiance(kHeightFogSkyDirections[sampleIndex], towardSun, viewHeight);
    }
    float skyScale = max(SkyParameters.z, 0.0f) * max(HeightFogParams2.w, 0.0f);
    upper = WaveActiveSum(upper) * (skyScale / (float)kHeightFogSkySampleCount);

    float3 horizonDir = normalize(float3(viewDir.x, max(viewDir.y, 0.05f), viewDir.z));
    float3 directionalSky = HeightFogSkyRadiance(horizonDir, towardSun, viewHeight) * skyScale;
    float3 blendedSky = lerp(upper, directionalSky, 0.55f);
    return HeightFogAmbientFromSky(blendedSky, towardSun, sunIrradiance);
}

// レイ 1 本の間は一定とみなす照明。
struct HeightFogRayLighting
{
    int SunIndex;            // シーンのライト番号（無ければ -1）
    float3 TowardSun;
    float3 SunIrradiance;
    bool SunLit;
    float3 SunPhases;        // HeightFogSunPhases（オクターブごとの重み × 位相）
    float3 UnshadowedRadiance; // 空・地表の照り返し・月（影を追わない光）× 位相
};

HeightFogRayLighting HeightFogPrepareRayLighting(float3 cameraPos, float3 viewDir)
{
    HeightFogRayLighting lighting;
    // 太陽：空と同じ Sun エンティティのライト（色と強さは地表の照明と同じ）。
    lighting.SunIndex = CloudSunIndex();
    lighting.TowardSun = SafeNormalizeCommon(SkySunDirection.xyz, float3(0.0f, 1.0f, 0.0f));
    lighting.SunIrradiance = float3(0.0f, 0.0f, 0.0f);
    if (lighting.SunIndex >= 0)
    {
        lighting.TowardSun = SafeNormalizeCommon(LightDirections[lighting.SunIndex].xyz, lighting.TowardSun);
        lighting.SunIrradiance =
            max(LightColors[lighting.SunIndex].rgb, 0.0f) * max(LightColors[lighting.SunIndex].a, 0.0f);
    }
    lighting.SunLit = any(lighting.SunIrradiance > 0.0f) && lighting.TowardSun.y > -0.02f;
    lighting.SunPhases = HeightFogSunPhases(dot(viewDir, lighting.TowardSun));

    float3 moonDirection = VirtualMoonDirection();
    float3 moonIrradiance =
        VirtualMoonIrradiance() * CelestialAtmosphereTransmission(max(cameraPos.y, 0.0f), moonDirection);
    lighting.UnshadowedRadiance =
        HeightFogAmbientRadiance(viewDir, lighting.TowardSun, lighting.SunLit ? lighting.SunIrradiance : 0.0f) +
        moonIrradiance * HeightFogPhase(dot(viewDir, moonDirection), HeightFogParams1.w);
    return lighting;
}

// 雲の手前の霧。格子内は実際の受光点で評価し、外へ出る分だけ直接追跡で補う。
float HeightFogCloudTap(inout CloudShaftPath path, float3 start, float3 span, float3 p, float u, float oldT,
                        float blend, HeightFogShadowMeasure m, float2 activeMass)
{
    if (p.y >= path.top) return 1;

    float w = 0, grid = 0;
    [branch] if (path.relativeSpacing > 0)
    {
        float3 coord = CloudSunGridCoord(p);
        w = CloudShaftGridConfidence(coord.xy, path.relativeSpacing);
        [branch] if (w > 0) grid = CloudShaftColumnVisibility(coord, path.relativeSpacing, w);
        if (w >= 1) return grid;
    }
    // 9/10 点の格子から外れる時も直接追跡は最大 8 点。等距離のアンカーを残すと
    // 濃霧の全サンプルが同じ遠方の雲影になってしまう。受光点と同じ測度で補間する。
    // どちらの座標も単調増加するので、混ぜても一度通過したセルへ戻らない。
    float q = 0;
    if (path.count > 1)
    {
        float coord = (oldT - path.active.x) / max(path.active.y - path.active.x, 1e-7f);
        [branch] if (blend > 0)
            coord = lerp(coord, (u - activeMass.x) / max(activeMass.y - activeMass.x, 1e-7f), blend);
        q = clamp(coord * 8.0f - 0.5f, 0.0f, 7.0f);
    }
    int cell = min((int)q, 6);
    [branch] if (path.count == 1 || cell != path.cell)
    {
        bool advance = cell == path.cell + 1;
        if (advance) path.visibility.x = path.visibility.y;
        [loop] for (int j = advance ? 1 : 0; j < min((int)path.count, 2); ++j)
        {
            float3 source = p;
            if (path.count > 1)
            {
                float k = (cell + j + 0.5f) * 0.125f;
                source = path.start + path.span * k;
                [branch] if (blend > 0)
                {
                    float sourceU = lerp(activeMass.x, activeMass.y, k);
                    float quantile = clamp(HeightFogShadowSample(m, sourceU), path.active.x, path.active.y);
                    float anchor = lerp(lerp(path.active.x, path.active.y, k), quantile, blend);
                    source = start + span * anchor;
                }
            }
            float depth = CloudMarchOpticalDepth(source, path.sun, CloudTrace.x, 2 * CloudSolarRadius);
            float v = exp(-depth * CloudShape.w * CloudSunDepthScale() * CloudTemporal.w);
            if (j == 0) path.visibility.x = v; else path.visibility.y = v;
        }
        path.cell = cell;
    }
    return lerp(lerp(path.visibility.x, path.visibility.y, q - cell), grid, w);
}

float HeightFogCloudVisibility(float3 start, float3 ray, float lengthToEnd, float3 sun, float segmentT)
{
    if (CloudTrace.z < 0.5f || CloudTemporal.w <= 0.0f) return 1.0f;
    if (sun.y <= 0.0f) return 0.0f;
    if (start.y >= CloudHeightBounds().y && ray.y >= 0.0f) return 1.0f;

    int count = CloudSunGridMatches(sun) ? clamp((int)CloudSunSampling.z / 4, 8, 10) : 8;
    float3 span = ray * lengthToEnd;
    CloudShaftPath path = PrepareCloudShaftPath(start, start + span, sun, count);
    if (path.count == 0) return 1;
    float y0 = start.y - HeightFogParams0.z;
    HeightFogShadowMeasure m = HeightFogPrepareShadowMeasure(y0, y0 + span.y, lengthToEnd);

    // 薄くほぼ一様な霧は、周期的な雲模様と干渉しにくい従来の二次分布を維持する。
    // 霧の厚さや高度差が増すと、透過率の差が等しくなる位置・重みへ連続に移す。
    float blend = smoothstep(1.0f, 4.0f, max(m.tau, abs(m.heightDelta)));
    // 中間域でも直接追跡点に極端な重みが残らないよう、測度の移行を前倒しする。
    blend *= 2.0f - blend;
    float2 activeMass = float2(0, 1);
    if (blend > 0 && path.count > 1 && (path.active.x > 0 || path.active.y < 1))
    {
        // 雲頂の交点より先（または手前）は遮蔽されない。直接追跡の予算を有効域内に保つ。
        float crossT = path.active.x > 0 ? path.active.x : path.active.y;
        float tau = HeightFogOpticalDepth(y0, y0 + span.y * crossT, lengthToEnd * crossT);
        float mCross = saturate(m.tau < 0.01f ? tau / max(m.tau, 1e-30f) * (1.0f + 0.5f * (m.tau - tau))
                                             : (1.0f - exp(-tau)) / m.opacity);
        if (path.active.x > 0) activeMass.x = mCross; else activeMass.y = mCross;
    }

    float sum = 0, previous = 0, viewT = 1;
    const bool transparent = segmentT > 0.99999f;
    const float norm = transparent ? 1.0f : 1.0f - segmentT;
    [loop] for (int i = 0; i < count; ++i)
    {
        float edge = (float)(i + 1) / (float)count;
        float next = edge * edge;
        float oldT = 0.5f * (previous + next);
        float weight = norm / count;
        [branch] if (blend < 1)
        {
            float d = lengthToEnd * next;
            float nextT = exp(-HeightFogOpticalDepth(y0, y0 + ray.y * d, d));
            float original = transparent ? next - previous : max(viewT - nextT, 0.0f);
            weight = lerp(original, norm / count, blend);
            viewT = nextT;
        }
        if (weight > 0)
        {
            float u = (i + 0.5f) / (float)count;
            float t = oldT;
            [branch] if (blend > 0) t = lerp(t, HeightFogShadowSample(m, u), blend);
            sum += weight * HeightFogCloudTap(path, start, span, start + ray * (lengthToEnd * t), u, oldT, blend, m, activeMass);
        }
        previous = next;
    }
    return saturate(sum / norm);
}

// シーンの影を追わない区間でも、太陽方向の雲の厚さは区間全体で評価する。
// sceneVisibility に地形による太陽遮蔽を渡すことで、山の裏の太陽が山の手前の霧を貫通して光るのを防ぐ。
void HeightFogIntegrateAnalytic(HeightFogRayLighting lighting, float3 start, float3 viewDir, float segmentLength,
                                inout float3 scattering, inout float transmittance, float sceneVisibility = 1.0f)
{
    if (segmentLength <= 0.001f || transmittance <= 0.002f)
    {
        return;
    }
    float startHeight = start.y - HeightFogParams0.z;
    float endHeight = startHeight + viewDir.y * segmentLength;
    float segmentTransmittance = exp(-HeightFogOpticalDepth(startHeight, endHeight, segmentLength));
    float3 representative = start + viewDir * min(segmentLength, 2000.0f) * 0.5f;
    float sunResponse = 0.0f;
    if (lighting.SunLit)
    {
        // 雲で遮られた直射光は、霧の高次散乱の近似で復活させない。
        sunResponse = HeightFogCloudVisibility(start, viewDir, segmentLength, lighting.TowardSun, segmentTransmittance) *
                      HeightFogSunResponse(lighting.SunPhases,
                                           HeightFogLightOpticalDepth(representative, lighting.TowardSun),
                                           sceneVisibility);
    }
    float3 albedo = saturate(HeightFogParams1.rgb);
    scattering += transmittance * albedo * (lighting.SunIrradiance * sunResponse + lighting.UnshadowedRadiance) *
                  (1.0f - segmentTransmittance);
    transmittance *= segmentTransmittance;
}

// =============================================================================================
// 遠景の大気のかすみ（Aerial Perspective）
//   AtmosphereLutCS の BuildAerialPerspective が作る（方向 × 距離）の 3D LUT を引く。空と同じ大気
//   （レイリー・ミー・オゾン、多重散乱、惑星の影）なので、遠くの山ほど青く霞み、朝夕は茜色に沈んで空へ溶け込む。
//   戻り値：rgb = 入射散乱、a = 透過率（波長平均）。
// =============================================================================================
float4 SampleAerialPerspective(float3 viewDir, float worldDistance)
{
    float distanceScale = HeightFogParams2.z;
    [branch] if (distanceScale <= 0.0f || worldDistance <= 0.0f)
    {
        return float4(0.0f, 0.0f, 0.0f, 1.0f);
    }
    float3 towardSun = SafeNormalizeCommon(SkySunDirection.xyz, float3(0.0f, 1.0f, 0.0f));
    float2 directionUv = AerialLutDirectionUv(viewDir, towardSun);
    float2 lutSize = float2(kAerialLutSize.xy);
    directionUv = (directionUv * (lutSize - 1.0f) + 0.5f) / lutSize;

    // スライス i の距離は D·((i + 1) / N)²。連続のスライス位置 w - 1 で引き、最初のスライスより手前は
    // カメラ（かすみ無し）へ向けて線形に弱める。
    float sliceCount = (float)kAerialLutSize.z;
    float w = sqrt(saturate(worldDistance * distanceScale / kAerialMaxDistance)) * sliceCount;
    float slice = max(w - 1.0f, 0.0f);
    float4 aerial = AerialPerspectiveLut.SampleLevel(SkyLutSampler, float3(directionUv, (slice + 0.5f) / sliceCount), 0);
    // 最初のスライスはカメラから約 49 m。w は距離ではなく距離の平方根。
    // セル内一定の散乱源を仮定し、S(d)/S(D) = (1-T(D)^(d/D))/(1-T(D)) とする。
    [branch] if (w < 1.0f)
    {
        float fraction = w * w;
        // FP16 で完全不透明に丸められた終点から無限大の消散を推定しない。
        float opacity = clamp(aerial.a, 0.0f, 1.0f - 1.0f / 8192.0f);
        float weight;
        if (opacity < 0.01f)
        {
            // 小さい不透明度での二項展開。真空での極限は d/D。
            float rest = 1.0f - fraction;
            weight = fraction * (1.0f + rest * opacity * (0.5f + (2.0f - fraction) * opacity / 6.0f));
        }
        else
        {
            float tau = -log(1.0f - opacity) * fraction;
            float partial = tau < 0.01f ? tau * (1.0f - tau * (0.5f - tau / 6.0f)) : 1.0f - exp(-tau);
            weight = partial / opacity;
        }
        aerial *= weight;
    }
    return float4(aerial.rgb * max(SkyParameters.z, 0.0f), saturate(1.0f - aerial.a));
}

// 高さフォグ（中）と大気のかすみ（奥）を 1 つの媒質にまとめる：rgb = 入射散乱、a = 透過率。
float4 CombineHeightFogAndAerial(float3 fogScattering, float fogTransmittance, float4 aerial)
{
    return float4(fogScattering + fogTransmittance * aerial.rgb, fogTransmittance * aerial.a);
}
#endif
