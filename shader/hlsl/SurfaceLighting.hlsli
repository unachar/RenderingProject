#include "noise.hlsl"

#ifndef SURFACE_LIGHTING_INCLUDED
#define SURFACE_LIGHTING_INCLUDED
#include "PbrMicrofacet.hlsli"
#include "ThinFilm.hlsli"
#include "ToonLighting.hlsli"
#include "HeightFog.hlsli"

// Set only by character lighting callers; other surface users remain unchanged.
static float g_LiveToonClass = 0.0f;
static float2 g_LiveToonShadow = float2(0.44f, 1.0f);

struct SurfaceData
{
    float3 BaseColor;
    float3 NormalWS;
    float Metallic;
    float Roughness;
    float F0;
    float AO;
    float3 Emissive;
    float Opacity;
    float Transmission;
    float IOR;
    float Thickness;
    float3 AbsorptionColor;
};

SurfaceData BuildLightingSurface(float4 baseColor, float3 normalWS, float3 material, float4 emissionAO)
{
    SurfaceData surface = (SurfaceData)0;
    surface.BaseColor = baseColor.rgb;
    surface.NormalWS = normalWS;
    surface.Metallic = material.r;
    surface.Roughness = material.g;
    surface.F0 = material.b;
    surface.AO = emissionAO.a;
    surface.Emissive = emissionAO.rgb;
    surface.Opacity = saturate(baseColor.a);
    surface.IOR = 1.5f;
    return surface;
}

float IsMaterialClass(float value, float target)
{
    return abs(value - target) < 0.5f;
}



float2 ShadowReceiverDepthGradient(float3 receiverWorldDx, float3 receiverWorldDy, float4x4 lightViewProjection,
                                    float3 lightNdc = float3(0.0f, 0.0f, 0.0f))
{
    const float4 clipDx = mul(float4(receiverWorldDx, 0.0f), lightViewProjection);
    const float4 clipDy = mul(float4(receiverWorldDy, 0.0f), lightViewProjection);
    float3 lightDx = clipDx.xyz - lightNdc * clipDx.w;
    float3 lightDy = clipDy.xyz - lightNdc * clipDy.w;
    float2 uvDx = float2(lightDx.x * 0.5f, -lightDx.y * 0.5f);
    float2 uvDy = float2(lightDy.x * 0.5f, -lightDy.y * 0.5f);
    float determinant = uvDx.x * uvDy.y - uvDx.y * uvDy.x;
    if (abs(determinant) <= 0.0000000001f)
    {
        return float2(0.0f, 0.0f);
    }

    float inverseDeterminant = rcp(determinant);
    float2 gradient = float2((lightDx.z * uvDy.y - lightDy.z * uvDx.y) * inverseDeterminant,
                             (uvDx.x * lightDy.z - uvDy.x * lightDx.z) * inverseDeterminant);

    return clamp(gradient, float2(-4.0f, -4.0f), float2(4.0f, 4.0f));
}

float DirectionalShadowComparisonBias(float4 shadowParams, float nDotL, float2 depthGradient)
{
    // Each bilinear PCF tap shares one comparison depth across four texels.
    // Cover the sub-texel slope left after correcting the tap center.
    float texelSlope = shadowParams.y * min(abs(depthGradient.x) + abs(depthGradient.y), 4.0f);
    float slopeBias = max(shadowParams.w, 0.0f) * (1.0f - saturate(nDotL));
    return max(shadowParams.z, 0.0f) + max(slopeBias, 0.9f * texelSlope);
}

Texture2DArray<float4> ShadowTransmissionTexture : register(t35);
Texture2DArray<float> ShadowTransmissionDepth : register(t36);

float3 SampleShadowTransmission(float2 uv, float lightLayer, float receiverDepth)
{
    if (ShadowFilterParams.y < 0.5f || any(uv < 0) || any(uv >= 1))
    {
        return 1.0f;
    }
#ifdef RP_SHADOW_TRANSMISSION_EXTENT
    int2 pixel = int2(uv * float(RP_SHADOW_TRANSMISSION_EXTENT));
#else
    uint width, height, slices;
    ShadowTransmissionDepth.GetDimensions(width, height, slices);
    int2 pixel = int2(uv * float2(width, height));
#endif
    float3 transmission = 1.0f;
    [loop] for (int peel = 0; peel < 4; ++peel)
    {
        int slice = (int)lightLayer * 4 + peel;
        float depth = ShadowTransmissionDepth.Load(int4(pixel, slice, 0));
        // ピーリング深度は手前から奥へ並ぶ。受け手以降の層はすべて無関係。
        if (depth >= receiverDepth)
        {
            break;
        }
        transmission *= ShadowTransmissionTexture.Load(int4(pixel, slice, 0)).rgb;
    }
    return transmission;
}

float3 SampleConventionalShadowPcf9(float2 shadowUv, float shadowLayer, float texelSize, float currentDepth,
                                    float2 receiverDepthGradient, int filterRadius, float extraRadius = 0.0f)
{
    const float2 kernel[9] = {float2(0.0f, 0.0f),
                              float2(1.0f, 0.0f),
                              float2(-1.0f, 0.0f),
                              float2(0.0f, 1.0f),
                              float2(0.0f, -1.0f),
                              float2(0.7071068f, 0.7071068f),
                              float2(-0.7071068f, 0.7071068f),
                              float2(0.7071068f, -0.7071068f),
                              float2(-0.7071068f, -0.7071068f)};
    filterRadius = clamp(filterRadius, 0, 3);
    int tapCount = filterRadius <= 0 && extraRadius <= 0.0f ? 1 : 9;
    const float kernelRadius = max((float)filterRadius + extraRadius, 0.0f);
    float3 visibility = 0.0f;
    [loop] for (int tap = 0; tap < 9; ++tap)
    {
        if (tap >= tapCount)
        {
            break;
        }
        float2 offset = kernel[tap] * kernelRadius * texelSize;
        float tapDepth = currentDepth + dot(receiverDepthGradient, offset);
        float opaqueVisibility =
            ShadowMapTexture.SampleCmpLevelZero(ShadowSampler, float3(shadowUv + offset, shadowLayer), tapDepth);
        [branch] if (opaqueVisibility > 0.0f)
        {
            visibility += opaqueVisibility * SampleShadowTransmission(shadowUv + offset, shadowLayer, tapDepth);
        }
    }
    return visibility / (float)tapCount;
}

bool ProjectVirtualShadowLevel(int level, float3 worldPos, out float3 lightNdc, out float2 virtualUv,
                               out float2 physicalUv, out float levelInterior)
{
    float4 clip = mul(float4(worldPos, 1.0f), VirtualShadowViewProjections[level]);
    if (clip.w <= 0.000001f)
    {
        lightNdc = 0.0f;
        virtualUv = 0.0f;
        physicalUv = 0.0f;
        levelInterior = 0.0f;
        return false;
    }

    lightNdc = clip.xyz / clip.w;
    virtualUv = float2(lightNdc.x * 0.5f + 0.5f, -lightNdc.y * 0.5f + 0.5f);
    bool resident;
    int2 localPage;
    physicalUv = VirtualShadowMapUvCommon(level, virtualUv, resident, localPage);
    if (!resident || lightNdc.z < 0.0f || lightNdc.z > 1.0f)
    {
        levelInterior = 0.0f;
        return false;
    }

    levelInterior = VirtualShadowLevelInteriorCommon(level, virtualUv, worldPos);
    return true;
}

bool SampleVirtualShadowLevel(int level, float3 worldPos, float3 worldPosDx, float3 worldPosDy, float3 normal,
                              float3 lightDir, int filterRadius, out float3 visibility, out float levelInterior)
{
    float3 lightNdc;
    float2 virtualUv;
    float2 centerPhysicalUv;
    if (!ProjectVirtualShadowLevel(level, worldPos, lightNdc, virtualUv, centerPhysicalUv, levelInterior))
    {
        visibility = 1.0f;
        return false;
    }

    float4 params = VirtualShadowParams[level];

    float nDotL = saturate(dot(normal, lightDir));
    float2 receiverDepthGradient =
        ShadowReceiverDepthGradient(worldPosDx, worldPosDy, VirtualShadowViewProjections[level]);
    float currentDepth = lightNdc.z - DirectionalShadowComparisonBias(params, nDotL, receiverDepthGradient);

    const float2 poisson[9] = {float2(0.0f, 0.0f),       float2(0.286f, 0.088f),   float2(-0.218f, 0.273f),
                               float2(-0.153f, -0.394f), float2(0.424f, -0.309f),  float2(0.523f, 0.334f),
                               float2(-0.444f, 0.474f),  float2(-0.666f, -0.126f), float2(0.137f, -0.712f)};

    filterRadius = clamp(filterRadius, 0, 3);
    int tapCount = filterRadius <= 0 ? 1 : 9;

    float pageGrid = max(VirtualShadowPageOrigins[level].z, 1.0f);
    float pageTexels = rcp(max(params.y * pageGrid, 0.000001f));
    float2 texelInPage = frac(virtualUv * pageGrid) * pageTexels;
    float edgeTexels =
        min(min(texelInPage.x, texelInPage.y), min(pageTexels - texelInPage.x, pageTexels - texelInPage.y));
    bool kernelInOnePage = edgeTexels > (float)filterRadius + 1.0f;
    float filterScale = (float)max(filterRadius, 1) * ShadowWorldFilterScaleCommon(level);
    float shadowLayer = max(params.x, 0.0f);

    float3 visibilitySum = 0.0f;
    float sampleCount = 0.0f;
    [loop] for (int tap = 0; tap < 9; ++tap)
    {
        if (tap >= tapCount)
        {
            break;
        }
        float2 offset = poisson[tap] * filterScale;
        float2 tapVirtualUv = virtualUv + offset * params.y;
        float2 physicalUv;
        if (kernelInOnePage)
        {
            physicalUv = centerPhysicalUv + offset * params.y;
        }
        else
        {
            bool tapResident;
            int2 tapPage;
            physicalUv = VirtualShadowMapUvCommon(level, tapVirtualUv, tapResident, tapPage);
            if (!tapResident)
            {
                continue;
            }
        }

        float tapDepth = currentDepth + dot(receiverDepthGradient, tapVirtualUv - virtualUv);
        float opaqueVisibility =
            ShadowMapTexture.SampleCmpLevelZero(ShadowSampler, float3(physicalUv, shadowLayer), tapDepth);
        [branch] if (opaqueVisibility > 0.0f)
        {
            visibilitySum += opaqueVisibility * SampleShadowTransmission(physicalUv, shadowLayer, tapDepth);
        }
        sampleCount += 1.0f;
    }

    if (sampleCount <= 0.0f)
    {
        visibility = 1.0f;
        return false;
    }
    visibility = visibilitySum / sampleCount;
    return true;
}

