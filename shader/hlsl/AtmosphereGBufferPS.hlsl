#define SHADER_POSTPROCESS
#define SHADER_3D
#include "common.hlsl"
// 大気 LUT の物理的な空（ルート引数 26、t40/t41、クランプサンプラー s4）。高さフォグの空の光に使う。
#define SKY_LUT 1
#define SKY_LUT_SCATTER_REGISTER t40
#define SKY_LUT_TRANSMISSION_REGISTER t41
#define SKY_LUT_SAMPLER_REGISTER s4
#include "SkyAtmosphere.hlsli"
#define CLOUD_SUN_VOLUME_REGISTER t37
#include "CloudMedium.hlsli"
#include "HeightFogSky.hlsli"
#include "HeightFogShadowSampling.hlsli"

Texture2D<float4> BaseColorTexture : register(t0);
Texture2D<float4> NormalTexture : register(t1);
Texture2D<float> DepthTexture : register(t2);
Texture2D<float4> MaterialTexture : register(t3);
Texture2D<float4> EnvironmentTexture : register(t6);
Texture2DArray<float> ShadowMapTexture : register(t7);

SamplerState TextureSampler : register(s0);
SamplerComparisonState ShadowSampler : register(s1);

struct LocalFogRayResult
{
    float3 Scattering;
    float Transmittance;
};

// 時間固定の 4×4 Bayer 層化ジッター（どの 2×2 近傍も [0, 1] を 1/4 刻みで均等に覆う）。
// 時間蓄積を持たない大気パスでフレームごとにジッターを飛ばすとちかちか点滅するため、
// 空間層化＋DeferredLightingPS の 3×3 深度考慮バイラテラル再構成でちらつきゼロと境目ゼロを両立する。
float AtmosphereSpatialJitter(float2 pixel)
{
    const float bayer4x4[16] = {
        0.0625f, 0.5625f, 0.1875f, 0.6875f,
        0.8125f, 0.3125f, 0.9375f, 0.4375f,
        0.2500f, 0.7500f, 0.1250f, 0.6250f,
        1.0000f, 0.5000f, 0.8750f, 0.3750f
    };
    int2 cell = int2(pixel) & 3;
    return clamp(bayer4x4[cell.y * 4 + cell.x] - 0.03125f, 0.03125f, 0.96875f);
}

// Each 3x3 reconstruction footprint covers nine depth strata. Rotate them
// between intervals without introducing a frame-dependent phase.
float ShaftJitter(float2 pixel, int interval)
{
    uint2 p = uint2(pixel) % 3u;
    uint stratum = (5u * (p.x + 3u * p.y) + 2u * uint(interval)) % 9u;
    return (float(stratum) + 0.5f) / 9.0f;
}

float GetAtmosphereStepCount(float viewDistance)
{
    // Only the final interval is clipped when the ray gains a step.
    float scale = clamp(Flags.w, 0.25f, 1.0f);
    float lowResolutionWeight = saturate((1.0f - scale) / 0.75f);
    int maxSteps = (int)round(lerp(14.0f, 16.0f, lowResolutionWeight));
    return clamp(viewDistance / 6.0f, 10.0f, float(maxSteps));
}

float SampleAtmosphereShadowFast(float3 worldPos, Texture2DArray<float> shadowMap, SamplerComparisonState shadowSampler,
                                 float4x4 lightViewProjection, float4 shadowMapParams, float shadowLayer)
{
    float4 lightClip = mul(float4(worldPos, 1.0f), lightViewProjection);
    if (lightClip.w <= 0.000001f)
    {
        return 1.0f;
    }

    float3 lightNdc = lightClip.xyz / lightClip.w;
    float2 shadowUv = float2(lightNdc.x * 0.5f + 0.5f, -lightNdc.y * 0.5f + 0.5f);

    if (any(shadowUv < 0.0f) || any(shadowUv > 1.0f) || lightNdc.z < 0.0f || lightNdc.z > 1.0f)
    {
        return 1.0f;
    }

    float bias = max(shadowMapParams.y, shadowMapParams.z);
    float currentDepth = lightNdc.z - bias;
    float texelSize = shadowMapParams.x * (1.0f + saturate(AtmosphereCamera.w) * 2.0f);

    const float2 offsets[4] = {float2(-0.5f, -0.5f), float2(0.5f, -0.5f), float2(-0.5f, 0.5f), float2(0.5f, 0.5f)};

    float visibility = 0.0f;
    [unroll] for (int tap = 0; tap < 4; ++tap)
    {
        visibility += shadowMap.SampleCmpLevelZero(
            shadowSampler, float3(shadowUv + offsets[tap] * texelSize, shadowLayer), currentDepth);
    }

    visibility *= 0.25f;
    return lerp(1.0f, visibility, saturate(abs(shadowMapParams.w)));
}

float ComputeAtmosphereShadow(float3 samplePos, float3 lightDir, float4 lightPositionTypeData,
                              float4x4 lightViewProjection, float4 shadowParams, float shadowLayer, bool hasShadow,
                              bool directionalMultiLevel, Texture2DArray<float> shadowMap,
                              SamplerComparisonState shadowSampler)
{
    if (!hasShadow)
    {
        return 1.0f;
    }
#ifdef SHADER_RAYTRACING
    if (SceneRayFlags.x > 0.5f)
    {
        // 平行光源（太陽）は遠方の山脈による遮蔽を正しく反映するため、最大 30 km まで影レイを伸ばす。
        float range = lightPositionTypeData.w < 0.5f
                          ? max(SceneRayParameters.x, 30000.0f)
                          : min(length(lightPositionTypeData.xyz - samplePos), SceneRayParameters.x);
        return TraceSceneShadow(samplePos, lightDir, lightDir, range);
    }
#endif

    bool directional = lightPositionTypeData.w < 0.5f;

    if (directional && directionalMultiLevel && VirtualShadowGlobal.x > 0.5f && VirtualShadowGlobal.x < 1.5f)
    {
        return SampleVirtualAtmosphereShadowMapCommon(samplePos, shadowMap, shadowSampler);
    }

    if (directional && directionalMultiLevel && VirtualShadowGlobal.x > 1.5f)
    {
        return SampleCascadedAtmosphereShadowMapCommon(samplePos, shadowMap, shadowSampler);
    }

    return SampleAtmosphereShadowFast(samplePos, shadowMap, shadowSampler, lightViewProjection, shadowParams,
                                      shadowLayer);
}

