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

int GetAtmosphereStepCount(float viewDistance)
{

    float scale = clamp(Flags.w, 0.25f, 1.0f);
    float lowResolutionWeight = saturate((1.0f - scale) / 0.75f);
    int maxSteps = (int)round(lerp(28.0f, 36.0f, lowResolutionWeight));
    int distanceSteps = (int)ceil(viewDistance / 2.5f);
    return clamp(distanceSteps, 12, maxSteps);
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
        float range = lightPositionTypeData.w < 0.5f
                          ? SceneRayParameters.x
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

float3 IntegrateVolumeLightRay(float3 rayOrigin, float3 rayDirection, float maxDistance, float4 lightDirectionData,
                               float4 lightColorData, float4 lightPositionTypeData, float4 lightExtraData,
                               float4x4 lightViewProjection, float4 shadowParams, float shadowLayer, bool hasShadow,
                               Texture2DArray<float> shadowMap, SamplerComparisonState shadowSampler)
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
    const int stepCount = 64;
    float segmentLength = segmentEnd - segmentStart;
    float stepLength = segmentLength / (float)stepCount;
    float scaledStep = stepLength * max(AtmosphereParams1.w, 0.0001f);
    float3 viewToCamera = -rayDirection;
    float3 integratedScatter = float3(0.0f, 0.0f, 0.0f);
    float3 sampleStep = rayDirection * stepLength;
    float3 samplePos = rayOrigin + rayDirection * (segmentStart + 0.5f * stepLength);

    [loop] for (int stepIndex = 0; stepIndex < stepCount; ++stepIndex)
    {
        float sampleDistance = segmentStart + ((float)stepIndex + 0.5f) * stepLength;

        float3 singleDir;
        float singleAttenuation;
        float singleVolume;
        ResolveSingleLightCommon(samplePos, lightDirectionData, lightPositionTypeData, lightExtraData, singleDir,
                                 singleAttenuation, singleVolume);

        if (singleVolume <= 0.000001f && singleAttenuation <= 0.000001f)
        {
            continue;
        }

        float shadowVisibility =
            ComputeAtmosphereShadow(samplePos, singleDir, lightPositionTypeData, lightViewProjection, shadowParams,
                                    shadowLayer, hasShadow, false, shadowMap, shadowSampler);
        float sampleDensity = AtmosphereDensityCommon(samplePos);
        float viewTransmittance =
            exp(-max(AtmosphereParams1.y, 0.0f) * sampleDensity * sampleDistance * max(AtmosphereParams1.w, 0.0001f));

        integratedScatter +=
            EvaluateAtmosphereLight(viewToCamera, sampleDensity, singleDir, singleAttenuation, singleVolume,
                                    lightColorData, lightPositionTypeData, shadowVisibility) *
            viewTransmittance * scaledStep;

        samplePos += sampleStep;
    }

    return integratedScatter;
}