float3 SampleRasterSurfaceShadow(int lightIndex, float3 worldPos, float3 worldPosDx, float3 worldPosDy,
                                 float3 normal, float3 lightDir, int filterRadius)
{
    float shadowLayer = LightShadowData[lightIndex].x;
    [branch] if (shadowLayer < -0.5f)
    {
        return 1.0f;
    }

    const bool directionalMultiLevel = LightShadowData[lightIndex].w < 0.0f;
    const bool virtualShadow = VirtualShadowGlobal.x > 0.5f && VirtualShadowGlobal.x < 1.5f && directionalMultiLevel;
    if (virtualShadow)
    {
        int levelCount = clamp((int)round(VirtualShadowGlobal.y), 1, 4);
        float3 fineVisibility = 1.0f;
        float fineInterior = 1.0f;
        bool hasFine = false;

        [loop] for (int level = 0; level < 4; ++level)
        {
            if (level >= levelCount)
            {
                break;
            }
            float3 levelVisibility;
            float levelInterior;
            if (!SampleVirtualShadowLevel(level, worldPos, worldPosDx, worldPosDy, normal, lightDir, filterRadius,
                                          levelVisibility, levelInterior))
            {
                continue;
            }

            if (!hasFine)
            {
                fineVisibility = levelVisibility;
                fineInterior = levelInterior;
                hasFine = true;
                if (fineInterior >= 0.999f)
                {
                    return fineVisibility;
                }
                continue;
            }
            return lerp(levelVisibility, fineVisibility, fineInterior);
        }

        return hasFine ? lerp(1.0f, fineVisibility, fineInterior) : 1.0f;
    }

    if (VirtualShadowGlobal.x > 1.5f && directionalMultiLevel)
    {
        int levelCount = clamp((int)round(VirtualShadowGlobal.y), 1, 4);
        float3 fineVisibility = 1.0f;
        float fineInterior = 1.0f;
        bool hasFine = false;

        [loop] for (int level = 0; level < 4; ++level)
        {
            if (level >= levelCount)
            {
                break;
            }
            float4 lightClip = mul(float4(worldPos, 1.0f), VirtualShadowViewProjections[level]);
            if (lightClip.w <= 0.000001f)
            {
                continue;
            }

            float3 lightNdc = lightClip.xyz / lightClip.w;
            float2 shadowUv = float2(lightNdc.x * 0.5f + 0.5f, -lightNdc.y * 0.5f + 0.5f);
            if (any(shadowUv < 0.0f) || any(shadowUv > 1.0f) || lightNdc.z < 0.0f || lightNdc.z > 1.0f)
            {
                continue;
            }

            float4 params = VirtualShadowParams[level];
            float2 receiverDepthGradient =
                ShadowReceiverDepthGradient(worldPosDx, worldPosDy, VirtualShadowViewProjections[level]);
            float currentDepth = lightNdc.z -
                DirectionalShadowComparisonBias(params, dot(normal, lightDir), receiverDepthGradient);
            float3 levelVisibility =
                SampleConventionalShadowPcf9(shadowUv, params.x, params.y * ShadowWorldFilterScaleCommon(level),
                                             currentDepth, receiverDepthGradient, filterRadius);
            float levelInterior = CascadedShadowLevelInteriorCommon(level, shadowUv, worldPos);

            if (!hasFine)
            {
                fineVisibility = levelVisibility;
                fineInterior = levelInterior;
                hasFine = true;
                if (fineInterior >= 0.999f)
                {
                    return fineVisibility;
                }
                continue;
            }
            return lerp(levelVisibility, fineVisibility, fineInterior);
        }

        return hasFine ? lerp(1.0f, fineVisibility, fineInterior) : 1.0f;
    }

    float4 lightClip = mul(float4(worldPos, 1.0f), LightViewProjections[lightIndex]);
    float3 lightNdc = lightClip.xyz / max(lightClip.w, 0.000001f);
    float2 shadowUv = float2(lightNdc.x * 0.5f + 0.5f, -lightNdc.y * 0.5f + 0.5f);
    bool inBounds = lightClip.w > 0.0f && all(shadowUv >= 0.0f) && all(shadowUv <= 1.0f) && lightNdc.z >= 0.0f &&
                    lightNdc.z <= 1.0f;
    if (!inBounds)
    {
        return 1.0f;
    }

    float texelSize = LightShadowData[lightIndex].y;
    float currentDepth = lightNdc.z - max(LightShadowData[lightIndex].z, 0.0f) -
                         abs(LightShadowData[lightIndex].w) * (1.0f - saturate(dot(normal, lightDir)));
    const float sourceRadius = LightIesProfiles[lightIndex].z;
    float extraRadius = 0.0f;
    float2 receiverDepthGradient = 0.0f;
    if (sourceRadius > 0.0f)
    {
        const float projectionScale = length(LightViewProjections[lightIndex]._11_21_31);
        const float radiusInTexels = sourceRadius * projectionScale * 0.5f / max(lightClip.w * texelSize, 1.0e-6f);
        const float maxExtraRadius = 8.0f;
        extraRadius = maxExtraRadius * radiusInTexels / (radiusInTexels + maxExtraRadius);
        receiverDepthGradient =
            ShadowReceiverDepthGradient(worldPosDx, worldPosDy, LightViewProjections[lightIndex], lightNdc);
    }
    return SampleConventionalShadowPcf9(shadowUv, shadowLayer, texelSize, currentDepth, receiverDepthGradient,
                                        filterRadius, extraRadius);
}

float LoadContactDepth(float2 uv, uint width, uint height)
{
    int2 pixel = clamp(int2(uv * float2(width, height)), int2(0, 0), int2((int)width - 1, (int)height - 1));
    return DepthTexture.Load(int3(pixel, 0));
}

float3 ReconstructContactWorldPosition(float2 uv, float depth)
{
    float2 ndc = uv * float2(2.0f, -2.0f) + float2(-1.0f, 1.0f);
    float4 world = mul(float4(ndc, depth, 1.0f), PPInvViewProjection);
    return world.xyz / max(abs(world.w), 1.0e-20f);
}

float SampleContactShadow(float3 worldPos, float3 normal, float3 lightDir)
{
    if (ShadowRuntimeGlobal.x < 0.5f)
    {
        return 1.0f;
    }

    float cameraDistance = length(worldPos - PPCameraPos.xyz);
    if (cameraDistance >= 30.0f)
    {
        return 1.0f;
    }

    const int configuredSteps = clamp((int)round(ShadowRuntimeGlobal.z), 4, 24);
    const float distanceQuality = 1.0f - smoothstep(8.0f, 24.0f, cameraDistance);
    const int stepCount = clamp((int)round(lerp(4.0f, (float)configuredSteps, distanceQuality)), 4, configuredSteps);
    const float rayLength = max(ShadowRuntimeGlobal.y, 0.02f);
    const float stepLength = rayLength / (float)stepCount;
    const float3 origin = worldPos + normal * max(0.018f, stepLength * 0.55f);

    uint depthWidth;
    uint depthHeight;
    DepthTexture.GetDimensions(depthWidth, depthHeight);
    float3 receiverProjection = WorldToScreenUV(worldPos);
    float2 receiverPixel = floor(saturate(receiverProjection.xy) * float2((float)depthWidth, (float)depthHeight));
    const float jitter = ContactShadowPixelNoise(receiverPixel);

    float occlusion = 0.0f;
    [loop] for (int stepIndex = 0; stepIndex < stepCount; ++stepIndex)
    {

        float t = ((float)stepIndex + 0.15f + jitter * 0.70f) / (float)stepCount;
        float3 rayPosition = origin + lightDir * rayLength * t;
        float3 projected = WorldToScreenUV(rayPosition);
        if (projected.x <= 0.001f || projected.x >= 0.999f || projected.y <= 0.001f || projected.y >= 0.999f ||
            projected.z <= 0.0f || projected.z >= 1.0f)
        {
            break;
        }

        float sceneDepth = LoadContactDepth(projected.xy, depthWidth, depthHeight);
        if (sceneDepth <= 0.0f)
        {
            continue;
        }
        float3 sceneWorld = ReconstructContactWorldPosition(projected.xy, sceneDepth);
        float3 cameraToRay = rayPosition - PPCameraPos.xyz;
        float rayDistance = length(cameraToRay);
        float3 viewDirection = cameraToRay / max(rayDistance, 0.000001f);
        float sceneDistance = dot(sceneWorld - PPCameraPos.xyz, viewDirection);
        float depthDelta = rayDistance - sceneDistance;
        float thickness = 0.012f + stepLength * 0.75f + rayDistance * 0.0015f;
        float hit = smoothstep(0.0015f, thickness * 0.30f, depthDelta) *
                    (1.0f - smoothstep(thickness * 0.76f, thickness, depthDelta));
        float weightedHit = hit * (1.0f - t * 0.65f);

        occlusion = 1.0f - (1.0f - occlusion) * (1.0f - weightedHit);
    }

    float distanceFade = 1.0f - smoothstep(18.0f, 30.0f, cameraDistance);
    return lerp(1.0f, 0.42f, saturate(occlusion * distanceFade));
}

float DistanceToBoxSdf(float3 samplePoint, float3 center, float3 extents)
{
    float3 q = abs(samplePoint - center) - extents;
    return length(max(q, 0.0f)) + min(max(q.x, max(q.y, q.z)), 0.0f);
}

float SampleDistanceFieldShadow(float3 worldPos, float3 normal, float3 lightDir)
{
    const int objectCount = min((int)round(DistanceFieldGlobal.x), 16);
    if (objectCount <= 0)
    {
        return 1.0f;
    }
    const int stepCount = clamp((int)round(DistanceFieldGlobal.z), 4, 24);
    const float maxDistance = max(DistanceFieldGlobal.y, 0.1f);
    float travel = 0.12f;
    const float3 origin = worldPos + normal * 0.04f;
    [loop] for (int stepIndex = 0; stepIndex < stepCount && travel < maxDistance; ++stepIndex)
    {
        const float3 samplePosition = origin + lightDir * travel;
        float closestDistance = maxDistance;
        [loop] for (int objectIndex = 0; objectIndex < objectCount; ++objectIndex)
        {
            const float3 center = DistanceFieldData0[objectIndex].xyz;
            const float3 extents = DistanceFieldData1[objectIndex].xyz;
            const bool receiverObject = all(abs(worldPos - center) <= extents + 0.02f);
            if (!receiverObject)
            {
                closestDistance = min(closestDistance, DistanceToBoxSdf(samplePosition, center, extents));
            }
        }
        if (closestDistance < 0.025f)
        {
            return 0.45f;
        }
        travel += max(closestDistance, 0.05f);
    }
    return 1.0f;
}

// 放射輝度には、このライトの強度、減衰、可視性がすでに含まれる。
// =============================================================================================
// 描画品質の拡張
//   ・DFG参照テーブルとGGXの多重散乱によるエネルギー補償（Fdez-Aguera 2019、Kulla-Conty）
//   ・拡張マテリアルモデル：クリアコート、布の光沢、肌、髪、異方性GGX
//   ・LTCによる長方形の面光源（Heitzほか、2016）
// =============================================================================================
#ifdef SURFACE_PBR_LUTS
Texture2D<float4> LtcMatrixLut : register(t42);
Texture2D<float2> LtcAmplitudeLut : register(t43);
#ifdef SKY_LUT
#define PbrLutSampler SkyLutSampler // 同じクランプサンプラー（s4）
#else
SamplerState PbrLutSampler : register(s4);
#endif
#endif

static const uint kShadingStandard = 0u;
static const uint kShadingClearCoat = 1u;
static const uint kShadingSheen = 2u;
static const uint kShadingSkin = 3u;
static const uint kShadingHair = 4u;
static const uint kShadingAnisotropic = 5u;

struct ShadingModelData
{
    uint Model;
    float Strength;
};

// ディファードライティングパスがピクセルごとに設定する（影の GBuffer の alpha から復号）。
static ShadingModelData g_ShadingModel = {0u, 0.0f};

// POM セルフシャドウ：GBuffer（フォワードではその場）で主光源に対して求めた可視率と、その光源の方向。
// AccumulateSurfaceLight で同じ方向のライトの影に掛ける。既定値 1 で無効。
static float g_PomSelfShadow = 1.0f;
static float3 g_PomSelfShadowLight = float3(0.0f, 0.0f, 0.0f);
// POM の見た目の位置から、影を生成する元のメッシュまでの差分。
static float3 g_PomShadowOffset = 0.0f;
static float3 g_PomShadowOffsetDx = 0.0f;
static float3 g_PomShadowOffsetDy = 0.0f;
// Pixel view-ray footprint, captured before per-light divergent shading.
static float3 g_PbrSunViewDx = 0.0f;
static float3 g_PbrSunViewDy = 0.0f;

ShadingModelData DecodeShadingModel(float encoded)
{
    uint value = (uint)round(saturate(encoded) * 255.0f);
    ShadingModelData data;
    data.Model = value >> 5u;
    data.Strength = (value & 31u) / 31.0f;
    return data;
}

bool QualityEnergyCompensation()
{
    return QualityFlags.x > 0.5f;
}

float2 PbrLutUv(float NdotV, float roughness)
{
    return (float2(sqrt(saturate(1.0f - NdotV)), saturate(roughness)) * 63.0f + 0.5f) / 64.0f;
}

