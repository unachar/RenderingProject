#define CLOUD_SUN_VOLUME_REGISTER t37
#define CLOUD_USE_SKY_AMBIENT_LUT 1
#include "CloudCommon.hlsli"
#include "CloudMediaInFront.hlsli"

// 背景の空が雲で隠れた分だけ、雲底までの空気による単一散乱を戻す。
// フロクセルが覆う手前の区間は重ねない。画面外の雲も太陽を遮る。
float3 CloudGapScattering(float3 eye, float3 ray, float cloudDistance, float opacity, float2 uv)
{
    int sunIndex = CloudSunIndex();
    float strength = AtmosphereColor0.a;
    float3 sun = SafeNormalizeCommon(SkySunDirection.xyz, float3(0, 1, 0));
    float height = CloudHeightBounds().x - eye.y;
    [branch] if (CloudQuality.z != 0 || sunIndex < 0 || AtmosphereParams0.x < 0.5 ||
                 strength <= 0 || opacity < 0.001 || height <= 0 || sun.y <= 0 ||
                 CloudTemporal.w <= 0 || CloudTrace.z < 0.5 || CloudQuality.w == 0)
        return 0;

    // Clip the finite ray only if it actually crosses the cloud base.
    float extent = cloudDistance;
    if (ray.y * extent > height)
        extent = height / ray.y;
    // 密度が指数関数的に小さくなる高空にはステップを割かない。
    if (AtmosphereParams1.x > 0)
    {
        float ceiling = max(-eye.y, 0) + 10 / AtmosphereParams1.x;
        if (ray.y * extent > ceiling)
            extent = ceiling / ray.y;
    }
    float start = HeightFogParams4.y;
    if (extent <= start)
        return 0;
    // フル解像度の雲間ゴッドレイは後ろにぼかしフィルタを持たないため、
    // 十分なステップ数と穏やかな 4×4 Bayer ミラーペアジッターでカメラ移動時のちらつきと縞を両方防ぐ。
    const int count = clamp((int)CloudSunSampling.z / 3, 10, 16);
    float stepLength = (extent - start) / (float)count;
    const float bayer4x4[16] = {
        0.0625f, 0.5625f, 0.1875f, 0.6875f,
        0.8125f, 0.3125f, 0.9375f, 0.4375f,
        0.2500f, 0.7500f, 0.1250f, 0.6250f,
        1.0000f, 0.5000f, 0.8750f, 0.3750f
    };
    int2 jitterCell = int2(floor(uv * CloudExtent.xy)) & 3;
    float spatialJitter = clamp(bayer4x4[jitterCell.y * 4 + jitterCell.x] - 0.03125f, 0.03125f, 0.96875f);
    float jitter = lerp(0.5f, spatialJitter, 0.20f * CloudLighting.w);
    float viewT = 1.0f;
    float illuminated = 0.0f;
    float sigma = max(AtmosphereParams1.y, 0.0f);
    // シーンの太陽ライトは地表に届く日射（自動調整では大気による色づきも込み）。雲底より下の空気は
    // 地表に近いので、そのまま使う。大気の透過率を掛けると色づきが二重になる（高さフォグと同じ扱い）。
    float3 sunlight = max(0, LightColors[sunIndex].rgb * LightColors[sunIndex].w);
    float3 source = AtmosphereSingleScatterFromDensityCommon(1, -ray, sun, sunlight);
    // No mass or no scattered sunlight means every shadowed stratum contributes zero.
    // Test the clamped factors separately, not their product (tiny nonzero factors may underflow).
    // Preserve signed source channels; zero extinction alone still scatters.
    float baseDensity = max(AtmosphereParams0.w, 0.0f);
    float distanceScale = max(AtmosphereParams1.w, 0.0f);
    float minMassFactor = min(baseDensity, distanceScale);
    [branch] if (minMassFactor == 0.0f || all(source == 0.0f))
    {
        // Keep the original integral for out-of-range inputs that may overflow before a zero
        // multiplier is applied. For valid shadow data visibility <= 1; height can only lower
        // density. Allow a factor of two for floating-point error in the mass approximation.
        float maxColumn = baseDensity * stepLength;
        float maxMass = maxColumn * distanceScale;
        if (CloudShape.w >= 0.0f && isfinite(maxColumn) && isfinite(maxMass * (2.0f * count)))
            return source * minMassFactor;
    }
    CloudShaftPath path = PrepareCloudShaftPath(eye + ray * start, eye + ray * extent, sun, count);
    [loop] for (int i = 0; i < count; ++i)
    {
        if (viewT < 0.005f)
        {
            break;
        }
        // Mirror each pair so a Bayer cell does not bias the whole ray toward one side of a shaft.
        // Center the unpaired last stratum when the authoring budget yields an odd count.
        float offset = ((i & 1) != 0) ? 1.0f - jitter : (i + 1 == count ? 0.5f : jitter);
        float3 samplePos = eye + ray * (start + ((float)i + offset) * stepLength);
        float visibility = CloudShaftTraceVisibility(path, samplePos, ((float)i + offset) / (float)count);
        float density = AtmosphereDensityCommon(eye + ray * (start + ((float)i + 0.5f) * stepLength));
        float mass = density * stepLength * max(AtmosphereParams1.w, 0.0f);
        float tau = sigma * mass;
        float segmentT = exp(-tau);
        float integral = tau < 0.001f ? mass * (1.0f - 0.5f * tau) : (1.0f - segmentT) / max(sigma, 1e-8f);
        illuminated += viewT * integral * visibility;
        viewT *= segmentT;
    }
    return source * illuminated * opacity * strength;
}