float3 EvaluateAtmosphereLight(float3 viewToCamera, float sampleDensity, float3 singleDir, float singleAttenuation,
                               float singleVolume, float4 lightColorData, float4 lightPositionTypeData,
                               float shadowVisibility)
{
    float3 rawSingleColor = max(lightColorData.rgb, float3(0.0f, 0.0f, 0.0f)) * max(lightColorData.a, 0.0f);
    float3 singleColor = rawSingleColor * singleAttenuation;

    float3 shadowedColor = singleColor * shadowVisibility;
    float localLight = step(0.5f, lightPositionTypeData.w);
    float volumeVisibility = lerp(shadowVisibility, max(shadowVisibility, 0.45f), localLight);
    float3 volumeColor = rawSingleColor * sqrt(saturate(singleAttenuation)) * volumeVisibility;

    float volumeLight = step(2.5f, lightPositionTypeData.w) * step(lightPositionTypeData.w, 3.5f);

    float localVolumeStepBoost = lerp(1.0f, 0.35f / max(AtmosphereParams1.w, 0.0001f), localLight);

    float cosTheta = clamp(dot(-singleDir, viewToCamera), -1.0f, 1.0f);
    float rayleighPhase = RayleighPhaseCommon(cosTheta);
    float miePhase = HenyeyGreensteinCommon(cosTheta, AtmosphereParams1.z);
    float phase = saturate(miePhase * 6.0f);

    float shaftBoost = lerp(0.55f, 1.75f, phase) * lerp(1.0f, 2.35f, volumeLight);

    float3 atmospherePhase = AtmosphereColor0.rgb * max(AtmosphereParams0.y, 0.0f) * rayleighPhase +
                             AtmosphereColor1.rgb * max(AtmosphereParams0.z, 0.0f) * miePhase;
    float3 result = atmospherePhase * sampleDensity * shadowedColor * lerp(1.0f, 0.45f, volumeLight);

    float volumeMediumDensity = lerp(sampleDensity, max(AtmosphereParams0.w, 0.0001f), localLight);

    result += volumeColor * singleVolume * volumeMediumDensity * shaftBoost * localVolumeStepBoost *
              lerp(0.22f, lerp(0.82f, 1.05f, volumeLight), localLight);

    return result;
}

// 平行光源の入射方向と散乱位相はレイ上で一定。密度と遮光だけサンプルごとに掛ける。
// 通常の光源解決に定数の種別 0 と単位密度・単位可視性を渡して係数の二重管理を避ける。
float3 DirectionalPhaseResponse(float3 viewToCamera, float4 direction, float4 extra, float4 color)
{
    float3 toLight;
    float attenuation, volume;
    ResolveSingleLightCommon(0.0f, direction, 0.0f, extra, toLight, attenuation, volume);
    return EvaluateAtmosphereLight(viewToCamera, 1.0f, toLight, attenuation, volume, color, 0.0f, 1.0f);
}

bool IntersectRaySphereSegment(float3 rayOrigin, float3 rayDirection, float maxDistance, float3 sphereCenter,
                               float sphereRadius, out float segmentStart, out float segmentEnd)
{
    float3 offset = rayOrigin - sphereCenter;
    float projected = dot(offset, rayDirection);
    float discriminant = projected * projected - (dot(offset, offset) - sphereRadius * sphereRadius);

    if (discriminant <= 0.0f)
    {
        segmentStart = 0.0f;
        segmentEnd = 0.0f;
        return false;
    }

    float root = sqrt(discriminant);
    segmentStart = max(-projected - root, 0.0f);
    segmentEnd = min(-projected + root, maxDistance);
    return segmentEnd > segmentStart + 0.0001f;
}

bool IntersectRayHorizontalCylinderSegment(float3 rayOrigin, float3 rayDirection, float maxDistance,
                                           float3 cylinderCenter, float cylinderRadius, out float segmentStart,
                                           out float segmentEnd)
{
    float2 offset = rayOrigin.xz - cylinderCenter.xz;
    float2 direction = rayDirection.xz;
    float a = dot(direction, direction);
    float c = dot(offset, offset) - cylinderRadius * cylinderRadius;

    if (a <= 0.000001f)
    {
        segmentStart = 0.0f;
        segmentEnd = c <= 0.0f ? maxDistance : 0.0f;
        return segmentEnd > segmentStart + 0.0001f;
    }

    float b = dot(offset, direction);
    float discriminant = b * b - a * c;
    if (discriminant <= 0.0f)
    {
        segmentStart = 0.0f;
        segmentEnd = 0.0f;
        return false;
    }

    float root = sqrt(discriminant);
    segmentStart = max((-b - root) / a, 0.0f);
    segmentEnd = min((-b + root) / a, maxDistance);
    return segmentEnd > segmentStart + 0.0001f;
}

bool ClipRayToQuadraticInterior(float quadraticA, float quadraticB, float quadraticC, inout float segmentStart,
                                inout float segmentEnd)
{
    const float epsilon = 0.000001f;

    if (abs(quadraticA) <= epsilon)
    {
        if (abs(quadraticB) <= epsilon)
        {
            return quadraticC <= 0.0f;
        }

        float root = -quadraticC / quadraticB;
        if (quadraticB > 0.0f)
        {
            segmentEnd = min(segmentEnd, root);
        }
        else
        {
            segmentStart = max(segmentStart, root);
        }
        return segmentEnd > segmentStart + 0.0001f;
    }

    float discriminant = quadraticB * quadraticB - 4.0f * quadraticA * quadraticC;
    if (discriminant < 0.0f)
    {
        float midpoint = (segmentStart + segmentEnd) * 0.5f;
        float midpointValue = (quadraticA * midpoint + quadraticB) * midpoint + quadraticC;
        return midpointValue <= 0.0f;
    }

    float rootTerm = sqrt(max(discriminant, 0.0f));
    float reciprocalDenominator = 0.5f / quadraticA;
    float root0 = (-quadraticB - rootTerm) * reciprocalDenominator;
    float root1 = (-quadraticB + rootTerm) * reciprocalDenominator;
    if (root0 > root1)
    {
        float swapRoot = root0;
        root0 = root1;
        root1 = swapRoot;
    }

    if (quadraticA > 0.0f)
    {
        segmentStart = max(segmentStart, root0);
        segmentEnd = min(segmentEnd, root1);
        return segmentEnd > segmentStart + 0.0001f;
    }

    if (segmentEnd <= root0 || segmentStart >= root1)
    {
        return true;
    }
    if (segmentStart < root0)
    {
        segmentEnd = min(segmentEnd, root0);
    }
    else if (segmentEnd > root1)
    {
        segmentStart = max(segmentStart, root1);
    }
    else
    {
        return false;
    }
    return segmentEnd > segmentStart + 0.0001f;
}