// Keep the LUT texel intact across direct lighting and IBL. Reusing the decoded (A-B, B)
// pair would round away the original amplitude before a later fast-math sum.
float2 SamplePrimaryDfgSource(float NdotV, float roughness)
{
#ifdef SURFACE_PBR_LUTS
    return LtcAmplitudeLut.SampleLevel(PbrLutSampler, PbrLutUv(NdotV, roughness), 0);
#else
    // Karis 2014 の解析的な近似（フォワード描画または LUT なしの場合）。
    const float4 c0 = float4(-1.0f, -0.0275f, -0.572f, 0.022f);
    const float4 c1 = float4(1.0f, 0.0425f, 1.04f, -0.04f);
    float4 r = roughness * c0 + c1;
    float a004 = min(r.x * r.x, exp2(-9.28f * NdotV)) * r.x + r.y;
    return float2(-1.04f, 1.04f) * a004 + r.zw;
#endif
}

float2 DecodePrimaryDfg(float2 source)
{
#ifdef SURFACE_PBR_LUTS
    return float2(source.x - source.y, source.y);
#else
    return source;
#endif
}

float2 SampleDfg(float NdotV, float roughness)
{
    return DecodePrimaryDfg(SamplePrimaryDfgSource(NdotV, roughness));
}
// 単一散乱のマイクロファセットモデルで失われるエネルギーを回復する倍率。
float3 SpecularEnergyCompensation(float3 F0, float NdotV, float roughness)
{
    if (!QualityEnergyCompensation())
    {
        return 1.0f;
    }
    float2 dfg = SampleDfg(NdotV, roughness);
    float Ess = max(dfg.x + dfg.y, 0.05f);
    return 1.0f + F0 * (1.0f / Ess - 1.0f);
}

float3 SurfaceTangent(float3 N)
{
    // 毛束やブラシの方向は、ワールドの上軸を面へ投影した方向に沿う。
    float3 up = abs(N.y) < 0.99f ? float3(0.0f, 1.0f, 0.0f) : float3(1.0f, 0.0f, 0.0f);
    return SafeNormalizeCommon(up - N * dot(N, up), float3(1.0f, 0.0f, 0.0f));
}

float DistributionCharlie(float NdotH, float roughness)
{
    float alpha = max(roughness * roughness, 0.0001f);
    float invAlpha = 1.0f / alpha;
    float sin2 = max(1.0f - NdotH * NdotH, 0.0078125f);
    return (2.0f + invAlpha) * pow(sin2, invAlpha * 0.5f) / (2.0f * 3.14159265f);
}

float KajiyaKaySpecular(float3 T, float3 H, float exponent)
{
    float TdotH = dot(T, H);
    float sinTH = sqrt(max(1.0f - TdotH * TdotH, 0.0f));
    return smoothstep(-1.0f, 0.0f, TdotH) * pow(sinTH, exponent);
}

struct PbrSurfacePrecomputed
{
    float3 Albedo;
    float3 DiffuseAlbedoOverPi;
    float3 F0;
    float3 EnergyCompensation;
    float2 PrimaryDfgSource;
    float Metallic;
    float Roughness;
    float Alpha;
    float Alpha2;
    float NdotV;
    float SmithView;
    bool HasDfg;
};

PbrSurfacePrecomputed BuildPbrSurfacePrecomputed(float3 N, float3 V, float3 albedo, float3 materialData,
                                                 float shadowSoftness, bool primarySurface = true)
{
    const float PI = 3.14159265359f;
    PbrSurfacePrecomputed pbr = (PbrSurfacePrecomputed)0;
    pbr.Albedo = albedo;
    pbr.Metallic = saturate(materialData.r);
    pbr.Roughness = clamp(materialData.g, 0.04f, 1.0f);
    float specularF0 = saturate(materialData.b);
    pbr.F0 = lerp(float3(specularF0, specularF0, specularF0), albedo, pbr.Metallic);
    pbr.DiffuseAlbedoOverPi = (1.0f - pbr.Metallic) * albedo / PI;
    pbr.Alpha = pbr.Roughness * pbr.Roughness;
    pbr.Alpha2 = pbr.Alpha * pbr.Alpha;
    pbr.NdotV = saturate(dot(N, V));
    if (primarySurface)
    {
        pbr.F0 = ThinFilmEffectiveF0(pbr.F0, pbr.NdotV, g_ShadingModel.Model, g_ShadingModel.Strength);
    }
    pbr.SmithView = PbrSmithRoot(pbr.NdotV, pbr.Alpha2);
    pbr.EnergyCompensation = float3(1.0f, 1.0f, 1.0f);
    pbr.PrimaryDfgSource = float2(0.0f, 0.0f);
    pbr.HasDfg = false;
    if (QualityEnergyCompensation())
    {
        pbr.PrimaryDfgSource = SamplePrimaryDfgSource(pbr.NdotV, pbr.Roughness);
        const float2 dfg = DecodePrimaryDfg(pbr.PrimaryDfgSource);
        float Ess = max(dfg.x + dfg.y, 0.05f);
        pbr.EnergyCompensation = 1.0f + pbr.F0 * (1.0f / Ess - 1.0f);
        pbr.HasDfg = true;
    }
    return pbr;
}

float3 EvaluatePbrLobes(float3 N, float3 V, float3 L, PbrSurfacePrecomputed pbr, ShadingModelData shading,
                        bool finiteSun = false)
{
    const float PI = 3.14159265359f;
    float3 H = SafeNormalizeCommon(L + V, N);

    float rawNdotL = dot(N, L);
    float NdotLScalar = saturate(rawNdotL);
    float NdotH = saturate(dot(N, H));
    float VdotH = saturate(dot(V, H));

    // GGX 分布と高さ相関 Smith 可視性。滑らかな誘電体のピークを固定の分母で切らない。
    float D = PbrGgxDistribution(NdotH, pbr.Alpha2);
    [branch] if (finiteSun && shading.Model == kShadingStandard)
    {
        // Physical solar disc radius, as used by SkyAtmosphere. Only this
        // specular D term changes; the diffuse response and visibility stay intact.
        D = PbrSunSpecularDistribution(N, H, L, NdotH, pbr.Alpha2, g_PbrSunViewDx, g_PbrSunViewDy, .00465f);
    }
    float visibility = PbrSmithVisibility(pbr.NdotV, NdotLScalar, pbr.Alpha2, pbr.SmithView);

    float oneMinusVdotH = 1.0f - VdotH;
    float oneMinusVdotH2 = oneMinusVdotH * oneMinusVdotH;
    float oneMinusVdotH5 = oneMinusVdotH2 * oneMinusVdotH2 * oneMinusVdotH;

    float3 F = pbr.F0 + (1.0f - pbr.F0) * oneMinusVdotH5;

    const uint model = shading.Model;
    const float strength = shading.Strength;
    if (model == kShadingAnisotropic && strength > 0.0f)
    {
        // 面の接線方向の異方性 GGX（Burley 2012）。
        float3 T = SurfaceTangent(N);
        float3 B = cross(N, T);
        float aspect = sqrt(1.0f - 0.9f * strength);
        float at = max(pbr.Alpha / aspect, 0.002f);
        float ab = max(pbr.Alpha * aspect, 0.002f);
        float TdotH = dot(T, H);
        float BdotH = dot(B, H);
        float denominator = TdotH * TdotH / (at * at) + BdotH * BdotH / (ab * ab) + NdotH * NdotH;
        D = 1.0f / max(PI * at * ab * denominator * denominator, 0.00001f);
    }
    if (model == kShadingSkin && strength > 0.0f)
    {
        // 2 ローブの皮膚の鏡面反射（Jimenez / d'Eon）：鋭い油膜層と広い表皮。
        float roughA = max(pbr.Roughness * 0.75f, 0.04f);
        float roughB = min(pbr.Roughness * 1.35f, 1.0f);
        float aA = roughA * roughA;
        float aB = roughB * roughB;
        float dA = NdotH * NdotH * (aA * aA - 1.0f) + 1.0f;
        float dB = NdotH * NdotH * (aB * aB - 1.0f) + 1.0f;
        float twoLobe = 0.85f * aA * aA / max(PI * dA * dA, 0.00001f) + 0.15f * aB * aB / max(PI * dB * dB, 0.00001f);
        D = lerp(D, twoLobe, strength);
    }

    float3 specularBRDF = D * visibility * F;
    specularBRDF *= pbr.EnergyCompensation;

    float3 diffuseBRDF = (1.0f - F) * pbr.DiffuseAlbedoOverPi;

    float3 diffuseTerm = diffuseBRDF * NdotLScalar;
    float3 specularTerm = specularBRDF * NdotLScalar;
    float3 extra = 0.0f;

    if (model == kShadingSkin && strength > 0.0f)
    {
        // 事前積分形式の散乱：チャンネル別のラップ（赤が最も遠くまで散乱）で
        // 明暗境界を柔らかい赤みへ変え、正規化して総エネルギーを保つ。
        float3 wrap = float3(0.55f, 0.22f, 0.16f) * strength;
        float3 scattered = saturate((rawNdotL + wrap) / (1.0f + wrap)) / (1.0f + wrap);
        diffuseTerm = diffuseBRDF * lerp(NdotLScalar.xxx, scattered, strength);
        // 耳や指などの薄い部分：裏から透過する光。
        float3 transmitDirection = SafeNormalizeCommon(L + N * 0.35f, L);
        float transmission = pow(saturate(dot(V, -transmitDirection)), 4.0f) * saturate(-rawNdotL + 0.3f);
        extra += pbr.Albedo * float3(1.0f, 0.35f, 0.22f) * transmission * strength * 0.35f;
    }
    else if (model == kShadingHair && strength > 0.0f)
    {
        // ずらした 2 ローブの Kajiya-Kay（Scheuermann 2004）：白い一次成分と色付きの二次成分。
        float3 T = SurfaceTangent(N);
        float exponent = clamp(2.0f / max(pbr.Alpha2, 0.0004f), 4.0f, 512.0f);
        float primary = KajiyaKaySpecular(SafeNormalizeCommon(T + N * -0.08f, T), H, exponent);
        float secondary = KajiyaKaySpecular(SafeNormalizeCommon(T + N * 0.12f, T), H, exponent * 0.25f);
        float3 hairSpecular = (F * primary + pbr.Albedo * secondary * 0.6f) * NdotLScalar * 0.25f;
        specularTerm = lerp(specularTerm, hairSpecular, strength);
        // 毛束は明暗境界の周囲へ光を散乱する。
        diffuseTerm = lerp(diffuseTerm, pbr.DiffuseAlbedoOverPi * saturate(rawNdotL * 0.75f + 0.25f), strength);
    }
    else if (model == kShadingSheen && strength > 0.0f)
    {
        // 布のシーン反射：Charlie 分布と Neubelt の可視性項。
        float sheenVisibility = 1.0f / max(4.0f * (NdotLScalar + pbr.NdotV - NdotLScalar * pbr.NdotV), 0.00001f);
        float3 sheenColor = lerp(float3(1.0f, 1.0f, 1.0f), pbr.Albedo, 0.5f) * strength;
        extra += sheenColor * DistributionCharlie(NdotH, pbr.Roughness) * sheenVisibility * NdotLScalar;
        diffuseTerm *= 1.0f - 0.25f * strength;
    }
    else if (model == kShadingClearCoat && strength > 0.0f)
    {
        // クリアコート：ポリウレタン層、IOR 1.5、固定の低い粗さ、Kelemen の可視性。
        const float coatAlpha = 0.06f * 0.06f;
        float dc = NdotH * NdotH * (coatAlpha * coatAlpha - 1.0f) + 1.0f;
        float coatD = coatAlpha * coatAlpha / max(PI * dc * dc, 0.00001f);
        float coatV = 0.25f / max(VdotH * VdotH, 0.0001f);
        float coatF = (0.04f + 0.96f * oneMinusVdotH5) * strength;
        diffuseTerm *= 1.0f - coatF;
        specularTerm *= 1.0f - coatF;
        extra += (coatD * coatV * coatF * NdotLScalar).xxx;
    }

    return diffuseTerm + specularTerm * g_LightSpecularScale + extra;
}

float3 EvaluatePbrDirectLightPrecomputed(float3 N, float3 V, float3 L, float3 radiance, PbrSurfacePrecomputed pbr,
                                        bool finiteSun = false)
{
    return EvaluatePbrLobes(N, V, L, pbr, g_ShadingModel, finiteSun) * radiance;
}

float3 EvaluatePbrDirectLight(float3 N, float3 V, float3 L, float3 radiance, float3 albedo, float3 materialData,
                              float shadowSoftness)
{
    PbrSurfacePrecomputed pbr = BuildPbrSurfacePrecomputed(N, V, albedo, materialData, shadowSoftness);
    return EvaluatePbrDirectLightPrecomputed(N, V, L, radiance, pbr);
}