// 画面のピクセル（uv）の視線で、雲の手前にある霧とかすみを雲に掛ける（CloudMediaInFront.hlsli を参照）。
float4 ApplyMediaInFrontOfCloud(float4 cloud, float2 uv, float cloudDistance, bool background)
{
    // All media terms vanish for unit transmittance. Preserve any residual
    // RGB from history (and the target clamp); near-unity still needs the solar disc.
    [branch] if (cloud.a == 1.0 || CloudQuality.z != 0)
        return CloudTargetColor(cloud);
    float3 origin = CameraRayOrigin(uv, PPCameraPos.xyz, PPInvViewProjection);
    float3 viewDir = normalize(ReconstructPostProcessViewRayCommon(uv));
    // 太陽円盤に対してだけ直射光の減衰設定を反映。背景の通常の空は視線透過率を保つ。
    if (CloudQuality.z == 0 && CloudSunIndex() >= 0 && SkySunDirection.y > 0 && CloudSunDepthScale() != 1)
    {
        float angle = length(viewDir - normalize(SkySunDirection.xyz));
        float disc = 1 - smoothstep(CloudSolarRadius, 1.5 * CloudSolarRadius, angle);
        cloud.a = lerp(cloud.a, pow(saturate(cloud.a), CloudSunDepthScale()), disc);
    }
    float4 result = ApplyMediaInFrontOfCloudRay(cloud, origin, viewDir, cloudDistance, background);
    result.rgb += CloudGapScattering(origin, viewDir, cloudDistance, saturate(1 - cloud.a), uv);
    return CloudTargetColor(result);
}

float4 ReconstructCloud(PSInputPostProcess input, float distance, out float cloudDistance)
{
    // 等倍ではレイマーチと合成の画素中心・シーン深度が一致する。UV の丸めで
    // 隣の雲を混ぜず、縮小時と同様に空や透過率 1 の点は距離から除く。
    [branch] if (all(CloudExtent.xy == CloudExtent.zw))
    {
        int3 pixel = int3(input.Position.xy, 0);
        float4 tap = CloudScatteringTransmittance.Load(pixel);
        cloudDistance = CloudTrace.x;
        [branch] if (tap.a < 1 && CloudQuality.z == 0)
        {
            float depth = CloudDepth.Load(pixel).y;
            cloudDistance = depth < CloudTrace.x ? depth : CloudTrace.x;
        }
        return tap;
    }

    float2 position = input.TexCoord * CloudExtent.zw - 0.5;
    int2 origin = int2(floor(position));
    float2 fraction = frac(position);
    float4 cloud = 0;
    float weightedCloudDistance = 0;
    float cloudWeight = 0;
    float totalWeight = 0;
    [unroll] for (int y = 0; y < 2; ++y)
    {
        [unroll] for (int x = 0; x < 2; ++x)
        {
            int2 coord = clamp(origin + int2(x, y), int2(0, 0), int2(CloudExtent.zw) - 1);
            float2 depths = CloudDepth.Load(int3(coord, 0));
            float sceneDistance = depths.x;
            float difference = abs(sceneDistance - distance);
            float tolerance = max(0.1, distance * 0.02);
            float depthWeight = exp(-difference / tolerance);
            // 前景と背景の互換性のないサンプルを完全に除外する。
            if (difference > tolerance * 4)
            {
                depthWeight = 0;
            }
            float2 bilinear = lerp(1 - fraction, fraction, float2(x, y));
            float weight = bilinear.x * bilinear.y * depthWeight;
            float4 tap = CloudScatteringTransmittance.Load(int3(coord, 0));
            cloud += tap * weight;
            totalWeight += weight;

            // 空の奥行きは上限値。履歴に雲の色が残っていても、霧の距離には含めない。
            // レイマーチと同様、不透明度で重み付けした雲の重心を使う。
            float contribution = depths.y < CloudTrace.x ? weight * saturate(1 - tap.a) : 0;
            weightedCloudDistance += depths.y * contribution;
            cloudWeight += contribution;
        }
    }
    if (totalWeight < 0.0001)
    {
        CloudOutput fallback = MarchCloud(input.TexCoord, input.Position.xy, false);
        cloudDistance = fallback.Depth.y;
        return fallback.Color;
    }
    cloudDistance = cloudWeight > 0 ? weightedCloudDistance / cloudWeight : CloudTrace.x;
    return cloud / totalWeight;
}

float4 main(PSInputPostProcess input) : SV_Target0
{
    bool background;
    float distance = SceneRayDistance(input.TexCoord, background);
    // 透視投影の全視線はカメラから出る。前景までの距離が雲層との高低差より
    // 短ければ、縮小バッファに細い物体が写っていなくても再マーチは不要。
    [branch] if (!background && CloudQuality.z == 0 && !CameraProjectionIsOrthographic(PPInvViewProjection))
    {
        const float2 bounds = CloudHeightBounds();
        if (distance < max(bounds.x - PPCameraPos.y, PPCameraPos.y - bounds.y))
        {
            return float4(0, 0, 0, 1);
        }
    }
    // Low-resolution neighbors can contain volume behind a thin opaque
    // silhouette. The opt-in analytic mode has bounded work and can use this
    // pixel's exact depth instead of guessing an interval from a centroid.
    [branch] if (CloudUsesGaussian() && CloudQuality.z == 0 && !background &&
                 distance < CloudTrace.x && any(CloudExtent.xy != CloudExtent.zw))
    {
        const CloudOutput exact = MarchCloud(input.TexCoord, input.Position.xy, false);
        return ApplyMediaInFrontOfCloud(exact.Color, input.TexCoord, min(exact.Depth.y, distance), background);
    }
    float cloudDistance;
    float4 cloud = ReconstructCloud(input, distance, cloudDistance);
    return ApplyMediaInFrontOfCloud(cloud, input.TexCoord, cloudDistance, background);
}