bool IntersectRayFiniteConeSegment(float3 rayOrigin, float3 rayDirection, float maxDistance, float3 coneOrigin,
                                   float3 coneAxis, float coneLength, float rootRadius, float endRadius,
                                   out float segmentStart, out float segmentEnd)
{
    float3 offset = rayOrigin - coneOrigin;
    float originAxial = dot(offset, coneAxis);
    float directionAxial = dot(rayDirection, coneAxis);

    segmentStart = 0.0f;
    segmentEnd = maxDistance;

    if (abs(directionAxial) <= 0.000001f)
    {
        if (originAxial < 0.0f || originAxial > coneLength)
        {
            return false;
        }
    }
    else
    {
        float cap0 = -originAxial / directionAxial;
        float cap1 = (coneLength - originAxial) / directionAxial;
        float axialStart = min(cap0, cap1);
        float axialEnd = max(cap0, cap1);
        segmentStart = max(segmentStart, axialStart);
        segmentEnd = min(segmentEnd, axialEnd);
        if (segmentEnd <= segmentStart + 0.0001f)
        {
            return false;
        }
    }

    float radiusSlope = (endRadius - rootRadius) / max(coneLength, 0.0001f);
    float radiusAtRayOrigin = rootRadius + radiusSlope * originAxial;
    float radiusAlongRay = radiusSlope * directionAxial;
    float3 offsetRadial = offset - coneAxis * originAxial;
    float3 directionRadial = rayDirection - coneAxis * directionAxial;

    float quadraticA = dot(directionRadial, directionRadial) - radiusAlongRay * radiusAlongRay;
    float quadraticB = 2.0f * (dot(offsetRadial, directionRadial) - radiusAtRayOrigin * radiusAlongRay);
    float quadraticC = dot(offsetRadial, offsetRadial) - radiusAtRayOrigin * radiusAtRayOrigin;

    return ClipRayToQuadraticInterior(quadraticA, quadraticB, quadraticC, segmentStart, segmentEnd);
}

float3 IntegrateVolumeLightRay(float3 rayOrigin, float3 rayDirection, float maxDistance, float2 pixel,
                               float4 lightDirectionData, float4 lightColorData, float4 lightPositionTypeData,
                               float4 lightExtraData, float4x4 lightViewProjection, float4 shadowParams,
                               float shadowLayer, bool hasShadow, Texture2DArray<float> shadowMap,
                               SamplerComparisonState shadowSampler)
{
    if ((int)round(lightPositionTypeData.w) != 3 || StageVolumeDensity(lightExtraData.z) <= 0.0001f ||
        lightColorData.a <= 0.0001f)
    {
        return float3(0.0f, 0.0f, 0.0f);
    }

    float lightRange = max(lightDirectionData.w, 0.01f);
    float3 lightForward = SafeNormalizeCommon(lightDirectionData.xyz, float3(0.0f, -1.0f, 0.0f));
    float outerCos = clamp(lightExtraData.y, 0.001f, 0.999f);
    float outerTan = sqrt(saturate(1.0f - outerCos * outerCos)) / outerCos;
    float coneEndRadius = lightRange * outerTan;
    float coneRootRadius = max(coneEndRadius * 0.04f, 0.05f);
    float cylinderRadius = coneEndRadius * 0.45f;
    bool cylinderVolume = lightExtraData.w >= 0.5f;
    float volumeRootRadius = cylinderVolume ? cylinderRadius : coneRootRadius;
    float volumeEndRadius = cylinderVolume ? cylinderRadius : coneEndRadius;

    float segmentStart;
    float segmentEnd;
    if (!IntersectRayFiniteConeSegment(rayOrigin, rayDirection, maxDistance, lightPositionTypeData.xyz, lightForward,
                                       lightRange, volumeRootRadius, volumeEndRadius, segmentStart, segmentEnd))
    {
        return float3(0.0f, 0.0f, 0.0f);
    }
    // 固定 64 ステップを区間長に応じた適応 12〜24 ステップ＋時間ジッターへ置き換え、
    // 正確な区間透過率積分で品質を上げつつ負荷を約 1/3〜1/5 に削減する。
    float segmentLength = segmentEnd - segmentStart;
    float steps = clamp(segmentLength / 1.0f, 16.0f, 28.0f);
    int stepCount = (int)ceil(steps);
    float stride = segmentLength / steps;
    float distanceScale = max(AtmosphereParams1.w, 0.0001f);
    float3 viewToCamera = -rayDirection;
    float3 integratedScatter = float3(0.0f, 0.0f, 0.0f);
    float transmittance = exp(-max(AtmosphereParams1.y, 0.0f) * AtmosphereDensityCommon(rayOrigin) *
                              segmentStart * distanceScale);

    [loop] for (int stepIndex = 0; stepIndex < stepCount; ++stepIndex)
    {
        float stepLength = stride * saturate(steps - stepIndex);
        float scaledStep = stepLength * distanceScale;
        float jitterOffset = lerp(0.5f, ShaftJitter(pixel, stepIndex), 0.35f);
        float sampleDistance = segmentStart + stepIndex * stride + jitterOffset * stepLength;
        float3 samplePos = rayOrigin + rayDirection * sampleDistance;

        float3 singleDir;
        float singleAttenuation;
        float singleVolume;
        ResolveSingleLightCommon(samplePos, lightDirectionData, lightPositionTypeData, lightExtraData, singleDir,
                                 singleAttenuation, singleVolume);

        float sampleDensity = AtmosphereDensityCommon(samplePos);
        float tau = max(AtmosphereParams1.y, 0.0f) * sampleDensity * scaledStep;
        float segmentTransmittance = exp(-tau);

        if (singleVolume > 0.000001f || singleAttenuation > 0.000001f)
        {
            float shadowVisibility =
                ComputeAtmosphereShadow(samplePos, singleDir, lightPositionTypeData, lightViewProjection, shadowParams,
                                        shadowLayer, hasShadow, false, shadowMap, shadowSampler);
            float integral = tau < 0.001f ? 1.0f - 0.5f * tau : (1.0f - segmentTransmittance) / max(tau, 1e-8f);
            integratedScatter +=
                EvaluateAtmosphereLight(viewToCamera, sampleDensity, singleDir, singleAttenuation, singleVolume,
                                        lightColorData, lightPositionTypeData, shadowVisibility) *
                transmittance * scaledStep * integral;
        }

        transmittance *= segmentTransmittance;
        if (transmittance <= 0.01f)
        {
            break;
        }
    }

    return integratedScatter;
}