// ---------------------------------------------------------------------------------------------
// 矩形面光源の LTC（Heitz 2016）。地平線クリッピングと Hill の辺積分。
// ---------------------------------------------------------------------------------------------
void RectLightBasis(float3 emitNormal, out float3 right, out float3 up)
{
    float3 axis = abs(emitNormal.y) > 0.99f ? float3(1.0f, 0.0f, 0.0f) : float3(0.0f, 1.0f, 0.0f);
    right = normalize(cross(axis, emitNormal));
    up = cross(emitNormal, right);
}

float3 LtcIntegrateEdgeVector(float3 v1, float3 v2)
{
    float x = dot(v1, v2);
    float y = abs(x);
    float a = 0.8543985f + (0.4965155f + 0.0145206f * y) * y;
    float b = 3.4175940f + (4.1616724f + y) * y;
    float v = a / b;
    float thetaOverSin = x > 0.0f ? v : 0.5f * rsqrt(max(1.0f - x * x, 1e-7f)) - v;
    return cross(v1, v2) * thetaOverSin;
}

void LtcClipQuadToHorizon(inout float3 L[5], out int n)
{
    int config = 0;
    if (L[0].z > 0.0f)
    {
        config += 1;
    }
    if (L[1].z > 0.0f)
    {
        config += 2;
    }
    if (L[2].z > 0.0f)
    {
        config += 4;
    }
    if (L[3].z > 0.0f)
    {
        config += 8;
    }
    n = 0;
    if (config == 1)
    {
        n = 3;
        L[1] = -L[1].z * L[0] + L[0].z * L[1];
        L[2] = -L[3].z * L[0] + L[0].z * L[3];
    }
    else if (config == 2)
    {
        n = 3;
        L[0] = -L[0].z * L[1] + L[1].z * L[0];
        L[2] = -L[2].z * L[1] + L[1].z * L[2];
    }
    else if (config == 3)
    {
        n = 4;
        L[2] = -L[2].z * L[1] + L[1].z * L[2];
        L[3] = -L[3].z * L[0] + L[0].z * L[3];
    }
    else if (config == 4)
    {
        n = 3;
        L[0] = -L[3].z * L[2] + L[2].z * L[3];
        L[1] = -L[1].z * L[2] + L[2].z * L[1];
    }
    else if (config == 6)
    {
        n = 4;
        L[0] = -L[0].z * L[1] + L[1].z * L[0];
        L[3] = -L[3].z * L[2] + L[2].z * L[3];
    }
    else if (config == 7)
    {
        n = 5;
        L[4] = -L[3].z * L[0] + L[0].z * L[3];
        L[3] = -L[3].z * L[2] + L[2].z * L[3];
    }
    else if (config == 8)
    {
        n = 3;
        L[0] = -L[0].z * L[3] + L[3].z * L[0];
        L[1] = -L[2].z * L[3] + L[3].z * L[2];
        L[2] = L[3];
    }
    else if (config == 9)
    {
        n = 4;
        L[1] = -L[1].z * L[0] + L[0].z * L[1];
        L[2] = -L[2].z * L[3] + L[3].z * L[2];
    }
    else if (config == 11)
    {
        n = 5;
        L[4] = L[3];
        L[3] = -L[2].z * L[3] + L[3].z * L[2];
        L[2] = -L[2].z * L[1] + L[1].z * L[2];
    }
    else if (config == 12)
    {
        n = 4;
        L[1] = -L[1].z * L[2] + L[2].z * L[1];
        L[0] = -L[0].z * L[3] + L[3].z * L[0];
    }
    else if (config == 13)
    {
        n = 5;
        L[4] = L[3];
        L[3] = L[2];
        L[2] = -L[1].z * L[2] + L[2].z * L[1];
        L[1] = -L[1].z * L[0] + L[0].z * L[1];
    }
    else if (config == 14)
    {
        n = 5;
        L[4] = -L[0].z * L[3] + L[3].z * L[0];
        L[0] = -L[0].z * L[1] + L[1].z * L[0];
    }
    else if (config == 15)
    {
        n = 4;
    }
    if (n == 3)
    {
        L[3] = L[0];
    }
    if (n == 4)
    {
        L[4] = L[0];
    }
}

// minv で変換した四角形のコサイン重み付き積分（形態係数）。
float LtcEvaluateQuad(float3 N, float3 V, float3 P, float3x3 minv, float3 corners[4])
{
    float3 T1 = SafeNormalizeCommon(V - N * dot(V, N), SurfaceTangent(N));
    float3 T2 = cross(N, T1);
    float3x3 transform = mul(minv, float3x3(T1, T2, N));
    float3 L[5];
    L[0] = mul(transform, corners[0] - P);
    L[1] = mul(transform, corners[1] - P);
    L[2] = mul(transform, corners[2] - P);
    L[3] = mul(transform, corners[3] - P);
    L[4] = L[3];
    int n;
    LtcClipQuadToHorizon(L, n);
    if (n == 0)
    {
        return 0.0f;
    }
    L[0] = normalize(L[0]);
    L[1] = normalize(L[1]);
    L[2] = normalize(L[2]);
    L[3] = normalize(L[3]);
    L[4] = normalize(L[4]);
    float sum = LtcIntegrateEdgeVector(L[0], L[1]).z + LtcIntegrateEdgeVector(L[1], L[2]).z +
                LtcIntegrateEdgeVector(L[2], L[3]).z;
    if (n >= 4)
    {
        sum += LtcIntegrateEdgeVector(L[3], L[4]).z;
    }
    if (n == 5)
    {
        sum += LtcIntegrateEdgeVector(L[4], L[0]).z;
    }
    return abs(sum) / (2.0f * 3.14159265f);
}

// 発光体の放射輝度 1 に対する出射放射輝度を返す（拡散と鏡面反射、標準 GGX）。
float3 EvaluateRectLightLtcTinted(float3 N, float3 V, float3 P, float3 center, float3 emitNormal, float width,
                                  float height, float3 albedo, float3 materialData, float3 diffuseTint,
                                  float3 specularTint, float3 F0)
{
    if (dot(P - center, emitNormal) <= 0.0f)
    {
        return 0.0f; // 片面の発光体
    }
    float3 right, up;
    RectLightBasis(emitNormal, right, up);
    right *= width * 0.5f;
    up *= height * 0.5f;
    float3 corners[4] = {center + right + up, center + right - up, center - right - up, center - right + up};
    float metallic = saturate(materialData.r);
    float roughness = clamp(materialData.g, 0.04f, 1.0f);
    float NdotV = saturate(dot(N, V));
    float diffuse = LtcEvaluateQuad(N, V, P, float3x3(1, 0, 0, 0, 1, 0, 0, 0, 1), corners);
    float3 specular = 0.0f;
#ifdef SURFACE_PBR_LUTS
    float2 uv = PbrLutUv(NdotV, roughness);
    float4 t1 = LtcMatrixLut.SampleLevel(PbrLutSampler, uv, 0);
    float2 t2 = LtcAmplitudeLut.SampleLevel(PbrLutSampler, uv, 0);
    float3x3 minv = float3x3(t1.x, 0.0f, t1.y, 0.0f, 1.0f, 0.0f, t1.z, 0.0f, t1.w);
    float3 FssEss = F0 * (t2.x - t2.y) + t2.y;
    // t2.x がすでに分割和 Ess = A + B と一致するため、エネルギー補償のために LUT を再参照しない。
    float3 energyCompensation = float3(1.0f, 1.0f, 1.0f);
    if (QualityEnergyCompensation())
    {
        float Ess = max(t2.x, 0.05f);
        energyCompensation = 1.0f + F0 * (1.0f / Ess - 1.0f);
    }
    specular = LtcEvaluateQuad(N, V, P, minv, corners) * FssEss * energyCompensation;
#endif
    float3 kD = (1.0f - F0) * (1.0f - metallic);
    return albedo * kD * diffuse * diffuseTint + specular * specularTint;
}

float3 EvaluateRectLightLtc(float3 N, float3 V, float3 P, float3 center, float3 emitNormal, float width, float height,
                            float3 albedo, float3 materialData)
{
    PbrSurfacePrecomputed pbr = BuildPbrSurfacePrecomputed(N, V, albedo, materialData, 0.0f);
    return EvaluateRectLightLtcTinted(N, V, P, center, emitNormal, width, height, albedo, materialData, 1.0f, 1.0f, pbr.F0);
}

// ---------------------------------------------------------------------------------------------
// MegaLights M7：テクスチャ付き矩形ライト
//   Rect の Extra.w = テクスチャ番号 + 1（エンジンのテクスチャ SRV の並び。0 = なし）
//   LTC の解析解に掛ける色を、拡散は法線方向・鏡面は反射方向が発光面と交わる点のテクスチャで近似する
//   （Heitz 2016 の textured LTC の簡易版。ミップは距離と粗さから決める）
// ---------------------------------------------------------------------------------------------
#ifdef MEGALIGHTS_LIGHT_TEXTURES
Texture2D<float4> MegaLightTextures[512] : register(t0, space5);
#define IES_TEXTURE_HEAP MegaLightTextures
#include "IesProfileSampling.hlsli"

float3 MLSampleRectTexture(uint textureIndex, float3 center, float3 emitNormal, float width, float height,
                           float3 origin, float3 direction, float footprint)
{
    float3 right, up;
    RectLightBasis(emitNormal, right, up);
    // 発光面との交点（交わらないときは面への最近点）
    const float denominator = dot(direction, -emitNormal);
    float3 hit = origin + direction * max(dot(origin - center, emitNormal) / max(denominator, 1.0e-4f), 0.0f);
    if (denominator <= 1.0e-4f)
    {
        hit = origin - emitNormal * dot(origin - center, emitNormal);
    }
    const float2 uv = saturate(
        float2(dot(hit - center, right) / max(width, 1.0e-3f), -dot(hit - center, up) / max(height, 1.0e-3f)) + 0.5f);
    uint textureWidth, textureHeight, mipCount;
    MegaLightTextures[NonUniformResourceIndex(textureIndex)].GetDimensions(0, textureWidth, textureHeight, mipCount);
    const float texels = footprint / max(max(width, height), 1.0e-3f) * (float)max(textureWidth, textureHeight);
    const float lod = clamp(log2(max(texels, 1.0f)), 0.0f, (float)max(mipCount, 1u) - 1.0f);
    return MegaLightTextures[NonUniformResourceIndex(textureIndex)].SampleLevel(TextureSampler, uv, lod).rgb;
}

float3 MLRectTextureMean(uint textureIndex)
{
    uint textureWidth, textureHeight, mipCount;
    MegaLightTextures[NonUniformResourceIndex(textureIndex)].GetDimensions(0, textureWidth, textureHeight, mipCount);
    return MegaLightTextures[NonUniformResourceIndex(textureIndex)]
        .SampleLevel(TextureSampler, float2(0.5f, 0.5f), (float)max(mipCount, 1u) - 1.0f)
        .rgb;
}
#endif
// ライブトゥーン：陰影ランプをエンジンのテクスチャ表（MegaLightTextures）から読むため、その宣言の後に置く。
#include "LiveToonStyle.hlsli"
// ---------------------------------------------------------------------------------------------
// 1 ライト分の評価（従来のライトループの本体を関数化。結果は acc に加算）
//   cbIndex >= 0 : LightParams 配列のライト。シャドウマップ / VSM / DXR 影 / コンタクト影 / 雲影は従来どおり
//   cbIndex <  0 : MegaLights グリッドのローカルライト
//   sampleWeight      : 寄与に掛ける重み（M2 では 1/(N·p)。それ以外は 1）
//   visibilityOverride: >= 0 なら影の計算をせずこの可視率を使う（M2 の影レイ / リファレンス）
// ---------------------------------------------------------------------------------------------
struct SurfaceLightAccumulator
{
    SurfaceAtmosphereReceiver Atmosphere; // Draw-local, fixed for this receiver; not accumulated.
    float3 PbrDirect;
    float3 DirSum;
    float3 ColorSum;
    float WeightSum;
    float MaxAttenuation;
    float VolumeSum;
    float RangeSum;
    float ShadowSum;
};