float3 RayMarchAtmosphereViewFixed(float3 worldPos, Texture2DArray<float> shadowMap,
                                   SamplerComparisonState shadowSampler, float4x4 lightViewProjection,
                                   float4 shadowMapParams)
{
    [branch] if (AtmosphereParams0.x < 0.5f || AtmosphereColor0.a <= 0.0001f || AtmosphereParams0.w <= 0.0001f)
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

    float viewDistance = min(rawViewDistance, 100.0f);
    int stepCount = GetAtmosphereStepCount(viewDistance);
    int skySunIndex = CloudSunIndex();
    bool cloudShafts = CloudTrace.z > 0.5 && CloudTemporal.w > 0 && skySunIndex >= 0;
    if (cloudShafts)
        stepCount = max(stepCount, (int)ceil(CloudSunSampling.z * saturate(viewDistance / 100.0)));
    float3 viewDir = viewDelta / rawViewDistance;
    float3 viewToCamera = -viewDir;
    float stepLength = viewDistance / (float)stepCount;
    float scaledStep = stepLength * max(AtmosphereParams1.w, 0.0001f);

    float transmittance = 1.0f;
    float3 result = float3(0.0f, 0.0f, 0.0f);
    int count = min((int)round(LocalFogGlobal.y), 5);
    float3 sampleStep = viewDir * stepLength;
    float3 samplePos = cameraPos + sampleStep * 0.5f;

    float3 sun = SafeNormalizeCommon(SkySunDirection.xyz, float3(0, 1, 0));
    CloudShaftPath path = PrepareCloudShaftPath(cameraPos, cameraPos + viewDir * viewDistance, sun, stepCount);
    float cachedShadowVisibility[5];
    [unroll] for (int cacheIndex = 0; cacheIndex < 5; ++cacheIndex)
    {
        cachedShadowVisibility[cacheIndex] = 1.0f;
    }

    float legacyShadowVisibility = 1.0f;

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

    [loop] for (int stepIndex = 0; stepIndex < stepCount; ++stepIndex)
    {
        float3 stepScatter = float3(0.0f, 0.0f, 0.0f);
        float sampleDensity = AtmosphereDensityCommon(samplePos);

        bool updateShadow = (stepIndex & 3) == 0;
        // 雲の遮光は太陽 1 つだけなのでライトのループの外で評価する。格子内は毎ステップ格子を読む。
        float cloudSunVisibility = 1.0f;
        [branch] if (cloudShafts)
        {
            cloudSunVisibility = CloudShaftTraceVisibility(path, samplePos, (stepIndex + 0.5) / stepCount);
        }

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

            if (updateShadow)
            {
                bool hasShadow = SceneLightCastsShadowCommon(lightIndex, LightShadowData[lightIndex].x >= -0.5f);
                bool directionalMultiLevel = LightShadowData[lightIndex].w < 0.0f;

                float4 perLightShadowParams = float4(LightShadowData[lightIndex].y, LightShadowData[lightIndex].z,
                                                     LightShadowData[lightIndex].w, 1.0f);

                // キャッシュはボリュームライトの並び順（instanceIndex < 5）で持つ。ライト番号は 160 まであり得る。
                cachedShadowVisibility[instanceIndex] = ComputeAtmosphereShadow(
                    samplePos, singleDir, LightPositionTypes[lightIndex], LightViewProjections[lightIndex],
                    perLightShadowParams, LightShadowData[lightIndex].x, hasShadow, directionalMultiLevel, shadowMap,
                    shadowSampler);
            }

            float visibility = cachedShadowVisibility[instanceIndex];
            if (cloudShafts && lightIndex == skySunIndex)
                visibility *= cloudSunVisibility;
            // 影の更新後に判定。減衰が 0 なら通常光と光芒（減衰の平方根）の両方が 0。
            [branch] if (lightIndex == phaseIndex)
            {
                stepScatter += directionalResponse * sampleDensity * visibility;
            }
            else if (singleAttenuation > 0.0f)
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

            if (updateShadow)
            {
                legacyShadowVisibility =
                    ComputeAtmosphereShadow(samplePos, singleDir, LightPositionType, lightViewProjection,
                                            shadowMapParams, 0.0f, true, false, shadowMap, shadowSampler);
            }

            [branch] if (phaseIndex >= 0)
            {
                stepScatter += directionalResponse * sampleDensity * legacyShadowVisibility;
            }
            else if (singleAttenuation > 0.0f)
            {
                stepScatter += EvaluateAtmosphereLight(viewToCamera, sampleDensity, singleDir, singleAttenuation,
                                                       singleVolume, LightColor, LightPositionType, legacyShadowVisibility);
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

        samplePos += sampleStep;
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
            cameraPos, viewDir, viewDistance, LightDirections[volumeIndex], LightColors[volumeIndex],
            LightPositionTypes[volumeIndex], LightExtras[volumeIndex], LightViewProjections[volumeIndex],
            perLightShadowParams, LightShadowData[volumeIndex].x,
            SceneLightCastsShadowCommon(volumeIndex, LightShadowData[volumeIndex].x >= -0.5f), shadowMap,
            shadowSampler);
    }

    if (count <= 0 && (int)round(LightPositionType.w) == 3)
    {
        result += IntegrateVolumeLightRay(cameraPos, viewDir, viewDistance, LightDirection, LightColor,
                                          LightPositionType, LightExtra, lightViewProjection, shadowMapParams, 0.0f,
                                          true, shadowMap, shadowSampler);
    }

    return result * max(AtmosphereColor0.a, 0.0f);
}