float3 RayMarchAtmosphereViewFixed(float3 worldPos, float2 pixel, Texture2DArray<float> shadowMap,
                                   SamplerComparisonState shadowSampler, float4x4 lightViewProjection,
                                   float4 shadowMapParams)
{
    [branch] if (AtmosphereParams0.x < 0.5f || AtmosphereColor0.a <= 0.0001f || AtmosphereParams0.w <= 0.0001f)
    {
        return float3(0.0f, 0.0f, 0.0f);
    }

    int count = min((int)round(LocalFogGlobal.y), 5);
    if (count <= 0 && LightColor.a <= 0.0001f)
    {
        return float3(0.0f, 0.0f, 0.0f);
    }

    float3 cameraPos = ReconstructPostProcessCameraOriginCommon(worldPos, AtmosphereCamera.xyz);
    float3 viewDelta = worldPos - cameraPos;
    float rawViewDistance = length(viewDelta);

    if (rawViewDistance <= 0.0001f)
    {
        return float3(0.0f, 0.0f, 0.0f);
    }

    const float maxRayDistance = 100.0f;
    float viewDistance = min(rawViewDistance, maxRayDistance);
    // カメラ移動で物体距離が変わっても手前のステップ位置が伸縮して影境界でちらつかないよう、
    // 上限距離に対する固定間隔でマーチし、最後の区間だけを viewDistance でクリップする。
    float maxSteps = max(GetAtmosphereStepCount(maxRayDistance), 14.0f);
    int skySunIndex = CloudSunIndex();
    bool cloudShafts = CloudTrace.z > 0.5f && CloudTemporal.w > 0.0f && skySunIndex >= 0;
    if (cloudShafts)
    {
        float cloudSteps = clamp(CloudSunSampling.z / 3.0f, 12.0f, 16.0f);
        maxSteps = max(maxSteps, cloudSteps);
    }
    float3 viewDir = viewDelta / rawViewDistance;
    float3 viewToCamera = -viewDir;
    float stride = maxRayDistance / maxSteps;
    int stepCount = min((int)ceil(viewDistance / stride), (int)ceil(maxSteps));

    float transmittance = 1.0f;
    float3 result = float3(0.0f, 0.0f, 0.0f);

    // 保持するのは 1 灯だけ。太陽が未指定なら、リストの先頭が平行光源のときだけ使う。
    int phaseIndex = -1;
    float3 directionalResponse = 0.0f;
    [branch] if (count > 0)
    {
        int candidate = skySunIndex >= 0 ? skySunIndex : (int)VolumetricLightIndices[0];
        if (LightPositionTypes[candidate].w == 0.0f && LightFlags[candidate].z >= 0.5f &&
            LightFlags[candidate].w < 0.5f)
        {
            phaseIndex = candidate;
            directionalResponse = DirectionalPhaseResponse(viewToCamera, LightDirections[candidate],
                                                            LightExtras[candidate], LightColors[candidate]);
        }
    }
    else if (LightPositionType.w == 0.0f)
    {
        phaseIndex = 0;
        directionalResponse = DirectionalPhaseResponse(viewToCamera, LightDirection, LightExtra, LightColor);
    }

    // LightFlags.z とボリューム一覧は同じ enableVolumetrics から作る（上限5灯）。
    // 太陽を含まない一覧や旧式の単一ライトでは雲影を読まない。積分のステップ数は変えない。
    bool traceCloudSun = cloudShafts && count > 0 && phaseIndex == skySunIndex;
    CloudShaftPath path = (CloudShaftPath)0;
    [branch] if (traceCloudSun)
    {
        float3 sun = SafeNormalizeCommon(SkySunDirection.xyz, float3(0, 1, 0));
        path = PrepareCloudShaftPath(cameraPos, cameraPos + viewDir * viewDistance, sun, stepCount);
    }

    [loop] for (int stepIndex = 0; stepIndex < stepCount; ++stepIndex)
    {
        float stepStart = (float)stepIndex * stride;
        if (stepStart >= viewDistance)
        {
            break;
        }
        float stepEnd = min(stepStart + stride, viewDistance);
        float stepLength = stepEnd - stepStart;
        float scaledStep = stepLength * max(AtmosphereParams1.w, 0.0001f);
        float jitterOffset = lerp(0.5f, ShaftJitter(pixel, stepIndex), 0.35f);
        float sampleDistance = stepStart + jitterOffset * stepLength;
        float3 samplePos = cameraPos + viewDir * sampleDistance;
        float rangeFade = 1.0f - smoothstep(72.0f, 100.0f, sampleDistance);
        float3 stepScatter = float3(0.0f, 0.0f, 0.0f);
        float sampleDensity = AtmosphereDensityCommon(samplePos) * rangeFade;

        float cloudSunVisibility = 1.0f;
        [branch] if (traceCloudSun)
            cloudSunVisibility = CloudShaftTraceVisibility(path, samplePos, sampleDistance / viewDistance);

        [loop] for (int instanceIndex = 0; instanceIndex < count; ++instanceIndex)
        {
            int lightIndex = (int)VolumetricLightIndices[instanceIndex];
            if (LightFlags[lightIndex].z < 0.5f || LightFlags[lightIndex].w >= 0.5f)
            {
                continue;
            }

            if ((int)round(LightPositionTypes[lightIndex].w) == 3)
            {
                continue;
            }

            float3 singleDir;
            float singleAttenuation;
            float singleVolume;
            ResolveSingleLightCommon(samplePos, LightDirections[lightIndex], LightPositionTypes[lightIndex],
                                     LightExtras[lightIndex], singleDir, singleAttenuation, singleVolume);

            // 範囲外の点光源・スポットは散乱にも寄与しない。影マップや DXR を先に引かない。
            [branch] if (lightIndex != phaseIndex && !(singleAttenuation > 0.0f))
                continue;
            bool hasShadow = SceneLightCastsShadowCommon(lightIndex, LightShadowData[lightIndex].x >= -0.5f);
            bool directionalMultiLevel = LightShadowData[lightIndex].w < 0.0f;
            float4 perLightShadowParams = float4(LightShadowData[lightIndex].y, LightShadowData[lightIndex].z,
                                                 LightShadowData[lightIndex].w, 1.0f);
            float visibility = ComputeAtmosphereShadow(samplePos, singleDir, LightPositionTypes[lightIndex],
                                                      LightViewProjections[lightIndex], perLightShadowParams,
                                                      LightShadowData[lightIndex].x, hasShadow, directionalMultiLevel,
                                                      shadowMap, shadowSampler);
            if (traceCloudSun && lightIndex == skySunIndex)
                visibility *= cloudSunVisibility;
            [branch] if (lightIndex == phaseIndex)
            {
                stepScatter += directionalResponse * sampleDensity * visibility;
            }
            else
            {
                stepScatter +=
                    EvaluateAtmosphereLight(viewToCamera, sampleDensity, singleDir, singleAttenuation, singleVolume,
                                            LightColors[lightIndex], LightPositionTypes[lightIndex], visibility);
            }
        }

        if (count <= 0 && (int)round(LightPositionType.w) != 3)
        {
            float3 singleDir;
            float singleAttenuation;
            float singleVolume;
            ResolveSingleLightCommon(samplePos, LightDirection, LightPositionType, LightExtra, singleDir,
                                     singleAttenuation, singleVolume);

            [branch] if (phaseIndex >= 0 || singleAttenuation > 0.0f)
            {
                float visibility = ComputeAtmosphereShadow(samplePos, singleDir, LightPositionType, lightViewProjection,
                                                          shadowMapParams, 0.0f, true, false, shadowMap, shadowSampler);
                [branch] if (phaseIndex >= 0)
                    stepScatter += directionalResponse * sampleDensity * visibility;
                else
                    stepScatter += EvaluateAtmosphereLight(viewToCamera, sampleDensity, singleDir, singleAttenuation,
                                                           singleVolume, LightColor, LightPositionType, visibility);
            }
        }

        float tau = max(AtmosphereParams1.y, 0.0f) * sampleDensity * scaledStep;
        float segmentT = exp(-tau);
        float integral = tau < 0.001 ? 1.0 - 0.5 * tau : (1 - segmentT) / max(tau, 1e-8);
        result += stepScatter * transmittance * scaledStep * integral;
        transmittance *= segmentT;

        if (transmittance <= 0.01f)
        {
            break;
        }

    }

    [loop] for (int instanceIndex = 0; instanceIndex < count; ++instanceIndex)
    {
        int volumeIndex = (int)VolumetricLightIndices[instanceIndex];
        if (LightFlags[volumeIndex].z < 0.5f || LightFlags[volumeIndex].w >= 0.5f ||
            (int)round(LightPositionTypes[volumeIndex].w) != 3)
        {
            continue;
        }

        float4 perLightShadowParams = float4(LightShadowData[volumeIndex].y, LightShadowData[volumeIndex].z,
                                             LightShadowData[volumeIndex].w, 1.0f);
        result += IntegrateVolumeLightRay(
            cameraPos, viewDir, viewDistance, pixel, LightDirections[volumeIndex], LightColors[volumeIndex],
            LightPositionTypes[volumeIndex], LightExtras[volumeIndex], LightViewProjections[volumeIndex],
            perLightShadowParams, LightShadowData[volumeIndex].x,
            SceneLightCastsShadowCommon(volumeIndex, LightShadowData[volumeIndex].x >= -0.5f), shadowMap,
            shadowSampler);
    }

    if (count <= 0 && (int)round(LightPositionType.w) == 3)
    {
        result += IntegrateVolumeLightRay(cameraPos, viewDir, viewDistance, pixel, LightDirection, LightColor,
                                          LightPositionType, LightExtra, lightViewProjection, shadowMapParams, 0.0f,
                                          true, shadowMap, shadowSampler);
    }

    return result * max(AtmosphereColor0.a, 0.0f);
}