// Multiplicative visibility has an absorbing black value. Check bits so that
// mixed colors, subnormals and non-finite inputs are never classified as black.
bool SurfaceShadowMayTransmit(float3 visibility)
{
    uint3 bits = asuint(visibility);
    return ((bits.x | bits.y | bits.z) & 0x7fffffffu) != 0u;
}

void AccumulateSurfaceLight(int cbIndex, float4 lightDirection, float4 lightPositionType, float4 lightExtra,
                            float4 lightColorData, bool decalLight, bool gridCastShadow, float sampleWeight,
                            float visibilityOverride, float3 worldPos, float3 worldPosDx, float3 worldPosDy,
                            float3 normal, float2 pixelPosition, int shadowFilterRadius, bool evaluatePbr,
                            float3 viewDir, float3 albedo, float3 materialData, float shadowSoftness,
                            float3 monitorColor, float4 iesProfile, PbrSurfacePrecomputed pbrPrecomputed,
                            bool accumulateLegacyAggregate, inout SurfaceLightAccumulator acc)
{
    // Kind 6 is a transient lightning channel. Only native shadow-aware receivers
    // may reinterpret it as a point light. Fail dark when the TLAS isn't ready.
    const bool weatherFlash = lightPositionType.w == 6.0f;
    if (weatherFlash)
    {
#ifdef SHADER_RAYTRACING
        if (cbIndex < 0 || cbIndex >= MAX_SHADER_LIGHTS || decalLight || visibilityOverride >= 0 ||
            !all(SceneRayFlags.xyz > 0.5f))
            return;
        if (SceneShadowLights[cbIndex].x == 0u)
            return;
        lightPositionType.w = 1.0f;
#else
        return;
#endif
    }
    float3 singleDir;
    float singleAttenuation;
    float singleVolume;
    ResolveSingleLightCommon(worldPos, lightDirection, lightPositionType, lightExtra, singleDir, singleAttenuation,
                             singleVolume);

    float lightIntensityValue = max(lightColorData.a, 0.0f);
    [branch] if (singleAttenuation <= 0.000001f || lightIntensityValue <= 0.000001f)
    {
        return;
    }
    // ライトごとのスペキュラ倍率（ギラつきを抑える。ディフューズは変えない）
    g_LightSpecularScale = decalLight ? 1.0f : LightSpecularScaleCommon(iesProfile.w);

    float3 shadowVisibility = 1.0f;
    [branch] if (visibilityOverride >= 0.0f)
    {
        // MegaLights M2 / リファレンス：影レイの結果（可視率）が与えられている
        shadowVisibility = visibilityOverride;
    }
    else if (cbIndex >= 0)
    {
        const int i = cbIndex;
        const bool directionalShadow =
            LightPositionTypes[i].w < 0.5f && SceneLightCastsShadowCommon(i, LightShadowData[i].x >= -0.5f);
#ifdef MEGALIGHTS_FORWARD
        // 画面空間の DXR 可視性は GBuffer にある不透明面の値。
        // Forward+ では受光面のワールド座標から影レイを飛ばす。
        const bool useRayShadow = false;
#else
        const bool useRayShadow = !decalLight && directionalShadow && RaytracingFlags.x > 0.5f &&
                                  RaytracingFlags.z > 0.5f && RaytracingSunDirection.w > 0.5f &&
                                  dot(singleDir, RaytracingSunDirection.xyz) > 0.999f;
#endif
        // 主太陽光にはデノイズ済みの可視性テクスチャがある。
        // 直後に結果を上書きするインラインレイは発行しない。
#ifdef SHADER_RAYTRACING
        const bool useInlineShadow = SceneRayFlags.x > 0.5f && SceneRayFlags.z > 0.5f;
        if (!decalLight && useInlineShadow && !useRayShadow)
        {
            // マテリアル対応の影レイ（RP_RAY_SHADOW_MATERIALS）では、半透明キャスターの色付き透過率まで返る
            if (directionalShadow && (evaluatePbr || IsLiveToonClass(g_LiveToonClass)))
            {
                shadowVisibility = TraceSceneDirectionalShadowColor(worldPos + g_PomShadowOffset, normal, singleDir);
            }
            else
            {
                shadowVisibility = SceneShadowForLightColorCommon(i, worldPos + g_PomShadowOffset, normal, singleDir);
            }
        }
#endif
        // DXR の補助マップ：マテリアル対応の影レイが無効なときはアルファテスト / 透過率のキャスター、
        // 有効なときは TLAS に入らない 3D スプライトだけが入る（無ければ 1 が返る）。
        [branch] if (!decalLight && SurfaceShadowMayTransmit(shadowVisibility))
        {
            shadowVisibility *= SampleRasterSurfaceShadow(i, worldPos + g_PomShadowOffset,
                                                         worldPosDx + g_PomShadowOffsetDx, worldPosDy + g_PomShadowOffsetDy,
                                                         normal, singleDir, shadowFilterRadius);
        }

        // スクリーン空間のコンタクトシャドウ（最大 24 回の深度マーチ）は、結果が捨てられる場合は計算しない。
        // 以前は DXR 影（SceneRayFlags.x）やデノイズ済み RT 可視性（useRayShadow）で上書きされる場合も
        // 全ピクセルで計算してから捨てていた。
        bool useContactShadow = !decalLight && directionalShadow && !useRayShadow;
#ifdef SHADER_RAYTRACING
        useContactShadow = useContactShadow && SceneRayFlags.x < 0.5f;
#endif
        [branch] if (useContactShadow && SurfaceShadowMayTransmit(shadowVisibility))
        {
            const float contactVisibility = SampleContactShadow(worldPos + g_PomShadowOffset, normal, singleDir);
            shadowVisibility *= lerp(1.0f, contactVisibility, 0.45f);
        }
        [branch] if (useRayShadow && SurfaceShadowMayTransmit(shadowVisibility))
        {
            uint rayWidth;
            uint rayHeight;
            RaytracedVisibility.GetDimensions(rayWidth, rayHeight);
            shadowVisibility *=
                RaytracedVisibility.SampleLevel(TextureSampler, pixelPosition / float2(rayWidth, rayHeight), 0).r;
#if defined(SHADER_RAYTRACING) && !defined(MEGALIGHTS_FORWARD)
            // デノイズ済みの可視性は不透明 + アルファテストのキャスター。半透明 / ガラスの色付き透過率はここで掛ける
            [branch] if (SurfaceShadowMayTransmit(shadowVisibility))
            {
                shadowVisibility *= TraceSceneSunTransmittance(worldPos + g_PomShadowOffset, normal, singleDir);
            }
#endif
        }
        bool useLegacyDistanceShadow = !useRayShadow && !decalLight && directionalShadow;
#ifdef SHADER_RAYTRACING
        useLegacyDistanceShadow = useLegacyDistanceShadow && SceneRayFlags.x < 0.5f;
#endif
        [branch] if (useLegacyDistanceShadow && SurfaceShadowMayTransmit(shadowVisibility))
        {
            shadowVisibility *= SampleDistanceFieldShadow(worldPos + g_PomShadowOffset, normal, singleDir);
        }
        // ラスターと DXR の可視性の後に適用し、どちらの経路も雲の消散を上書きしないようにする。
        [branch] if (!decalLight && i == CloudSunIndex() && SurfaceShadowMayTransmit(shadowVisibility))
        {
            // 雲と高さフォグの層が太陽光を遮る（霧の底の地表は直射が弱まり、拡散光が主になる）。
            shadowVisibility *= CloudSunVisibility(worldPos) * HeightFogLightTransmittance(worldPos, singleDir);
        }
        // POM の凹凸が自分に落とす影（ラスター／DXR どちらの可視性にも掛ける）。
        if (!decalLight && g_PomSelfShadow < 1.0f && dot(singleDir, g_PomSelfShadowLight) > 0.995f)
        {
            shadowVisibility *= g_PomSelfShadow;
        }
    }
#ifdef SHADER_RAYTRACING
    else if (gridCastShadow && SceneRayFlags.x > 0.5f && SceneRayFlags.z > 0.5f)
    {
        // MegaLights M1 と Forward のグリッドライトも発光半径を使う。
        // 最適化：点 / スポット光で N・L < -0.6 なら、ラップ照明（最大 0.55）を含めても寄与が 0 なので
        // 影レイを省く（矩形 / カプセル / ボリュームは中心方向と寄与が一致しないので対象外）
        shadowVisibility = lightPositionType.w < 2.5f && dot(normal, singleDir) < -0.6f
                               ? float3(0.0f, 0.0f, 0.0f)
                               : TraceSceneLocalShadowColor(worldPos + g_PomShadowOffset, normal, singleDir,
                                                       lightPositionType.xyz, iesProfile.z);
    }
#endif
    float3 authoredLightColor = max(lightColorData.rgb, float3(0.0f, 0.0f, 0.0f));
#ifdef MEGALIGHTS_LIGHT_TEXTURES
    if (!decalLight && lightPositionType.w > 0.5f)
    {
        authoredLightColor *= SampleIesProfile(iesProfile, lightDirection.xyz, worldPos - lightPositionType.xyz);
    }
    // M7：テクスチャ付き矩形ライト。非 PBR の陰影・平均ライトにはテクスチャの平均色を使う
    const uint lightTexture = (cbIndex < 0 && abs(lightPositionType.w - 4.0f) < 0.5f) ? (uint)round(lightExtra.w) : 0u;
    float3 textureMean = 1.0f;
    if (lightTexture != 0u)
    {
        textureMean = max(MLRectTextureMean(lightTexture - 1u), 1.0e-4f);
        authoredLightColor *= textureMean;
    }
#endif
    if (decalLight)
    {

        authoredLightColor *= monitorColor;
    }
    // A fully hidden channel must not perturb legacy/toon weights or silhouette fill.
    if (weatherFlash && !any(shadowVisibility > 0))
        return;
    float3 singleColor = authoredLightColor * lightIntensityValue * singleAttenuation * shadowVisibility;
    if (!decalLight)
    {
        singleColor = ApplySurfaceAtmosphereReceiver(acc.Atmosphere, singleDir, singleColor, singleVolume);
    }

    if (evaluatePbr)
    {
#ifdef SURFACE_PBR_LUTS
        const bool rectLight = lightExtra.z >= 0.0f && !decalLight &&
                               abs(lightPositionType.w - 4.0f) < 0.5f && QualityFlags.y > 0.5f;
#else
        const bool rectLight = false;
#endif
        [branch] if (rectLight)
        {
            float3 toCenter = lightPositionType.xyz - worldPos;
            float rangeFade = saturate(1.0f - length(toCenter) / max(lightDirection.w, 0.01f));
            float3 emitterRadiance =
                authoredLightColor * lightIntensityValue * shadowVisibility * rangeFade * rangeFade;
            const float3 emitNormal = SafeNormalizeCommon(lightDirection.xyz, float3(0.0f, -1.0f, 0.0f));
            float3 diffuseTint = 1.0f;
            float3 specularTint = 1.0f;
#ifdef MEGALIGHTS_LIGHT_TEXTURES
            if (lightTexture != 0u)
            {
                // 平均色は emitterRadiance に入っているので、ここでは平均との比を掛ける
                const float distance = length(toCenter);
                const float roughness = clamp(materialData.g, 0.04f, 1.0f);
                diffuseTint = MLSampleRectTexture(lightTexture - 1u, lightPositionType.xyz, emitNormal, lightExtra.x,
                                                  lightExtra.y, worldPos, normal, distance * 2.0f) /
                              textureMean;
                specularTint = MLSampleRectTexture(lightTexture - 1u, lightPositionType.xyz, emitNormal, lightExtra.x,
                                                   lightExtra.y, worldPos, reflect(-viewDir, normal),
                                                   distance * roughness * roughness * 2.0f) /
                               textureMean;
            }
#endif
            acc.PbrDirect +=
                sampleWeight *
                EvaluateRectLightLtcTinted(normal, viewDir, worldPos, lightPositionType.xyz, emitNormal, lightExtra.x,
                                           lightExtra.y, albedo, materialData, diffuseTint,
                                           specularTint * g_LightSpecularScale, pbrPrecomputed.F0) *
                emitterRadiance;
        }
        else
        {
            const bool finiteSun = cbIndex >= 0 && !decalLight && cbIndex == CloudSunIndex();
            acc.PbrDirect += sampleWeight * EvaluatePbrDirectLightPrecomputed(normal, viewDir, singleDir, singleColor,
                                                                              pbrPrecomputed, finiteSun);
        }
    }

    [branch] if (IsLiveToonClass(g_LiveToonClass))
    {
        // ライブスタイルは影を陰影の乗算色にまとめるため、影なしの放射輝度と可視率を分けて渡す。
        // 大気の適用は lightColor に線形なので、singleColor = toonRadiance * shadowVisibility と一致する。
        float3 toonRadiance = authoredLightColor * lightIntensityValue * singleAttenuation;
        if (!decalLight)
        {
            float toonVolume = 0.0f;
            toonRadiance = ApplySurfaceAtmosphereReceiver(acc.Atmosphere, singleDir, toonRadiance, toonVolume);
        }
        acc.PbrDirect += sampleWeight * EvaluateLiveToonLightStyled(
            albedo, normal, viewDir, singleDir, toonRadiance, shadowVisibility, decalLight ? 1.0f : lightPositionType.w,
            g_LiveToonClass, materialData.g, g_LiveToonShadow.x, shadowSoftness, g_LiveToonShadow.y);
    }

    if (accumulateLegacyAggregate)
    {
        float weight = max(dot(authoredLightColor * lightIntensityValue, float3(0.299f, 0.587f, 0.114f)), 0.0001f) *
                       singleAttenuation * sampleWeight;
        acc.DirSum += singleDir * weight;
        acc.ColorSum += singleColor * sampleWeight;
        acc.WeightSum += weight;
        acc.MaxAttenuation = max(acc.MaxAttenuation, singleAttenuation);
        float visibilityLuminance = dot(shadowVisibility, float3(0.2126f, 0.7152f, 0.0722f));
        acc.VolumeSum += singleVolume * lightIntensityValue * visibilityLuminance;
        acc.RangeSum += saturate((max(lightDirection.w, 1.0f) - 1.0f) / 7.0f) * weight;
        acc.ShadowSum += visibilityLuminance * weight;
    }
    g_LightSpecularScale = 1.0f;
}