LocalFogRayResult IntegrateLocalFogRay(float3 rayEnd)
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

        const int stepCount = 24;
        float segmentLength = segmentEnd - segmentStart;
        float stepLength = segmentLength / (float)stepCount;
        float densityIntegral = 0.0f;
        float3 sampleStep = viewDir * stepLength;
        float3 samplePos = cameraPos + viewDir * (segmentStart + 0.5f * stepLength);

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
                                         SamplerComparisonState shadowSampler)
{
    HeightFogRayResult result;
    result.Scattering = float3(0.0f, 0.0f, 0.0f);
    result.Transmittance = 1.0f;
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
    // サンプルは区間の始まり付近を密にする（距離 ∝ t²）。ピクセルとフレームでずらし、TAA で縞を消す。
    const int stepCount = lighting.SunLit && CloudTrace.z > 0.5 && CloudTemporal.w > 0
                              ? max(32, (int)CloudSunSampling.z) : 32;
    float3 marchStart = cameraPos + viewDir * startDistance;
    float marchDistance = clamp(max(HeightFogParams2.x, 1.0f) - startDistance, 0.0f, endDistance - startDistance);
    CloudShaftPath path = PrepareCloudShaftPath(marchStart, marchStart + viewDir * marchDistance,
                                               lighting.TowardSun, stepCount);
    float jitter = frac(52.9829189f * frac(dot(pixel, float2(0.06711056f, 0.00583715f))) + LensParams1.y * 0.618034f);
    float transmittance = 1.0f;
    float3 scattering = float3(0.0f, 0.0f, 0.0f);

    [loop] for (int stepIndex = 0; stepIndex < stepCount && marchDistance > 0.0f; ++stepIndex)
    {
        float t0 = (float)stepIndex / (float)stepCount;
        float t1 = (float)(stepIndex + 1) / (float)stepCount;
        float stepLength = (t1 * t1 - t0 * t0) * marchDistance;
        // 距離の二乗分布は区間端だけに使い、区間内では実距離に対して一様にずらす。
        float sampleT = lerp(t0 * t0, t1 * t1, frac(jitter + stepIndex * 0.618034));
        float3 samplePos = marchStart + viewDir * (sampleT * marchDistance);

        float extinction = HeightFogLocalExtinction(samplePos);
        float opticalDepth = extinction * stepLength;
        if (opticalDepth <= 1e-6f)
        {
            continue; // 媒質がほぼ無い区間では影を引かない
        }

        float sunResponse = 0.0f;
        if (lighting.SunLit)
        {
            float sceneVisibility =
                ComputeAtmosphereShadow(samplePos, lighting.TowardSun, LightPositionTypes[sunIndex],
                                        LightViewProjections[sunIndex], sunShadowParams, sunShadowLayer, sunHasShadow,
                                        sunMultiLevel, shadowMap, shadowSampler);
            // 霧の自己遮蔽：サンプルより太陽側にある霧が太陽光を弱める（濃い霧の中ほど暗く、光芒が柔らかくなる）。
            sunResponse = CloudShaftTraceVisibility(path, samplePos, sampleT) * HeightFogSunResponse(lighting.SunPhases,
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

    // --- 遠距離：解析的な積分（シーンの影は追わず、雲の影だけを積分）---
    float remaining = endDistance - startDistance - marchDistance;
    HeightFogIntegrateAnalytic(lighting, marchStart + viewDir * marchDistance, viewDir, remaining, scattering,
                               transmittance);

    result.Scattering = scattering;
    result.Transmittance = transmittance;
    return result;
}

float4 main(PSInputPostProcess input) : SV_Target
{
    float depth = DepthTexture.SampleLevel(TextureSampler, input.TexCoord, 0);
    float4 material = MaterialTexture.SampleLevel(TextureSampler, input.TexCoord, 0);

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
    HeightFogRayResult heightFog = IntegrateHeightFogRay(cameraPos, fogDir, fogStart, fogDistance, input.Position.xy,
                                                         ShadowMapTexture, ShadowSampler);

    // 物理的な空には大気の散乱と消散がすでに含まれるため、DeferredLightingPS は空のピクセルに
    // 高さフォグだけを重ねる（従来の演出用の光芒・局所フォグは空に適用していなかった）。
    [branch] if (background && SkyParameters.x > 0.5f)
    {
        return float4(heightFog.Scattering, heightFog.Transmittance);
    }

    // 地形・建物には遠景の大気のかすみも掛ける（空のピクセルは空の積分に含まれている）。
    float4 aerial = background ? float4(0.0f, 0.0f, 0.0f, 1.0f) : SampleAerialPerspective(fogDir, endDistance);
    float4 farMedia = CombineHeightFogAndAerial(heightFog.Scattering, heightFog.Transmittance, aerial);

    // フロクセルフォグが演出用の光芒と局所フォグを受け持つ（合成はライティングの後）。
    [branch] if (froxelFog)
    {
        return farMedia;
    }

    float3 scatter =
        RayMarchAtmosphereViewFixed(rayEnd, ShadowMapTexture, ShadowSampler, LightViewProjection, ShadowMapParams);

    LocalFogRayResult localFog = IntegrateLocalFogRay(rayEnd);

    // カメラ近傍の演出用の光芒と局所フォグを手前、地表付近の高さフォグを中、大気のかすみを最奥として合成する：
    //   ((表面 · T大気 + S大気) · T高さ + S高さ) · T局所 + S近傍
    float3 nearMedia = scatter * localFog.Transmittance + localFog.Scattering;
    return float4(nearMedia + localFog.Transmittance * farMedia.rgb, localFog.Transmittance * farMedia.a);
}