LocalFogRayResult IntegrateLocalFogRay(float3 rayEnd, float2 pixel)
{
    LocalFogRayResult result;
    result.Scattering = float3(0.0f, 0.0f, 0.0f);
    result.Transmittance = 1.0f;

    int fogCount = min((int)round(LocalFogGlobal.x), 16);
    if (fogCount <= 0)
    {
        return result;
    }

    float3 cameraPos = ReconstructPostProcessCameraOriginCommon(rayEnd, PPCameraPos.xyz);
    float3 viewDelta = rayEnd - cameraPos;
    float rawDistance = length(viewDelta);

    if (rawDistance <= 0.0001f)
    {
        return result;
    }

    float viewDistance = min(rawDistance, 100.0f);
    float3 viewDir = viewDelta / rawDistance;

    float totalOpticalDepth = 0.0f;
    float3 opticalDepthColor = float3(0.0f, 0.0f, 0.0f);

    [loop] for (int fogIndex = 0; fogIndex < fogCount; ++fogIndex)
    {
        float4 data0 = LocalFogData0[fogIndex];
        float4 data1 = LocalFogData1[fogIndex];
        if (data1.w < 0.5f || data1.y <= 0.00001f)
        {
            continue;
        }

        float radius = max(data0.w, 0.01f);
        bool sphereFog = data1.z >= 0.5f;
        float segmentStart;
        float segmentEnd;
        bool intersects = sphereFog ? IntersectRaySphereSegment(cameraPos, viewDir, viewDistance, data0.xyz, radius,
                                                                segmentStart, segmentEnd)
                                    : IntersectRayHorizontalCylinderSegment(cameraPos, viewDir, viewDistance, data0.xyz,
                                                                            radius, segmentStart, segmentEnd);

        if (!intersects)
        {
            continue;
        }

        float segmentLength = segmentEnd - segmentStart;
        int stepCount = clamp((int)ceil(segmentLength / max(radius * 0.2f, 0.5f)), 8, 16);
        float stepLength = segmentLength / (float)stepCount;
        float jitter = AtmosphereSpatialJitter(pixel + float2((float)fogIndex * 3.0f, (float)fogIndex * 5.0f));
        float densityIntegral = 0.0f;
        float3 sampleStep = viewDir * stepLength;
        float3 samplePos = cameraPos + viewDir * (segmentStart + jitter * stepLength);

        [loop] for (int stepIndex = 0; stepIndex < stepCount; ++stepIndex)
        {
            float3 delta = samplePos - data0.xyz;
            float horizontal = saturate(1.0f - length(delta.xz) / radius);
            float heightWeight = exp(-abs(delta.y) * max(data1.x, 0.0001f));
            float sphereWeight = saturate(1.0f - length(delta) / radius);
            float volumeWeight = sphereFog ? sphereWeight : horizontal * heightWeight;

            densityIntegral += volumeWeight * max(data1.y, 0.0f) * stepLength;

            samplePos += sampleStep;
        }

        float opticalDepth = densityIntegral * 0.08f;
        totalOpticalDepth += opticalDepth;
        opticalDepthColor += LocalFogColors[fogIndex].rgb * opticalDepth;
    }

    result.Transmittance = exp(-totalOpticalDepth);
    if (totalOpticalDepth > 0.00001f)
    {
        float3 fogColor = opticalDepthColor / totalOpticalDepth;
        result.Scattering = fogColor * (1.0f - result.Transmittance);
    }

    return result;
}