#if defined(MEGALIGHTS_GRID) && !defined(MEGALIGHTS_FORWARD)
// ---------------------------------------------------------------------------------------------
// MegaLights M2 / M3（ディファードのみ）
// ---------------------------------------------------------------------------------------------
void MLAccumulateSampleSet(uint2 samplePixel, float weight, float3 worldPos, float3 worldPosDx, float3 worldPosDy,
                           float3 normal, float2 pixelPosition, int shadowFilterRadius, float3 viewDir, float3 albedo,
                           float3 materialData, float shadowSoftness, float3 monitorColor,
                           PbrSurfacePrecomputed pbrPrecomputed, bool accumulateLegacyAggregate,
                           bool trackMinHitDistance, inout float minHitDistance, inout SurfaceLightAccumulator acc)
{
    const uint sampleCount = MLStochastic.y;
    const uint sampleBase = MLSampleBase(samplePixel);
    const float scale = weight / (float)max(sampleCount, 1u);
    [loop] for (uint sampleIndex = 0u; sampleIndex < sampleCount; ++sampleIndex)
    {
        const uint4 lightSample = MegaLightSamples[sampleBase + sampleIndex];
        if ((lightSample.x & ML_SAMPLE_VALID) == 0u)
        {
            continue;
        }
        const MegaLightData sampledLight = MegaLightBuffer[lightSample.x & ML_SAMPLE_INDEX];
        if (trackMinHitDistance)
        {
            minHitDistance = min(minHitDistance, length(sampledLight.PositionType.xyz - worldPos));
        }
        const float visibility = (lightSample.x & ML_SAMPLE_VISIBLE) != 0u ? 1.0f : 0.0f;
        AccumulateSurfaceLight(-1, sampledLight.DirectionRange, sampledLight.PositionType, sampledLight.Extra,
                               sampledLight.Color, false, false, asfloat(lightSample.y) * scale, visibility, worldPos,
                               worldPosDx, worldPosDy, normal, pixelPosition, shadowFilterRadius, true, viewDir, albedo,
                               materialData, shadowSoftness, monitorColor, sampledLight.IesProfile, pbrPrecomputed,
                               accumulateLegacyAggregate, acc);
    }
}

// N 個のサンプルを 1/(N·p) の重みと影レイの可視率で評価（ML6）
//   半解像度：このピクセルを囲む 2x2 のサンプル空間のピクセルを、深度・法線が近いものだけ重み付きで使う。
//   各サンプルはこのピクセルの位置・法線・材質で評価し直す（選択確率と可視率は代表ピクセルのもの = 近似）
void MLAccumulateStochasticSamples(float3 worldPos, float3 worldPosDx, float3 worldPosDy, float3 normal,
                                   float2 pixelPosition, int shadowFilterRadius, float3 viewDir, float3 albedo,
                                   float3 materialData, float shadowSoftness, float3 monitorColor,
                                   PbrSurfacePrecomputed pbrPrecomputed, bool accumulateLegacyAggregate,
                                   inout SurfaceLightAccumulator acc, out float outRepresentativeHitDistance,
                                   bool trackRepresentativeHitDistance = false)
{
    outRepresentativeHitDistance = 1.0e4f;
    const uint2 pixel = uint2(pixelPosition);
    if (MLSampleScale() == 1u)
    {
        MLAccumulateSampleSet(pixel, 1.0f, worldPos, worldPosDx, worldPosDy, normal, pixelPosition, shadowFilterRadius,
                              viewDir, albedo, materialData, shadowSoftness, monitorColor, pbrPrecomputed,
                              accumulateLegacyAggregate, trackRepresentativeHitDistance, outRepresentativeHitDistance,
                              acc);
        return;
    }
    const uint2 representativeSample = MLScreenToSample(pixel);
    const float viewZ = mul(float4(worldPos, 1.0f), MLWorldToView).z;
    // サンプルの代表ピクセルを基準にした双線形の位置
    const uint2 offsets[4] = {uint2(0u, 0u), uint2(1u, 1u), uint2(1u, 0u), uint2(0u, 1u)};
    const float2 position = (float2(pixel) - float2(offsets[MLSampleGrid.w & 3u])) * 0.5f;
    const int2 base = int2(floor(position));
    const float2 f = position - float2(base);
    float weights[4];
    uint2 candidates[4];
    float weightSum = 0.0f;
    [unroll] for (uint index = 0u; index < 4u; ++index)
    {
        const int2 c = base + int2(index & 1u, index >> 1u);
        weights[index] = 0.0f;
        candidates[index] = uint2(clamp(c, int2(0, 0), int2(MLSampleGrid.xy) - 1));
        if (any(c < 0) || any(c >= int2(MLSampleGrid.xy)))
        {
            continue;
        }
        const uint2 q = MLSampleToScreen(candidates[index]);
        const float qDepth = DepthTexture.Load(int3(q, 0));
        if (!MLIsGeometryDepth(qDepth))
        {
            continue;
        }
        const float relative = abs(MLViewZFromDepth(qDepth) - viewZ) / max(viewZ, 1.0e-3f);
        const float3 qNormal = DecodeGBufferNormal(NormalTexture.Load(int3(q, 0)).xyz);
        const float bilinear = ((index & 1u) ? f.x : 1.0f - f.x) * ((index >> 1u) ? f.y : 1.0f - f.y);
        weights[index] =
            (bilinear + 1.0e-3f) * saturate(1.0f - relative / 0.05f) * pow(saturate(dot(qNormal, normal)), 16.0f);
        weightSum += weights[index];
    }
    if (weightSum <= 1.0e-5f)
    {
        // 近いサンプルが無い（細い物体・境界）：このピクセルを含むサンプルだけを使う
        MLAccumulateSampleSet(representativeSample, 1.0f, worldPos, worldPosDx, worldPosDy, normal, pixelPosition,
                              shadowFilterRadius, viewDir, albedo, materialData, shadowSoftness, monitorColor,
                              pbrPrecomputed, accumulateLegacyAggregate, trackRepresentativeHitDistance,
                              outRepresentativeHitDistance, acc);
        return;
    }
    bool trackedRepresentative = false;
    [loop] for (uint candidate = 0u; candidate < 4u; ++candidate)
    {
        if (weights[candidate] <= 0.0f)
        {
            continue;
        }
        const bool isRepresentative =
            trackRepresentativeHitDistance && all(candidates[candidate] == representativeSample);
        if (isRepresentative)
        {
            trackedRepresentative = true;
        }
        MLAccumulateSampleSet(candidates[candidate], weights[candidate] / weightSum, worldPos, worldPosDx, worldPosDy,
                              normal, pixelPosition, shadowFilterRadius, viewDir, albedo, materialData, shadowSoftness,
                              monitorColor, pbrPrecomputed, accumulateLegacyAggregate, isRepresentative,
                              outRepresentativeHitDistance, acc);
    }
    if (trackRepresentativeHitDistance && !trackedRepresentative)
    {
        const uint sampleBase = MLSampleBase(representativeSample);
        for (uint k = 0u; k < MLStochastic.y; ++k)
        {
            const uint4 lightSample = MegaLightSamples[sampleBase + k];
            if ((lightSample.x & ML_SAMPLE_VALID) == 0u)
            {
                continue;
            }
            outRepresentativeHitDistance = min(
                outRepresentativeHitDistance,
                length(MegaLightBuffer[lightSample.x & ML_SAMPLE_INDEX].PositionType.xyz - worldPos));
        }
    }
}

// デモジュレーション係数：拡散アルベド + 鏡面の方向アルベド（DFG の split sum）
//   デノイズはこれで割った値（照明だけ）をぼかし、ディファードで掛け戻す → テクスチャの模様がぼけない
float3 MLRemodulation(PbrSurfacePrecomputed pbr)
{
    float2 dfg = DecodePrimaryDfg(pbr.PrimaryDfgSource);
    if (!pbr.HasDfg)
    {
        dfg = SampleDfg(pbr.NdotV, pbr.Roughness);
    }
    const float3 reflectance = pbr.Albedo * (1.0f - pbr.Metallic) + pbr.F0 * dfg.x + dfg.y;
    return max(reflectance, 0.02f);
}
#endif // MEGALIGHTS_GRID && !MEGALIGHTS_FORWARD

// The return value is the primary DFG source when PBR energy compensation is active.
// Legacy and toon callers that only need the lighting outputs can ignore it.
float2 ResolveSurfaceLightAggregateShadowed(float3 worldPos, float3 worldPosDx, float3 worldPosDy, float3 normal,
                                          float2 pixelPosition, int shadowFilterRadius, bool evaluatePbr,
                                          float3 viewDir, float3 albedo, float3 materialData, float shadowSoftness,
                                          out float3 pbrDirectLight, out float3 lightDir, out float3 lightColor,
                                          out float attenuation, out float volumeScatter, out float rangeBlend,
                                          out float aggregateShadowVisibility, bool accumulateLegacyAggregate = true)
{
    pbrDirectLight = 0.0f;
    lightDir = SafeNormalizeCommon(LightDirection.xyz, float3(0.0f, 1.0f, 0.0f));
    lightColor = max(LightColor.rgb, float3(0.0f, 0.0f, 0.0f)) * max(LightColor.a, 0.0f);
    attenuation = 1.0f;
    volumeScatter = 0.0f;
    rangeBlend = saturate((max(LightDirection.w, 1.0f) - 1.0f) / 7.0f);
    aggregateShadowVisibility = 1.0f;

    int count = min((int)round(LightCount.x), MAX_SHADER_LIGHTS);
    SurfaceLightAccumulator acc = (SurfaceLightAccumulator)0;
    acc.Atmosphere = PrepareSurfaceAtmosphereReceiver(worldPos);
    PbrSurfacePrecomputed pbrPrecomputed = (PbrSurfacePrecomputed)0;
    if (evaluatePbr)
    {
        pbrPrecomputed = BuildPbrSurfacePrecomputed(normal, viewDir, albedo, materialData, shadowSoftness);
    }
#ifdef MEGALIGHTS_GRID
#ifdef MEGALIGHTS_FORWARD
    // M7：Forward / 半透明（グリッドが Forward 用に構築されたフレームだけ）
    const bool gridActive = MLForwardGridActive() && g_MLCellIndex != ML_INVALID_CELL;
#else
    const bool gridActive = MLGridActive() && g_MLCellIndex != ML_INVALID_CELL;
#endif
#endif

    bool useLightGrid = HasLightTileGridCommon();
    uint tileBase = useLightGrid ? LightTileBaseCommon(pixelPosition) : 0u;
    int iterationCount = useLightGrid ? min(MAX_LIGHTS_PER_TILE, max((int)round(LightCount.w), 1)) : count;
    // デカールライトが存在しないタイルでは MonitorTexture をサンプリングしない。
    bool monitorSampled = false;
    float3 monitorColor = float3(1.0f, 1.0f, 1.0f);
    [loop] for (int iteration = 0; iteration < MAX_SHADER_LIGHTS; ++iteration)
    {
        if (iteration >= iterationCount)
        {
            break;
        }
        uint lightIndex = useLightGrid ? LightTileIndices[tileBase + (uint)iteration] : (uint)iteration;
        if (lightIndex == 0xffffffffu)
        {
            if (useLightGrid)
            {
                // LightInstanceBuilderCS は有効ライトを先頭へ連続配置し、空き先頭に番兵を書く。
                break;
            }
            continue;
        }
        if (lightIndex >= (uint)count || LightFlags[lightIndex].w >= 1.5f)
        {
            continue;
        }
#ifdef MEGALIGHTS_FORWARD
        if (LightFlags[lightIndex].y < 0.5f)
#else
        if (LightFlags[lightIndex].x < 0.5f)
#endif
        {
            continue;
        }
        // ライトの照射チャンネル（bit0 = 背景・PBR、bit1 = キャラ・ライブトゥーン）。
        // キャラ専用のトゥーン用メインライト / 背景専用のステージライトを分けられる（学マスのキャラ / 背景のライト分離）。
        if ((LightChannelMaskCommon(LightIesProfiles[lightIndex].w) & (IsLiveToonClass(g_LiveToonClass) ? 2u : 1u)) == 0u)
        {
            continue;
        }
#ifdef MEGALIGHTS_GRID
        // LightFlags.x == 2 : 不透明面はグリッドが受け持つ（グリッドが有効なフレームだけ二重評価を避ける）
        if (gridActive && LightFlags[lightIndex].x > 1.5f)
        {
            continue;
        }
#endif

        const bool isDecalLight = LightFlags[lightIndex].w >= 0.5f;
        if (isDecalLight && !monitorSampled)
        {
            uint lightingWidth;
            uint lightingHeight;
            BaseColorTexture.GetDimensions(lightingWidth, lightingHeight);
            const float2 monitorUv = pixelPosition / float2(max(lightingWidth, 1u), max(lightingHeight, 1u));
            monitorColor = MonitorTexture.SampleLevel(TextureSampler, monitorUv, 0).rgb;
            monitorSampled = true;
        }

        AccumulateSurfaceLight((int)lightIndex, LightDirections[lightIndex], LightPositionTypes[lightIndex],
                               LightExtras[lightIndex], LightColors[lightIndex], isDecalLight,
                               false, 1.0f, -1.0f, worldPos, worldPosDx, worldPosDy, normal, pixelPosition,
                               shadowFilterRadius, evaluatePbr, viewDir, albedo, materialData, shadowSoftness,
                               monitorColor, LightIesProfiles[lightIndex], pbrPrecomputed, accumulateLegacyAggregate,
                               acc);
    }

    uint gridLightCount = 0u;
#ifdef MEGALIGHTS_GRID
    [branch] if (gridActive)
    {
        const uint2 cell = MegaLightCells[g_MLCellIndex];
        gridLightCount = cell.y;
#ifndef MEGALIGHTS_FORWARD
        [branch] if (evaluatePbr && MLDenoisedActive())
        {
            // MegaLights M3：ML6 の結果（デモジュレート済み）をデノイズしたものに、材質の反射率を掛け戻す
            const uint2 denoisePixel = min(uint2(pixelPosition), MLScreen.xy - 1u);
            const float4 denoised = MegaLightDenoised[denoisePixel.y * MLScreen.x + denoisePixel.x];
            acc.PbrDirect += max(denoised.rgb, 0.0f) * MLRemodulation(pbrPrecomputed);
        }
        else if (evaluatePbr && MLStochasticActive())
        {
            // MegaLights M2（ML6）：ML3 で選んだ N 個のサンプルだけを 1/(N·p) の重みで評価する（不偏推定）
            float unusedHitDistance = 0.0f;
            MLAccumulateStochasticSamples(worldPos, worldPosDx, worldPosDy, normal, pixelPosition, shadowFilterRadius,
                                          viewDir, albedo, materialData, shadowSoftness, monitorColor, pbrPrecomputed,
                                          accumulateLegacyAggregate, acc, unusedHitDistance, false);
        }
        else
#endif
        {
            // MegaLights M1：このピクセルのセル（16px タイル × 奥行きスライス）に入っているローカルライトを全評価
            // （M7 の Forward / 半透明もここ。Forward に影響しないライトは飛ばす）
#ifdef MEGALIGHTS_FORWARD
            const bool reference = false;
#else
            const bool reference = evaluatePbr && MLReferenceActive();
#endif
            [loop] for (uint gridIteration = 0u; gridIteration < cell.y; ++gridIteration)
            {
                const MegaLightData gridLight = MegaLightBuffer[MegaLightIndices[cell.x + gridIteration]];
#ifdef MEGALIGHTS_FORWARD
                if (!MLLightAffectsForward(gridLight))
                {
                    continue;
                }
                const float visibility = -1.0f;
#else
                const float visibility =
                    reference ? MLReferenceVisibility(gridLight, worldPos, normal, uint2(pixelPosition), gridIteration)
                              : -1.0f;
#endif
                AccumulateSurfaceLight(-1, gridLight.DirectionRange, gridLight.PositionType, gridLight.Extra,
                                       gridLight.Color, false, MLLightCastsShadow(gridLight), 1.0f, visibility,
                                       worldPos, worldPosDx, worldPosDy, normal, pixelPosition, shadowFilterRadius,
                                       evaluatePbr, viewDir, albedo, materialData, shadowSoftness, monitorColor,
                                       gridLight.IesProfile, pbrPrecomputed, accumulateLegacyAggregate, acc);
            }
        }
    }
#endif
    pbrDirectLight = acc.PbrDirect;
    const float3 dirSum = acc.DirSum;
    const float3 colorSum = acc.ColorSum;
    const float weightSum = acc.WeightSum;
    const float maxAttenuation = acc.MaxAttenuation;
    const float volumeSum = acc.VolumeSum;
    const float rangeSum = acc.RangeSum;
    const float shadowSum = acc.ShadowSum;

    if (count <= 0 && gridLightCount == 0u)
    {
        float legacyVolume = 0.0f;
        ResolveLightCommon(worldPos, lightDir, attenuation, legacyVolume);
        lightColor = max(LightColor.rgb, float3(0.0f, 0.0f, 0.0f)) * max(LightColor.a, 0.0f) * attenuation;
        lightColor = ApplySurfaceAtmosphereReceiver(acc.Atmosphere, lightDir, lightColor, legacyVolume);
        if (evaluatePbr)
        {
            pbrDirectLight = EvaluatePbrDirectLightPrecomputed(normal, viewDir, lightDir, lightColor, pbrPrecomputed);
        }
        if (IsLiveToonClass(g_LiveToonClass))
        {
            pbrDirectLight = EvaluateLiveToonLightStyled(
                albedo, normal, viewDir, lightDir, lightColor, float3(1.0f, 1.0f, 1.0f), LightPositionType.w,
                g_LiveToonClass, materialData.g, g_LiveToonShadow.x, shadowSoftness, g_LiveToonShadow.y);
        }
        volumeScatter = legacyVolume * max(LightColor.a, 0.0f);
        rangeBlend = saturate((max(LightDirection.w, 1.0f) - 1.0f) / 7.0f);
        return pbrPrecomputed.PrimaryDfgSource;
    }

    if (!accumulateLegacyAggregate)
    {
        return pbrPrecomputed.PrimaryDfgSource;
    }

    if (weightSum <= 0.000001f)
    {
        lightColor = float3(0.0f, 0.0f, 0.0f);
        attenuation = 0.0f;
        volumeScatter = 0.0f;
        rangeBlend = 0.0f;
        aggregateShadowVisibility = 1.0f;
        return pbrPrecomputed.PrimaryDfgSource;
    }

    lightDir = SafeNormalizeCommon(dirSum, SafeNormalizeCommon(LightDirection.xyz, float3(0.0f, 1.0f, 0.0f)));
    lightColor = colorSum + AtmosphereAmbientCommon(worldPos, lightDir);
    attenuation = saturate(maxAttenuation);
    volumeScatter = volumeSum;
    rangeBlend = saturate(rangeSum / weightSum);
    aggregateShadowVisibility = saturate(shadowSum / weightSum);
    return pbrPrecomputed.PrimaryDfgSource;
}

float VirtualMoonSurfaceVisibility(float3 worldPosition, float3 normal, float3 direction)
{
#ifdef SHADER_RAYTRACING
    if (SceneRayFlags.y > .5f && SceneRayFlags.z > .5f)
    {
        return TraceSceneShadow(worldPosition + g_PomShadowOffset, normal, direction, SceneRayParameters.x);
    }
#endif
    // 仮想の月には設定済みのシャドウマップがない。有効な可視性の提供元が
    // なければ、遮蔽のない面光源としては扱わず、空の円盤のままにする。
    return 0;
}

float3 BlendLocalReflection(float3 fallback, float3 position, float3 direction, float roughness, bool hasDxr,
                            float probeScale)
{
    float bestWeight = 0.0f;
    int bestProbe = -1;
    [loop] for (int i = 0; i < 8; ++i)
    {
        const float4 center = ReflectionProbeCenters[i];
        if (center.w <= 0.0f)
        {
            break;
        }
        const float4 settings = ReflectionProbeSettings[i];
        const float boundary = center.w - distance(position, center.xyz);
        float weight = smoothstep(0.0f, max(settings.z, 0.001f), boundary);
        if (hasDxr)
        {
            weight *= smoothstep(settings.w, settings.w + 0.15f, roughness);
        }
        if (weight > bestWeight)
        {
            bestWeight = weight;
            bestProbe = i;
        }
    }
    [branch] if (bestProbe < 0)
    {
        return fallback;
    }
    const float4 center = ReflectionProbeCenters[bestProbe];
    const float4 settings = ReflectionProbeSettings[bestProbe];
    const float3 offset = position - center.xyz;
    const float projection = dot(offset, direction);
    const float exitDistance = -projection + sqrt(max(projection * projection + center.w * center.w -
                                                       dot(offset, offset), 0.0f));
    const float3 corrected = normalize(offset + direction * exitDistance);
    const float pi = 3.14159265359f;
    const float2 uv = float2(frac(atan2(corrected.z, corrected.x) / (2.0f * pi) + 0.5f),
                             acos(clamp(corrected.y, -1.0f, 1.0f)) / pi);
    const uint textureIndex = NonUniformResourceIndex((uint)settings.x);
    uint width, height, mipCount;
    MegaLightTextures[textureIndex].GetDimensions(0, width, height, mipCount);
    const float3 radiance = MegaLightTextures[textureIndex].SampleLevel(
        TextureSampler, uv, roughness * max((float)mipCount - 1.0f, 0.0f)).rgb;
    return lerp(fallback, radiance * settings.y * probeScale, bestWeight);
}