// =============================================================================================
// 高さフォグ（大気シミュレーションと結合した参加媒質。照明は HeightFogSky.hlsli）
//   カメラ側から「光芒の距離」まではレイマーチし、シャドウマップ / DXR の影、密度のむら（風で流れる）、
//   霧の自己遮蔽、多重散乱の近似を評価する。その先は照明一定として解析的に積分する。
//   startDistance より手前はフロクセルフォグが積分済み（無効なら 0）。
// =============================================================================================
struct HeightFogRayResult
{
    float3 Scattering;
    float Transmittance;
};

HeightFogRayResult IntegrateHeightFogRay(float3 cameraPos, float3 viewDir, float startDistance, float endDistance,
                                         float2 pixel, Texture2DArray<float> shadowMap,
                                         SamplerComparisonState shadowSampler, out float outRaySunVisibility,
                                         out bool outHasSunVisibility)
{
    HeightFogRayResult result;
    result.Scattering = float3(0.0f, 0.0f, 0.0f);
    result.Transmittance = 1.0f;
    outRaySunVisibility = 1.0f;
    outHasSunVisibility = false;
    [branch] if (!HeightFogEnabled() || endDistance - startDistance <= 0.0001f)
    {
        return result;
    }

    float3 albedo = saturate(HeightFogParams1.rgb);
    HeightFogRayLighting lighting = HeightFogPrepareRayLighting(cameraPos, viewDir);
    int sunIndex = lighting.SunIndex;
    bool sunHasShadow = false;
    bool sunMultiLevel = false;
    float4 sunShadowParams = float4(0.0f, 0.0f, 0.0f, 1.0f);
    float sunShadowLayer = 0.0f;
    if (sunIndex >= 0)
    {
        sunHasShadow = SceneLightCastsShadowCommon(sunIndex, LightShadowData[sunIndex].x >= -0.5f);
        sunMultiLevel = LightShadowData[sunIndex].w < 0.0f;
        sunShadowParams =
            float4(LightShadowData[sunIndex].y, LightShadowData[sunIndex].z, LightShadowData[sunIndex].w, 1.0f);
        sunShadowLayer = LightShadowData[sunIndex].x;
    }

    // --- 近距離：影付きのレイマーチ（光芒）---
    // 密度が e^-9.21（約 0.01%）以下となる霧上限高度でマーチ区間を打ち切り、高空の無駄なステップを省く。
    float3 marchStart = cameraPos + viewDir * startDistance;
    float marchDistance = clamp(max(HeightFogParams2.x, 1.0f) - startDistance, 0.0f, endDistance - startDistance);
    const float fogCeiling = HeightFogParams0.z + 9.21f * HeightFogParams0.w;
    if (marchStart.y >= fogCeiling && viewDir.y >= 0.0f)
    {
        marchDistance = 0.0f;
    }
    else if (marchStart.y < fogCeiling && viewDir.y > 0.0001f)
    {
        float ceilingDistance = (fogCeiling - marchStart.y) / viewDir.y;
        marchDistance = min(marchDistance, max(ceilingDistance, 0.0f));
    }

    float fixedShaftRange = max(HeightFogParams2.x - startDistance, 1.0f);
    float fixedSteps = 0.0f;
    if (marchDistance > 0.001f)
    {
        float baseStartHeight = marchStart.y - HeightFogParams0.z;
        float baseEndHeight = baseStartHeight + viewDir.y * marchDistance;
        float totalBaseOpticalDepth = HeightFogOpticalDepth(baseStartHeight, baseEndHeight, marchDistance);
        if (totalBaseOpticalDepth <= 1e-5f)
        {
            marchDistance = 0.0f;
        }
        else
        {
            // 光芒の上限距離に対する固定の 2 次ステップ格子を使い、カメラの向きや地形深度で
            // サンプル位置が伸び縮みして影の境界でちらつく現象を防ぐ。
            // 後段の 3x3 深度考慮バイラテラル再構成と組み合わせ、8〜12 ステップで滑らかさと速度を両立する。
            fixedSteps = clamp(sqrt(fixedShaftRange) * 0.75f, 8.0f, 12.0f);
            if (lighting.SunLit && CloudTrace.z > 0.5f && CloudTemporal.w > 0.0f)
            {
                fixedSteps = max(fixedSteps, float(clamp((int)CloudSunSampling.z / 4, 8, 12)));
            }
        }
    }

    int stepCount = (int)ceil(fixedSteps);
    CloudShaftPath path = PrepareCloudShaftPath(marchStart, marchStart + viewDir * marchDistance,
                                               lighting.TowardSun, max(stepCount, 1));
    float transmittance = 1.0f;
    float3 scattering = float3(0.0f, 0.0f, 0.0f);
    const bool hasNoise = HeightFogParams3.x > 0.001f;
    const float noiseCutoffStep = hasNoise ? (2.0f / max(HeightFogParams3.y, 1e-6f)) : 0.0f;
    const float remaining = endDistance - startDistance - marchDistance;
    const bool hasAnalyticTail = remaining > 0.01f;
    float tailBlend = smoothstep(0.01f, max(1.0f, 0.28f * marchDistance), remaining);

    // 遠距離の解析積分区間は 4 点の層化中点で地形による太陽遮蔽を評価する。
    // 画面空間ジッターを避けることで、カメラ回転時の遠景ゴッドレイの明滅を防ぐ。
    float tailSceneVisibility = 1.0f;
    if (hasAnalyticTail && lighting.SunLit && sunHasShadow)
    {
        float3 tailStart = marchStart + viewDir * marchDistance;
        float tailVisSum = 0.0f;
        float relativeHeight = tailStart.y - HeightFogParams0.z;
        const HeightFogShadowMeasure measure = HeightFogPrepareShadowMeasure(
            relativeHeight, relativeHeight + viewDir.y * remaining, remaining);
        const int tailTapCount = 3;
        [unroll] for (int tapIndex = 0; tapIndex < tailTapCount; ++tapIndex)
        {
            float tapU = ((float)tapIndex + 0.5f) / (float)tailTapCount;
            float tapDist = HeightFogShadowSample(measure, tapU) * remaining;
            float3 tapPos = tailStart + viewDir * tapDist;
            float tapVis = ComputeAtmosphereShadow(tapPos, lighting.TowardSun, LightPositionTypes[sunIndex],
                                                   LightViewProjections[sunIndex], sunShadowParams, sunShadowLayer,
                                                   true, sunMultiLevel, shadowMap, shadowSampler);
            tailVisSum += tapVis;
        }
        tailSceneVisibility = saturate(tailVisSum / (float)tailTapCount);
        outHasSunVisibility = true;
    }

    float marchedVisSum = 0.0f;
    float marchedVisWeight = 0.0f;

    [loop] for (int stepIndex = 0; stepIndex < stepCount && marchDistance > 0.0f; ++stepIndex)
    {
        float t0 = (float)stepIndex / fixedSteps;
        float t1 = min((float)(stepIndex + 1) / fixedSteps, 1.0f);
        float d0 = t0 * t0 * fixedShaftRange;
        if (d0 >= marchDistance)
        {
            break;
        }
        float d1 = min(t1 * t1 * fixedShaftRange, marchDistance);
        float stepLength = d1 - d0;
        if (stepLength <= 1e-5f)
        {
            continue;
        }
        float jitterOffset = lerp(0.5f, ShaftJitter(pixel, stepIndex), 0.35f);
        float sampleDistance = lerp(d0, d1, jitterOffset);
        float sampleT = saturate(sampleDistance / max(marchDistance, 1e-5f));
        float3 samplePos = marchStart + viewDir * sampleDistance;
        // 遠景の解析積分区間へ C1 連続で繋ぎ、光芒距離の境界線を消す。
        float boundaryFade = 1.0f;
        if (hasAnalyticTail)
        {
            boundaryFade = 1.0f - tailBlend * smoothstep(0.72f, 1.0f, sampleT);
        }

        // 高度方向の指数減衰は区間内の閉じた解析積分で正確に求め、ノイズのむらだけを乗算する。
        float relHeight0 = (marchStart.y + viewDir.y * d0) - HeightFogParams0.z;
        float relHeight1 = (marchStart.y + viewDir.y * d1) - HeightFogParams0.z;
        float opticalDepth = HeightFogOpticalDepth(relHeight0, relHeight1, stepLength);
        if (hasNoise && boundaryFade > 0.001f && stepLength < noiseCutoffStep)
        {
            float noiseFade = 1.0f - smoothstep(0.75f * noiseCutoffStep, noiseCutoffStep, stepLength);
            float variation = lerp(1.0f, HeightFogDensityVariation(samplePos), boundaryFade * noiseFade);
            opticalDepth *= variation;
        }
        if (opticalDepth <= 1e-5f)
        {
            continue; // 媒質がほぼ無い区間では影を引かない
        }

        float sunResponse = 0.0f;
        if (lighting.SunLit)
        {
            float sceneVisibility = tailSceneVisibility;
            if (sunHasShadow && boundaryFade > 0.001f && opticalDepth > 0.0004f)
            {
                float rawVisibility = ComputeAtmosphereShadow(samplePos, lighting.TowardSun, LightPositionTypes[sunIndex],
                                                              LightViewProjections[sunIndex], sunShadowParams,
                                                              sunShadowLayer, true, sunMultiLevel, shadowMap,
                                                              shadowSampler);
                sceneVisibility = lerp(tailSceneVisibility, rawVisibility, boundaryFade);
                marchedVisSum += rawVisibility * opticalDepth;
                marchedVisWeight += opticalDepth;
                outHasSunVisibility = true;
            }
            // 霧の自己遮蔽：サンプルより太陽側にある霧が太陽光を弱める（濃い霧の中ほど暗く、光芒が柔らかくなる）。
            sunResponse = CloudShaftTraceVisibility(path, samplePos, sampleT) *
                          HeightFogSunResponse(lighting.SunPhases,
                                               HeightFogLightOpticalDepth(samplePos, lighting.TowardSun),
                                               sceneVisibility);
        }

        // 区間内で入射光一定とした解析解（σs/σt = アルベド）。光学的に厚い区間でもエネルギーを保つ。
        float stepTransmittance = exp(-opticalDepth);
        scattering += transmittance * albedo *
                      (lighting.SunIrradiance * sunResponse + lighting.UnshadowedRadiance) *
                      (1.0f - stepTransmittance);
        transmittance *= stepTransmittance;
        if (transmittance <= 0.002f)
        {
            break;
        }
    }

    // --- 遠距離：解析的な積分（地形の太陽遮蔽＋雲の影を反映）---
    HeightFogIntegrateAnalytic(lighting, marchStart + viewDir * marchDistance, viewDir, remaining, scattering,
                               transmittance, tailSceneVisibility);

    if (outHasSunVisibility)
    {
        if (hasAnalyticTail && marchedVisWeight > 0.0f)
        {
            outRaySunVisibility = lerp(marchedVisSum / marchedVisWeight, tailSceneVisibility, 0.65f * tailBlend);
        }
        else if (hasAnalyticTail)
        {
            outRaySunVisibility = tailSceneVisibility;
        }
        else if (marchedVisWeight > 0.0f)
        {
            outRaySunVisibility = marchedVisSum / marchedVisWeight;
        }
    }

    result.Scattering = scattering;
    result.Transmittance = transmittance;
    return result;
}