float3 EvaluateSurfaceEnvironment(SurfaceData surface, float3 viewDir, float3 worldPosition, float2 screenUv,
                                  float shadowSoftness, float3 pbrDirectLight, bool opaqueReceiver = true,
                                  bool hasSurfaceReflection = false, float3 surfaceReflection = float3(0, 0, 0),
                                  bool hasPrimaryDfg = false, float2 primaryDfgSource = float2(0, 0))
{
    const float PI = 3.14159265359f;
    float3 N = surface.NormalWS;
    float3 V = viewDir;
    float NdotV = saturate(dot(N, V));
    float metallic = saturate(surface.Metallic);
    float roughness = clamp(surface.Roughness, 0.04f, 1.0f);
    float specularF0 = saturate(surface.F0);
    float3 albedo = surface.BaseColor;
    float3 F0 = lerp(float3(specularF0, specularF0, specularF0), albedo, metallic);

    const uint model = g_ShadingModel.Model;
    const float modelStrength = g_ShadingModel.Strength;
    F0 = ThinFilmEffectiveF0(F0, NdotV, model, modelStrength);
    const float maxMip = 8.0f;

    float3 R = normalize(reflect(-V, N));
    bool hasDxrReflection = false;
    bool useEnvSpecularMap = true;
#ifdef SHADER_RAYTRACING
    // 画面空間の反射と GI は不透明面の位置・法線で生成される。手前の水面には使わない。
    hasDxrReflection = hasSurfaceReflection || (opaqueReceiver && RaytracingFlags.w > 0.5f);
    useEnvSpecularMap = !hasDxrReflection && (!opaqueReceiver || SceneRayFlags.x <= 0.5f);
#endif
    const bool needsCoatEnvironment = (model == kShadingClearCoat && modelStrength > 0.0f && !hasDxrReflection);

    float2 reflectionUV = float2(0.0f, 0.0f);
    if (useEnvSpecularMap || needsCoatEnvironment)
    {
        reflectionUV.x = frac(atan2(R.z, R.x) / (2.0f * PI) + 0.5f);
        reflectionUV.y = acos(clamp(R.y, -1.0f, 1.0f)) / PI;
    }

    float3 envSpecular = float3(0.0f, 0.0f, 0.0f);
    if (useEnvSpecularMap)
    {
        envSpecular = EnvironmentTexture.SampleLevel(TextureSampler, reflectionUV, roughness * maxMip).rgb;
    }
#ifdef SHADER_RAYTRACING
    else if (hasSurfaceReflection)
    {
        envSpecular = surfaceReflection;
    }
    else if (hasDxrReflection)
    {
        envSpecular = RaytracedReflections.SampleLevel(TextureSampler, screenUv, 0).rgb;
    }
#endif
    // The opaque DXR buffer already contains lit hits and time-dependent sky misses.
    // Scale only its static environment inputs (the probe, diffuse and sheen).
    const float environmentScale = SkyParameters.x > 0.5f ? lerp(0.025f, 1.0f, SkyParameters.y) : 1.0f;
    const bool useTracedScene = hasDxrReflection && !hasSurfaceReflection;
    const float staticIblScale = useTracedScene ? environmentScale : 1.0f;
    if (!hasSurfaceReflection)
        envSpecular = BlendLocalReflection(envSpecular, worldPosition, R, roughness, hasDxrReflection, staticIblScale);

    // DXR GI 有効時は拡散環境光が 0 で置き換わるため、シェーン以外では環境マップの放射照度サンプルと三角関数を省略する。
    const bool suppressAmbientDiffuse = opaqueReceiver && HdrFlags.w > 1.5f && Flags.w > 0.0f;
    const bool needsIrradiance = !suppressAmbientDiffuse || (model == kShadingSheen && modelStrength > 0.0f);
    float3 irradiance = float3(0.0f, 0.0f, 0.0f);
    if (needsIrradiance)
    {
        float2 normalUV;
        normalUV.x = frac(atan2(N.z, N.x) / (2.0f * PI) + 0.5f);
        normalUV.y = acos(clamp(N.y, -1.0f, 1.0f)) / PI;
        irradiance = EnvironmentTexture.SampleLevel(TextureSampler, normalUV, maxMip).rgb * staticIblScale;
    }

    float oneMinusNdotV = 1.0f - NdotV;
    float oneMinusNdotV2 = oneMinusNdotV * oneMinusNdotV;
    float oneMinusNdotV5 = oneMinusNdotV2 * oneMinusNdotV2 * oneMinusNdotV;

    float3 roughnessF0Max = max(float3(1.0f - roughness, 1.0f - roughness, 1.0f - roughness), F0);

    float3 F_IBL = F0 + (roughnessF0Max - F0) * oneMinusNdotV5;
    float3 specularWeight = F_IBL;
    float3 ambientKD = 1.0f - F_IBL;
    if (QualityEnergyCompensation())
    {
        // 分割和 DFG と多重散乱（Fdez-Aguera 2019）：粗い面で多重散乱光の
        // エネルギーを失わず、拡散光には残りのエネルギーを正確に割り当てる。
        float2 dfg = hasPrimaryDfg ? DecodePrimaryDfg(primaryDfgSource) : SampleDfg(NdotV, roughness);
        float3 FssEss = F0 * dfg.x + dfg.y;
        float Ess = dfg.x + dfg.y;
        float Ems = 1.0f - Ess;
        float3 Favg = F0 + (1.0f - F0) / 21.0f;
        float3 Fms = FssEss * Favg / max(1.0f - Ems * Favg, 0.0001f);
        specularWeight = FssEss + Fms * Ems;
        ambientKD = 1.0f - specularWeight;
    }
    ambientKD *= 1.0f - metallic;

    float3 ambientDiffuse = float3(0.0f, 0.0f, 0.0f);
    if (!suppressAmbientDiffuse)
    {
        ambientDiffuse = ambientKD * albedo * irradiance / (0.5f * PI);
    }
    // 鏡面反射のオクルージョン（Lagarde & de Rousiers 2014）：AO を一様に適用せず、
    // マテリアルの AO、粗さ、視線角から反射ローブの遮蔽を求める。
    // 粗い面では AO に収束し、滑らかな面の浅い視線角では反射を保つ。
    float materialAo = saturate(surface.AO);
    // 同じ遮蔽物を複数の AO が検出しても重ね掛けしない。直接光は光源ごとの可視性で遮蔽済み。
    // Traced diffuse GI replaces ambientDiffuse. A traced reflection also bypasses specular AO.
    // With both, neither ambient lobe consumes screen AO, including coat and sheen.
    if (opaqueReceiver && Flags.w > 0.0f && !(suppressAmbientDiffuse && hasDxrReflection))
    {
        if (HdrFlags.z > 0.5f)
            materialAo = min(materialAo, saturate(VisibilityBitmaskAO.SampleLevel(TextureSampler, screenUv, 0).r));
        if (RaytracingFlags.x > 0.5f && RaytracingFlags.y > 0.5f)
            materialAo = min(materialAo, saturate(RaytracedVisibility.SampleLevel(TextureSampler, screenUv, 0).g));
    }
    float specularOcclusion = 1.0f;
    [branch] if (!hasDxrReflection)
    {
        specularOcclusion =
            saturate(pow(max(NdotV + materialAo, 0.0f), exp2(-16.0f * roughness - 1.0f)) - 1.0f + materialAo);
    }
    float3 ambientSpecular = envSpecular * specularWeight;
    if (model == kShadingClearCoat && modelStrength > 0.0f)
    {
        float coatF = (0.04f + 0.96f * oneMinusNdotV5) * modelStrength;
        float3 coatEnvironment = envSpecular;
        if (needsCoatEnvironment)
        {
            coatEnvironment = EnvironmentTexture.SampleLevel(TextureSampler, reflectionUV, 0.06f * maxMip).rgb;
        }
        ambientDiffuse *= 1.0f - coatF;
        ambientSpecular = ambientSpecular * (1.0f - coatF) + coatEnvironment * coatF;
    }
    else if (model == kShadingSheen && modelStrength > 0.0f)
    {
        // Charlie のシーン反射ローブの方向アルベドを近似する。
        float sheenAlbedo = lerp(0.12f, 0.35f, roughness) * (1.0f - NdotV * 0.5f);
        ambientSpecular += irradiance * lerp(1.0f, albedo, 0.5f) * sheenAlbedo * modelStrength;
    }

    // 反射レイは既に遮蔽を評価している。環境マップにのみ鏡面 AO を適用する。
    float3 ambient = ambientDiffuse * materialAo + ambientSpecular * specularOcclusion;

    if (!useTracedScene)
    {
        ambient *= environmentScale;
    }
    // 昼間など月の放射照度が 0 のときは、月の方向や大気透過・雲レイマーチを一切評価しない。
    float3 rawMoonIrradiance = 0.0f;
#ifdef SHADER_RAYTRACING
    // With no TLAS-backed moon visibility source, the moon is a sky disc only.
    [branch] if (SceneRayFlags.y > .5f && SceneRayFlags.z > .5f)
    {
        rawMoonIrradiance = VirtualMoonIrradiance();
    }
#endif
    [branch] if (any(rawMoonIrradiance > 1e-6f))
    {
        float3 moonDirection = VirtualMoonDirection();
        float3 moonRadiance = rawMoonIrradiance * CelestialAtmosphereTransmission(worldPosition.y, moonDirection);
        [branch] if (any(moonRadiance > 1e-6f))
        {
            if (CloudTrace.z > 0.5 && CloudTrace.w > 0.5)
            {
                moonRadiance *= CloudSurfaceTransmittance(worldPosition, moonDirection);
            }
            moonRadiance *= VirtualMoonSurfaceVisibility(worldPosition, N, moonDirection);
            pbrDirectLight +=
                EvaluatePbrDirectLight(N, V, moonDirection, moonRadiance, albedo,
                                       float3(surface.Metallic, surface.Roughness, surface.F0), shadowSoftness);
        }
    }
    if (opaqueReceiver && Flags.w > 0.0f && HdrFlags.w > 0.5f)
    {
        const float3 indirect = DeinterleavedSSGI.SampleLevel(TextureSampler, screenUv, 0).rgb;
        // GI の可視性はトレース済み。拡散ローブにだけ入射光を加える。
        // DXR は放射照度、SSGI は周辺の放射輝度の加重平均を返す。
        ambient += indirect * ambientKD * albedo * (suppressAmbientDiffuse ? 1.0f / PI : 1.0f);
    }
    return pbrDirectLight + ambient + surface.Emissive;
}

float3 ApplySurfaceScreenEffectsWithAtmosphere(float3 color, float3 emissive, float2 screenUv, float3 diffuseReflectance,
                                               float4 atmosphereMedia, bool preserveEyeColor = false)
{
    // 独立したプレビューやフォワード専用のシーンには、画面空間の照明履歴がない。
    if (Flags.w <= 0.0f)
    {
        return color + emissive;
    }
    if (preserveEyeColor)
    {
        return (color + emissive) * saturate(atmosphereMedia.a) + atmosphereMedia.rgb;
    }
    float ambientVisibility = 1.0f;
    if (HdrFlags.z > 0.5f)
    {
        ambientVisibility = VisibilityBitmaskAO.SampleLevel(TextureSampler, screenUv, 0);
    }

    float3 screenIndirect = 0.0f;
    if (HdrFlags.w > 0.5f)
    {
        screenIndirect = DeinterleavedSSGI.SampleLevel(TextureSampler, screenUv, 0).rgb;
    }
    color *= lerp(0.38f, 1.0f, ambientVisibility);
    float rayAmbientFactor = 1.0f;
    if (RaytracingFlags.x > 0.5f && RaytracingFlags.y > 0.5f)
    {
        float rayAmbient = RaytracedVisibility.SampleLevel(TextureSampler, screenUv, 0).g;
        rayAmbientFactor = lerp(0.45f, 1.0f, rayAmbient);
    }
    if (HdrFlags.w > 1.5f)
    {
        // レイトレーシング GI は、各反射レイがシーンで遮蔽されるため、独自の可視性を持つ。
        // さらに AO を適用すると、反射光を受けるはずの場所が暗くなっていた。
        // 例えば、照らされた床の上に置かれた物体の下面が該当する。
        color *= rayAmbientFactor;
        color += screenIndirect * max(diffuseReflectance, 0) / 3.14159265f;
    }
    else
    {
        color += screenIndirect * saturate(color + 0.18f);
        color *= rayAmbientFactor;
    }

    color += emissive;
    color = color * saturate(atmosphereMedia.a) + atmosphereMedia.rgb;
    return color;
}

float3 ApplySurfaceScreenEffects(float3 color, float3 emissive, float2 screenUv, float3 diffuseReflectance,
                                 bool preserveEyeColor = false)
{
    if (Flags.w <= 0.0f)
    {
        return color + emissive;
    }
    float4 atmosphereMedia = AtmosphereTexture.SampleLevel(TextureSampler, screenUv, 0);
    return ApplySurfaceScreenEffectsWithAtmosphere(color, emissive, screenUv, diffuseReflectance, atmosphereMedia,
                                                   preserveEyeColor);
}
#endif