float4 main(PSInputPostProcess input) : SV_Target
{
    // 深度とマテリアルはバイリニア補間すると山脈の輪郭で前景と遠景の中間深度が捏造されるため、
    // フル解像度 GBuffer の対応ピクセルから整数座標で直接ロードする。
    uint depthWidth = 1u;
    uint depthHeight = 1u;
    DepthTexture.GetDimensions(depthWidth, depthHeight);
    int2 fullPixel = clamp((int2)floor(input.TexCoord * float2(depthWidth, depthHeight)), int2(0, 0),
                           int2((int)depthWidth - 1, (int)depthHeight - 1));
    float depth = DepthTexture.Load(int3(fullPixel, 0));
    float4 material = MaterialTexture.Load(int3(fullPixel, 0));

    bool background = material.a < -0.5f || depth <= 0.0f;

    float3 viewRay = ReconstructPostProcessViewRayCommon(input.TexCoord);
    float3 rayEnd = background ? CameraRayOrigin(input.TexCoord, PPCameraPos.xyz, PPInvViewProjection) + viewRay * 100.0f
                               : ReconstructPostProcessWorldPositionCommon(input.TexCoord, depth);

    // 高さフォグはカメラ付近の 100 m に限らず、物体（空ならその先の積分距離）まで積分する。
    float3 cameraPos = ReconstructPostProcessCameraOriginCommon(rayEnd, PPCameraPos.xyz);
    float3 cameraToEnd = rayEnd - cameraPos;
    float endDistance = length(cameraToEnd);
    float3 fogDir = endDistance > 0.0001f ? cameraToEnd / endDistance : viewRay;
    float fogDistance = background ? HeightFogParams2.y : endDistance;
    // フロクセルフォグが有効なら、その積分範囲（手前）は高さフォグを重ねない。
    bool froxelFog = HeightFogParams4.y > 0.0f;
    float fogStart = min(background ? HeightFogParams4.z : HeightFogParams4.y, fogDistance);
    float raySunVisibility = 1.0f;
    bool hasRaySunVisibility = false;
    HeightFogRayResult heightFog = IntegrateHeightFogRay(cameraPos, fogDir, fogStart, fogDistance, input.Position.xy,
                                                         ShadowMapTexture, ShadowSampler, raySunVisibility,
                                                         hasRaySunVisibility);

    // 物理的な空には大気の散乱と消散がすでに含まれるため、DeferredLightingPS は空のピクセルに
    // 高さフォグだけを重ねる（従来の演出用の光芒・局所フォグは空に適用していなかった）。
    [branch] if (background && SkyParameters.x > 0.5f)
    {
        return float4(heightFog.Scattering, heightFog.Transmittance);
    }

    // 地形・建物には遠景の大気のかすみも掛ける（空のピクセルは空の積分に含まれている）。
    float4 aerial = background ? float4(0.0f, 0.0f, 0.0f, 1.0f) : SampleAerialPerspective(fogDir, endDistance);
    // 太陽が山の裏に隠れている場合、3D LUT（影なし）の前方ミー散乱ピークが地形を貫通して光って見える。
    // 視線が太陽方向に近い地形ピクセルでは、視線上の太陽遮蔽率で前方散乱グレアを抑える。
    if (!background && HeightFogParams2.z > 0.0f && endDistance > 1.0f)
    {
        float3 sunDirection = SafeNormalizeCommon(SkySunDirection.xyz, float3(0.0f, 1.0f, 0.0f));
        int sunIdx = CloudSunIndex();
        if (sunIdx >= 0)
        {
            sunDirection = SafeNormalizeCommon(LightDirections[sunIdx].xyz, sunDirection);
        }
        float cosSun = saturate(dot(fogDir, sunDirection));
        if (cosSun > 0.55f)
        {
            float aerialSunVis = raySunVisibility;
            if (!hasRaySunVisibility && sunIdx >= 0)
            {
                bool hasShadow = SceneLightCastsShadowCommon(sunIdx, LightShadowData[sunIdx].x >= -0.5f);
                if (hasShadow)
                {
                    bool multiLevel = LightShadowData[sunIdx].w < 0.0f;
                    float4 shadowParams =
                        float4(LightShadowData[sunIdx].y, LightShadowData[sunIdx].z, LightShadowData[sunIdx].w, 1.0f);
                    float shadowLayer = LightShadowData[sunIdx].x;
                    float v0 = ComputeAtmosphereShadow(cameraPos + fogDir * (endDistance * 0.20f), sunDirection,
                                                       LightPositionTypes[sunIdx], LightViewProjections[sunIdx],
                                                       shadowParams, shadowLayer, true, multiLevel, ShadowMapTexture,
                                                       ShadowSampler);
                    float v1 = ComputeAtmosphereShadow(cameraPos + fogDir * (endDistance * 0.42f), sunDirection,
                                                       LightPositionTypes[sunIdx], LightViewProjections[sunIdx],
                                                       shadowParams, shadowLayer, true, multiLevel, ShadowMapTexture,
                                                       ShadowSampler);
                    float v2 = ComputeAtmosphereShadow(cameraPos + fogDir * (endDistance * 0.65f), sunDirection,
                                                       LightPositionTypes[sunIdx], LightViewProjections[sunIdx],
                                                       shadowParams, shadowLayer, true, multiLevel, ShadowMapTexture,
                                                       ShadowSampler);
                    float v3 = ComputeAtmosphereShadow(cameraPos + fogDir * (endDistance * 0.86f), sunDirection,
                                                       LightPositionTypes[sunIdx], LightViewProjections[sunIdx],
                                                       shadowParams, shadowLayer, true, multiLevel, ShadowMapTexture,
                                                       ShadowSampler);
                    aerialSunVis = 0.25f * (v0 + v1 + v2 + v3);
                }
            }
            float solarGlareCone = pow(cosSun, 6.0f);
            float occludedAerialScale = lerp(1.0f, lerp(0.18f, 1.0f, aerialSunVis), solarGlareCone);
            aerial.rgb *= occludedAerialScale;
        }
    }
    float4 farMedia = CombineHeightFogAndAerial(heightFog.Scattering, heightFog.Transmittance, aerial);

    // フロクセルフォグが演出用の光芒と局所フォグを受け持つ（合成はライティングの後）。
    [branch] if (froxelFog)
    {
        return farMedia;
    }

    float3 scatter =
        RayMarchAtmosphereViewFixed(rayEnd, input.Position.xy, ShadowMapTexture, ShadowSampler, LightViewProjection,
                                    ShadowMapParams);

    LocalFogRayResult localFog = IntegrateLocalFogRay(rayEnd, input.Position.xy);

    // カメラ近傍の演出用の光芒と局所フォグを手前、地表付近の高さフォグを中、大気のかすみを最奥として合成する：
    //   ((表面 · T大気 + S大気) · T高さ + S高さ) · T局所 + S近傍
    float3 nearMedia = scatter * localFog.Transmittance + localFog.Scattering;
    return float4(nearMedia + localFog.Transmittance * farMedia.rgb, localFog.Transmittance * farMedia.a);
}
