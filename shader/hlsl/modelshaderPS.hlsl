#define SHADER_3D
#define SHADER_FORWARD_LIGHTING
#define SHADER_MATERIAL_OPTICS_PREVIEW
#define POM_PIXEL_DEPTH_OUTPUT
// DXR の影レイで Masked / 半透明のキャスターをマテリアルどおりに評価する（表はルート引数 36 のガラス表）
#define RP_RAY_SHADOW_MATERIALS 1
#include "common.hlsl"

Texture2D g_Texture : register(t0);
Texture2D g_NormalTexture : register(t2);
Texture2D<float4> SceneColorTexture : register(t3);
Texture2D<float4> EnvironmentTexture : register(t6);
SamplerState g_SamplerState : register(s0);

float IsMaterialClassForward(float value, float target)
{
    return abs(value - target) < 0.5f;
}

float3 SampleEnvironmentLatLong(float3 dir, float roughness)
{
    const float PI = 3.14159265358979323846f;
    dir = SafeNormalizeCommon(dir, float3(0.0f, 1.0f, 0.0f));
    float2 uv = float2(frac(atan2(dir.z, dir.x) / (2.0f * PI) + 0.5f), acos(clamp(dir.y, -1.0f, 1.0f)) / PI);
    return EnvironmentTexture.SampleLevel(g_SamplerState, uv, roughness * 8.0f).rgb;
}

#include "MaterialSurface.hlsli"
#include "SkyAtmosphere.hlsli"
#include "CloudMedium.hlsli"

Texture2D<float4> ForwardBaseColor : register(t26);
Texture2D<float> DepthTexture : register(t27);
Texture2D<float4> MonitorTexture : register(t12);
Texture2D<float2> RaytracedVisibility : register(t16);
Texture2D<float4> RaytracedReflections : register(t17);
Texture2D<float> VisibilityBitmaskAO : register(t13);
Texture2D<float4> DeinterleavedSSGI : register(t14);
Texture2D<float4> AtmosphereTexture : register(t28);
SamplerState LightingSampler : register(s4);
#define BaseColorTexture ForwardBaseColor
#define ShadowMapTexture g_ShadowMap
#define ShadowSampler g_ShadowSampler
#define TextureSampler LightingSampler
// MegaLights M7：Forward / 半透明もクラスターライトグリッドで評価（ルート引数 34：t44〜t46 +
// b10、35：ライトのテクスチャ）
#define MEGALIGHTS_GRID 1
#define MEGALIGHTS_FORWARD 1
#define MEGALIGHTS_LIGHT_TEXTURES 1
#define MEGALIGHTS_CB_REGISTER b10
#include "MegaLightsCommon.hlsli"
StructuredBuffer<MegaLightData> MegaLightBuffer : register(t44);
StructuredBuffer<uint2> MegaLightCells : register(t45);
StructuredBuffer<uint> MegaLightIndices : register(t46);
static uint g_MLCellIndex = ML_INVALID_CELL;
#include "ShadowTransmissionLayout.hlsli"
#include "SurfaceLighting.hlsli"
#include "PhysicalGlass.hlsli"

float SampleForwardDeferredShadowMap(float3 worldPos, float3 normal, float3 lightDir)
{
    float3 directLight;
    float3 aggregateDirection;
    float3 aggregateColor;
    float attenuation;
    float volume;
    float rangeBlend;
    float visibility;
    g_MLCellIndex = MLCellIndexFromWorld(worldPos);
    ResolveSurfaceLightAggregateShadowed(
        worldPos, ddx(worldPos), ddy(worldPos), normal, WorldToScreenUV(worldPos).xy * ViewportSize,
        clamp((int)round(VirtualShadowGlobal.z), 0, 3), false, normal, 0.0f, 0.0f, 0.0f, directLight,
        aggregateDirection, aggregateColor, attenuation, volume, rangeBlend, visibility);
    return visibility;
}

// ---------------------------------------------------------------------------------------------
// 屈折（RenderQuality: RaytracedRefraction）。屈折レイをシーンの
// TLAS に対して追跡し（インライン RayQuery）、透明物体の奥の面を求める。その色は、
// 投影したヒット位置の不透明シーンのコピー（t3）から取得する。DXR がない場合、ヒット距離を
// 不透明深度バッファーから推定する。
// ---------------------------------------------------------------------------------------------
float3 ReconstructForwardWorld(float2 uv, float depth)
{
    float4 world = mul(float4(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f, depth, 1.0f), PPInvViewProjection);
    float safeW = world.w;
    if (!(abs(world.w) > 1e-6f))
    {
        safeW = 1e-6f;
        if (world.w < 0)
        {
            safeW = -1e-6f;
        }
    }
    return world.xyz / safeW;
}

// 深度で検証する画面空間のフォールバック。不透明シーンのコピーは、
// 隠れた面、画面外の面、追加の透明レイヤーを表現できない。
float3 SampleGlassBackground(float2 uv, float roughness)
{
    uint sceneWidth, sceneHeight;
    SceneColorTexture.GetDimensions(sceneWidth, sceneHeight);
    float2 texel = 1.0f / float2(max(sceneWidth, 1u), max(sceneHeight, 1u));
    float2 radius = texel * (saturate(roughness) * saturate(roughness) * 24.0f);
    float2 lo = texel * 0.5f;
    float2 hi = 1.0f - lo;
    const float3 center = SceneColorTexture.SampleLevel(g_SamplerState, clamp(uv, lo, hi), 0).rgb;
    [branch] if (roughness <= 0.0f)
    {
        return center;
    }
    float3 c = center * 0.5f;
    c += SceneColorTexture.SampleLevel(g_SamplerState, clamp(uv + float2(radius.x, 0), lo, hi), 0).rgb * 0.125f;
    c += SceneColorTexture.SampleLevel(g_SamplerState, clamp(uv - float2(radius.x, 0), lo, hi), 0).rgb * 0.125f;
    c += SceneColorTexture.SampleLevel(g_SamplerState, clamp(uv + float2(0, radius.y), lo, hi), 0).rgb * 0.125f;
    c += SceneColorTexture.SampleLevel(g_SamplerState, clamp(uv - float2(0, radius.y), lo, hi), 0).rgb * 0.125f;
    return c;
}

// シーンに描画済みの可視の空や背景は、IBL の照明項ではない。
// このレイが背景深度へ投影される場合だけ再利用する。
// 画面外でヒットしなかった場合は黒を保ち、環境マップで代用しない。
float3 SampleGlassVisibleBackgroundAt(float2 uv, uint2 colorSize, uint2 depthSize, bool gatherable)
{
    if (any(uv <= 0) || any(uv >= 1))
    {
        return 0.0f;
    }
    const uint width = colorSize.x, height = colorSize.y, depthWidth = depthSize.x, depthHeight = depthSize.y;
    float2 extent = float2(max(width, 1u), max(height, 1u));
    float2 pixel = uv * extent - 0.5f;
    int2 base = (int2)floor(pixel);
    float2 fraction = frac(pixel);
    [branch] if (!gatherable)
    {
        float3 sum = 0;
        float weightSum = 0;
        [unroll] for (uint y = 0; y < 2; ++y)
        {
            [unroll] for (uint x = 0; x < 2; ++x)
            {
                int2 p = clamp(base + int2(x, y), int2(0, 0), int2(width, height) - 1);
                float2 tapUv = (float2(p) + 0.5f) / extent;
                int2 dp =
                    clamp((int2)(tapUv * float2(depthWidth, depthHeight)), int2(0, 0), int2(depthWidth, depthHeight) - 1);
                float depth = DepthTexture.Load(int3(dp, 0));
                float weight = (x == 0 ? 1 - fraction.x : fraction.x) * (y == 0 ? 1 - fraction.y : fraction.y);
                if (depth <= 0.0f)
                {
                    sum += SceneColorTexture.Load(int3(p, 0)).rgb * weight;
                    weightSum += weight;
                }
            }
        }
        return weightSum > 1e-5f ? sum / weightSum : 0.0f;
    }
    const int2 colorLast = int2(width, height) - 1;
    const int2 depthLast = int2(depthWidth, depthHeight) - 1;
    const int2 p0 = clamp(base, int2(0, 0), colorLast);
    const int2 p1 = clamp(base + 1, int2(0, 0), colorLast);
    int2 d0 = p0, d1 = p1;
    [branch] if (width != depthWidth || height != depthHeight)
    {
        // Axes are separable; preserve the legacy center->UV->integer transformation.
        d0 = clamp((int2)(((float2(p0) + 0.5f) / extent) * float2(depthWidth, depthHeight)), int2(0, 0), depthLast);
        d1 = clamp((int2)(((float2(p1) + 0.5f) / extent) * float2(depthWidth, depthHeight)), int2(0, 0), depthLast);
    }
    float4 depths;
    [branch] if (all(depthLast >= 1) && all(d1 - d0 <= 1))
    {
        // Gather at the center of this exact texel quad, not uv: sampler-coordinate
        // quantization could otherwise select a neighboring footprint at texel boundaries.
        const int2 anchor = min(d0, depthLast - 1);
        depths = DepthTexture.GatherRed(LightingSampler, (float2(anchor) + 1.0f) / float2(depthWidth, depthHeight)).wzxy;
        if (d0.x == d1.x)
            depths = anchor.x == d0.x ? depths.xxzz : depths.yyww;
        if (d0.y == d1.y)
            depths = anchor.y == d0.y ? depths.xyxy : depths.zwzw;
    }
    else
    {
        // The depth footprint can span more than one texel when color is smaller.
        // Very narrow or widely spaced footprints use the four original Load coordinates.
        [unroll] for (uint k = 0; k < 4; ++k)
        {
            int2 dp = int2((k & 1u) == 0 ? d0.x : d1.x, k < 2u ? d0.y : d1.y);
            depths[k] = DepthTexture.Load(int3(dp, 0));
        }
    }
    if (all(depths > 0.0f))
        return 0.0f;
    float3 sum = 0;
    float weightSum = 0;
    [unroll] for (uint y = 0; y < 2; ++y)
    {
        [unroll] for (uint x = 0; x < 2; ++x)
        {
            int2 p = int2(x == 0 ? p0.x : p1.x, y == 0 ? p0.y : p1.y);
            float depth = depths[y * 2 + x];
            float weight = (x == 0 ? 1 - fraction.x : fraction.x) * (y == 0 ? 1 - fraction.y : fraction.y);
            if (depth <= 0.0f)
            {
                sum += SceneColorTexture.Load(int3(p, 0)).rgb * weight;
                weightSum += weight;
            }
        }
    }
    return weightSum > 1e-5f ? sum / weightSum : 0.0f;
}

// 透過ラフネスで背景（空）もぼかす。半径は SampleGlassBackground と同じ（roughness² × 24 px）。
float3 FilterGlassVisibleBackground(float2 uv, float roughness, uint2 colorSize, uint2 depthSize, bool gatherable)
{
    float3 c = SampleGlassVisibleBackgroundAt(uv, colorSize, depthSize, gatherable);
    [branch] if (roughness > 0.01f)
    {
        float2 radius = saturate(roughness) * saturate(roughness) * 24.0f / float2(max(colorSize, 1u));
        c = c * 0.5f + (SampleGlassVisibleBackgroundAt(uv + float2(radius.x, 0), colorSize, depthSize, gatherable) +
                        SampleGlassVisibleBackgroundAt(uv - float2(radius.x, 0), colorSize, depthSize, gatherable) +
                        SampleGlassVisibleBackgroundAt(uv + float2(0, radius.y), colorSize, depthSize, gatherable) +
                        SampleGlassVisibleBackgroundAt(uv - float2(0, radius.y), colorSize, depthSize, gatherable)) * 0.125f;
    }
    return c;
}

float3 SampleGlassVisibleBackground(float3 origin, float3 direction, float roughness)
{
    float2 uv;
    if (!ProjectWorldToScreenCommon(origin + direction * 2000.0f, uv) || any(uv <= 0) || any(uv >= 1))
    {
        return 0.0f;
    }
    uint width, height, depthWidth, depthHeight;
    SceneColorTexture.GetDimensions(width, height);
    DepthTexture.GetDimensions(depthWidth, depthHeight);
    const uint2 colorSize = uint2(width, height), depthSize = uint2(depthWidth, depthHeight);
    // The decision is uniform. Leave super-resolved depth on the original four-load filter
    // for the entire rough footprint; avoid a repeated per-tap/per-pixel eligibility check.
    [branch] if (any(depthSize > colorSize) || any(depthSize < 2u))
        return FilterGlassVisibleBackground(uv, roughness, colorSize, depthSize, false);
    return FilterGlassVisibleBackground(uv, roughness, colorSize, depthSize, true);
}

bool ProjectRefractionStep(float4 projected, out float3 uvDepth)
{
    uvDepth = projected.xyz / max(projected.w, 1e-6f);
    uvDepth.xy = uvDepth.xy * float2(0.5f, -0.5f) + 0.5f;
    return projected.w > 1e-6f && uvDepth.z >= 0 && uvDepth.z <= 1 &&
           all(uvDepth.xy > 0) && all(uvDepth.xy < 1);
}

float3 ComputeRefraction(SurfaceData surface, float3 position, float3 normal, float3 viewDir, float2 screenUv,
                         out float pathLength)
{
    float3 N = dot(normal, viewDir) >= 0.0f ? normal : -normal;
    float eta = 1.0f / max(surface.IOR, 1.0f);
    float3 incident = -viewDir;
    float3 entering = refract(incident, N, eta);
    if (dot(entering, entering) < 1e-8f)
    {
        pathLength = 0;
        return 0.0f;
    }
    entering = normalize(entering);
    float thickness = max(surface.Thickness, 0.0f);
    pathLength = thickness / max(abs(dot(entering, N)), 1e-4f);
    // 2 番目の界面は最初の界面と平行。両方の界面で屈折すると、
    // 横方向の変位を残して入射方向へ戻る。
    float3 exitPosition = position + entering * pathLength;
    float3 exitDirection = refract(entering, N, max(surface.IOR, 1.0f));
    exitDirection = SafeNormalizeCommon(exitDirection, incident);
    float roughness = saturate(Transparent0.z);
#ifdef SHADER_RAYTRACING
    if (QualityFlags.w > 0.5f && SceneRayFlags.z > 0.5f)
    {
        RayDesc ray;
        ray.Origin = exitPosition + exitDirection * 0.001f;
        ray.Direction = exitDirection;
        ray.TMin = 0.001f;
        ray.TMax = 200.0f;
        RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> query;
        query.TraceRayInline(LightingScene, RAY_FLAG_NONE, 0x03, ray);
        while (query.Proceed())
        {
        }
        if (query.CommittedStatus() != COMMITTED_NOTHING)
        {
            float3 hit = ray.Origin + exitDirection * query.CommittedRayT();
            float2 uv;
            if (ProjectWorldToScreenCommon(hit, uv) && all(uv > 0) && all(uv < 1))
            {
                float d = DepthTexture.SampleLevel(g_SamplerState, uv, 0);
                float3 visible = ReconstructForwardWorld(uv, d);
                if (d > 0.0f && length(visible - hit) < max(0.05f, length(hit - SurfaceCameraOriginCommon(hit, CameraPos)) * 0.01f))
                {
                    return SampleGlassBackground(uv, roughness);
                }
            }
        }
    }
#endif
    // Project the ray once. Reverse Z orders points along the same camera
    // ray, so only the final hit needs a world-space thickness check.
    float4 clipStart = mul(float4(exitPosition, 1), PPViewProjection);
    float4 clipDelta = mul(float4(exitDirection, 0), PPViewProjection);
    float previous = 0.0f;
    [loop] for (uint step = 0; step < 32; ++step)
    {
        float distance = 0.025f * (exp2((step + 1) * 0.40f) - 1.0f);
        float3 samplePoint;
        if (!ProjectRefractionStep(clipStart + clipDelta * distance, samplePoint))
        {
            break;
        }
        float depth = DepthTexture.SampleLevel(g_SamplerState, samplePoint.xy, 0);
        if (depth > 0.0f)
        {
            if (samplePoint.z <= depth)
            {
                float low = previous;
                float high = distance;
                [unroll] for (uint j = 0; j < 5; ++j)
                {
                    float mid = (low + high) * 0.5f;
                    float3 probe;
                    if (!ProjectRefractionStep(clipStart + clipDelta * mid, probe))
                    {
                        high = mid;
                        continue;
                    }
                    float qd = DepthTexture.SampleLevel(g_SamplerState, probe.xy, 0);
                    if (qd > 0.0f && probe.z <= qd)
                    {
                        high = mid;
                    }
                    else
                    {
                        low = mid;
                    }
                }
                float3 hit = exitPosition + exitDirection * high;
                float2 huv;
                if (ProjectWorldToScreenCommon(hit, huv) && all(huv > 0) && all(huv < 1))
                {
                    float hd = DepthTexture.SampleLevel(g_SamplerState, huv, 0);
                    float3 hw = ReconstructForwardWorld(huv, hd);
                    if (hd > 0.0f && length(hw - hit) < max(0.1f, length(hit - SurfaceCameraOriginCommon(hit, CameraPos)) * 0.02f))
                    {
                        return SampleGlassBackground(huv, roughness);
                    }
                }
                break;
            }
        }
        previous = distance;
    }
    return SampleGlassVisibleBackground(exitPosition, exitDirection, roughness);
}

#include "GeometryGlass.hlsli"
#include "RayShadowMaterial.hlsli"
#include "MaterialOpticsPreview.hlsli"
#include "NormalMapDecode.hlsli"
#include "LiveToonMaterial.hlsli"

static float g_PomForwardDepth = 0.0f;

float4 FinishForwardLegacyColor(float4 baseColor, float4 emissionAO)
{
    baseColor.rgb = baseColor.rgb * emissionAO.a + emissionAO.rgb;
    baseColor.rgb *= baseColor.a;
    return baseColor;
}

float4 ShadeForward(in PSInput3D In, bool frontFace = true)
{
    float3 glassIncident = -SurfaceViewDirectionCommon(In.WorldPos, CameraPos);
    float3 glassRayDx = ddx(glassIncident);
    float3 glassRayDy = ddy(glassIncident);
    g_PbrSunViewDx = -glassRayDx;
    g_PbrSunViewDy = -glassRayDy;
    float3 glassOrigin = SurfaceCameraOriginCommon(In.WorldPos, CameraPos);
    float3 glassOriginDx = ddx(glassOrigin);
    float3 glassOriginDy = ddy(glassOrigin);
    const float PI = 3.14159265358979323846f;

    AssetMaterialParameters assetMaterial = LoadAssetMaterial(0);
    AssetParallaxResult pom =
        ApplyAssetParallaxEx(assetMaterial, In.TexCoord, In.WorldPos, In.Normal, In.CameraPos, g_SamplerState);
    float2 materialUv = pom.Uv;
    // ピクセル深度オフセットと POM セルフシャドウ（主光源）。
    g_PomForwardDepth = AssetParallaxPixelDepth(pom, In.WorldPos, In.CameraPos, saturate(In.Position.z));
#ifdef IMPOSTOR_FORWARD
    g_PomForwardDepth = g_ImpostorDepth; // インポスター：アトラスから復元した表面の深度
#endif
    float rawPartId = MaterialMode == 1 ? ResolveLiveToonMaterialClass(In.Diffuse.a, (float)ShaderClass) : max(In.Diffuse.a, 0.0f);
    // SNI ヘッドマスク: materialPartId + 100.0f でエンコードされている
    float headMask = step(100.0f, rawPartId);
    float materialPartId = rawPartId - headMask * 100.0f;
    // 手動モードへ切り替えた後も、モデル色の alpha にマテリアルの分類が残る場合がある。
    float4 baseColor = float4(In.Diffuse.rgb, 1.0f);
    if (assetMaterial.Surface.z > 0.5f)
    {
        baseColor = float4(1, 1, 1, 1);
    }
    if (UseTexture != 0)
    {
        baseColor *= SampleMaterialBiasCommon(g_Texture, g_SamplerState, materialUv);
    }
    float assetMetallic = mMetallic;
    float assetRoughness = mRoughness;
    float4 assetEmissionAO;
    ApplyAssetMaterial(assetMaterial, materialUv, g_SamplerState, baseColor, assetMetallic, assetRoughness,
                       assetEmissionAO);
    // マテリアルグラフの描画時評価（3D 位置で評価するので、ソリッドテクスチャに継ぎ目が出ない）
    float3 graphGeometryNormal = In.Normal * ((FlipNormal != 0) ? -1.0f : 1.0f);
    MaterialGraphVmOutput materialGraph = (MaterialGraphVmOutput)0;
#ifndef IMPOSTOR_FORWARD
    [branch] if (MaterialGraphProgramSlot(assetMaterial) != 0u)
    {
        MaterialGraphVmInput graphInput;
        graphInput.FaceSign = frontFace ? 1.0f : -1.0f;
        graphInput.DepthSeparation = 1e20f;
        // Translucent draws use the already resolved opaque depth as a shader resource.
        if ((assetMaterial.Textures.w & 3u) >= 2u)
        {
            uint width, height;
            DepthTexture.GetDimensions(width, height);
            int2 pixel = int2(In.Position.xy);
            if (all(pixel >= 0) && all(pixel < int2(width, height)))
            {
                float opaqueDepth = DepthTexture.Load(int3(pixel, 0));
                if (opaqueDepth > 0)
                {
                    float2 depthUv = (float2(pixel) + 0.5f) / float2(width, height);
                    float3 opaqueWorld = ReconstructForwardWorld(depthUv, opaqueDepth);
                    graphInput.DepthSeparation = mul(float4(opaqueWorld - In.WorldPos, 0), View).z;
                }
            }
        }
        graphInput.WorldPos = In.WorldPos;
        graphInput.PixelPos = In.Position.xy;
        MaterialGraphSetObject(graphInput, World, ObjectBoundsCenter.xyz,
                               ObjectBoundsExtents.w > 0.5f ? ObjectBoundsExtents.xyz : float3(0, 0, 0),
                               (uint)ObjectBoundsCenter.w, ObjectBoundsExtents.w > 0.5f || ObjectBoundsCenter.w > 0.5f);
        graphInput.Normal = graphGeometryNormal;
        graphInput.CameraPos = In.CameraPos;
        graphInput.UV = materialUv;
        graphInput.VertexColor = In.Diffuse;
        materialGraph = EvaluateMaterialGraphVm(MaterialGraphProgramSlot(assetMaterial), graphInput, g_SamplerState);
        ApplyMaterialGraphSurface(materialGraph, assetMaterial, baseColor, assetMetallic, assetRoughness,
                                  assetEmissionAO);
    }
#endif
#ifdef IMPOSTOR_FORWARD
    baseColor = float4(g_ImpostorAlbedo, 1.0f); // インポスター：被覆率は呼び出し側で切り抜き済み
#endif
    baseColor.a = saturate(baseColor.a * MaterialAlpha);
    clip(baseColor.a - (1.0f / 255.0f));

    // Draw-uniform: unlike an auto-class vertex ID this cannot split a derivative quad.
    // Primary parallax depth, material graph and coverage are already final.
    [branch] if (MaterialMode == 1 && ShaderClass == 10 && MaterialIsTransparent == 0)
    {
        return FinishForwardLegacyColor(baseColor, assetEmissionAO);
    }

    float3 surfaceNormal = In.Normal * ((FlipNormal != 0) ? -1.0f : 1.0f);
    if (UseNormalMap != 0)
    {
        float3 tangentNormal = DecodeTangentNormalSample(SampleMaterialBiasCommon(g_NormalTexture, g_SamplerState, materialUv));
        surfaceNormal = ApplyNormalMapCommon(surfaceNormal, In.WorldPos, In.TexCoord,
                                             ScaleAssetNormal(tangentNormal, assetMaterial));
    }
    else
    {
        // 法線マップが無いときは POM の高さマップから法線を作る。
        surfaceNormal = ApplyAssetHeightNormal(assetMaterial, surfaceNormal, In.WorldPos, In.TexCoord, materialUv,
                                               g_SamplerState);
    }
    surfaceNormal = SafeNormalizeCommon(surfaceNormal, float3(0.0f, 1.0f, 0.0f));

    // 球面法線補間 (SNI): ヘッドマスク (materialPartId + 100 でエンコード) がある部位だけ補間する
    if (headMask > 0.5f)
    {
        float3 sniNormal = SafeNormalizeCommon(In.SniVector, surfaceNormal);
        surfaceNormal = lerp(surfaceNormal, sniNormal, headMask);
    }

    surfaceNormal = ApplyMaterialGraphNormal(materialGraph, assetMaterial, surfaceNormal, graphGeometryNormal, In.WorldPos,
                                             In.TexCoord);
#ifdef IMPOSTOR_FORWARD
    surfaceNormal = g_ImpostorNormal;
#endif

    bool usePartParams = MaterialMode != 1;
    float4 material = float4(assetMetallic, assetRoughness, mFresnel, materialPartId);
    float4 shadowParams = float4(ShadowThreshold, ShadowSoftness, ShadowStrength, 0.0f);
    if (usePartParams)
    {
        MaterialPartShaderParams partParams = ResolveMaterialPartParams(materialPartId);
        material = float4(partParams.Basic.x, partParams.Basic.y, partParams.Basic.z, materialPartId);
        shadowParams = float4(partParams.Shadow0.x, partParams.Shadow0.y, partParams.Shadow0.z, 0.0f);
    }

    float shaderClass = material.a;
    bool transparent = IsMaterialClassForward(shaderClass, 0.0f) || MaterialIsTransparent != 0;
    bool shadow = IsMaterialClassForward(shaderClass, 5.0f);
    bool lit = IsMaterialClassForward(shaderClass, 8.0f);
    bool pbr = IsMaterialClassForward(shaderClass, 11.0f);
    bool brdf = IsMaterialClassForward(shaderClass, 12.0f);
    bool btdf = IsMaterialClassForward(shaderClass, 13.0f);
    bool bsdf = IsMaterialClassForward(shaderClass, 14.0f);

#ifdef POM_HAS_MAIN_LIGHT
    // Only constant-buffer lights consume g_PomSelfShadow. The legacy light fallback
    // and M7 grid lights do not. Preserve displaced UV/depth; defer just the secondary march
    // until after alpha coverage and skip it for materials that never run direct lighting.
    bool usesShadowedSurface = transparent || shadow || lit || pbr || brdf || btdf || bsdf || IsLiveToonClass(shaderClass);
    [branch] if (pom.Active && LightCount.x != 0.0f && usesShadowedSurface)
    {
        g_PomSelfShadowLight = PomMainLightDirection(In.WorldPos);
        g_PomSelfShadow = AssetParallaxSelfShadow(pom, g_PomSelfShadowLight, g_SamplerState);
    }
#endif

    float shadowThreshold = shadowParams.r;
    float shadowSoftness = max(shadowParams.g, 0.0001f);
    float shadowStrength = saturate(shadowParams.b);
#ifndef IMPOSTOR_FORWARD
    // ライブトゥーンのマテリアルテクスチャ（Def / 顔陰影反転 / 質感ランプ）。非トゥーン面では評価を省く。
    g_LiveToonExtra = LiveToonExtraDefault();
    [branch] if (IsLiveToonClass(shaderClass) && !IsLiveToonEyeClass(shaderClass))
    {
        LiveToonMaterialSurface toonSurface;
        toonSurface.Albedo = baseColor.rgb;
        toonSurface.ShadowThreshold = shadowThreshold;
        toonSurface.ShadowSoftness = shadowSoftness;
        toonSurface.Roughness = material.g;
        toonSurface.Extra = LiveToonExtraDefault();
        ApplyLiveToonMaterialTextures(LiveToonTextures, LiveToonMaterialParams, LiveToonTextures2, LiveToonParams2,
                                      materialUv, surfaceNormal, SurfaceViewDirectionCommon(In.WorldPos, CameraPos),
                                      shaderClass, material.r, g_SamplerState, toonSurface);
        baseColor.rgb = toonSurface.Albedo;
        shadowThreshold = toonSurface.ShadowThreshold;
        shadowSoftness = max(toonSurface.ShadowSoftness, 0.0001f);
        material.g = toonSurface.Roughness;
        // Forward はそのままライティングへ渡す（Deferred は GBuffer 経由で同じ値になる）。
        g_LiveToonExtra = toonSurface.Extra;
        if (toonSurface.Extra.Valid)
        {
            material.r = toonSurface.Extra.Metallic;
        }
    }
#endif

    if (IsLiveToonClass(shaderClass) && !transparent)
    {
        float3 toonDirection, toonColor, directLight;
        float attenuation, volume, range, visibility;
        float3 toonView = SurfaceViewDirectionCommon(In.WorldPos, CameraPos);
        g_MLCellIndex = MLCellIndexFromWorld(In.WorldPos);
        g_LiveToonClass = shaderClass;
        g_LiveToonShadow = float2(shadowThreshold, shadowStrength);
        g_LiveToonEyeLight = 0.0f;
        g_LiveToonScreenRim = 0.0f; // Forward は深度が無いので法線ベースのリム
        ResolveSurfaceLightAggregateShadowed(
            In.WorldPos, ddx(In.WorldPos), ddy(In.WorldPos), surfaceNormal, In.Position.xy,
            clamp((int)round(VirtualShadowGlobal.z), 0, 3), false, toonView, baseColor.rgb,
            material.rgb, shadowSoftness, directLight, toonDirection, toonColor,
            attenuation, volume, range, visibility, false);
        float3 irradiance = SampleEnvironmentLatLong(surfaceNormal, 1.0f);
        float3 color = directLight + EvaluateLiveToonAmbientStyled(baseColor.rgb, irradiance, shaderClass);
        [branch] if (!IsLiveToonEyeClass(shaderClass) && LiveToonStyle3.z > 0.0f && LiveToonStyle0.x > 0.0f)
        {
            float3 environment = SampleEnvironmentLatLong(reflect(-toonView, surfaceNormal), saturate(LiveToonStyle5.z));
            color += EvaluateLiveToonEnvironmentSpecular(baseColor.rgb, surfaceNormal, toonView, environment,
                                                         shaderClass);
        }
        // 目には AO（影）を付けない。暗所のハイライトの発光は AO の後に足す
        if (!IsLiveToonEyeClass(shaderClass))
        {
            color *= assetEmissionAO.a;
        }
        color += EvaluateLiveToonEyeGlow(baseColor.rgb, irradiance, shaderClass);
        // Reuse the same GI/fog/emission composition as Deferred.
        float2 screenUv = In.Position.xy / max(ViewportSize, float2(1.0f, 1.0f));
        color = ApplySurfaceScreenEffects(color, assetEmissionAO.rgb, screenUv,
                                           baseColor.rgb * (1.0f - saturate(material.r)),
                                           IsLiveToonEyeClass(shaderClass));
        return float4(color * baseColor.a, baseColor.a);
    }

    float3 worldPosDx = ddx(In.WorldPos);
    float3 worldPosDy = ddy(In.WorldPos);

    // PBR / 半透明 / 透過マテリアルは専用の直接光・環境光パスで完結して即座に返るため、
    // 従来の Forward 集約（ResolveLightAggregate や環境マップ二重サンプル）を先回り実行しない。
    [branch] if (pbr || transparent || btdf || bsdf)
    {
#if __SHADER_TARGET_MAJOR > 6 || (__SHADER_TARGET_MAJOR == 6 && __SHADER_TARGET_MINOR >= 6)
        // The forward lighting path has already captured its screen derivatives.
        if (IsHelperLane())
            return 0;
#endif
        SurfaceData surface = BuildLightingSurface(baseColor, surfaceNormal, material.rgb, assetEmissionAO);
        g_ShadingModel = DecodeShadingModel(EncodeShadingModel(assetMaterial, 0.0f));
        surface.Transmission = saturate(materialGraph.Active && materialGraph.Out2.z >= 0
                                        ? materialGraph.Transmission : Transparent0.y);
        surface.IOR = max(Transparent0.x, 1.0f);
        surface.Thickness = max(Transparent1.x, 0.0f);
        surface.AbsorptionColor = max(Transparent1.yzw, 0.0f);
        if (surface.Transmission > 0.0f)
        {
            float ratio = (surface.IOR - 1.0f) / (surface.IOR + 1.0f);
            surface.F0 = ratio * ratio;
            material.b = surface.F0;
        }
        float3 viewDir = SurfaceViewDirectionCommon(In.WorldPos, CameraPos);
        if (SceneRayParameters.w > 0.5f && (surface.Transmission > 0.0f || g_ShadingModel.Model == 0u))
        {
            float3 previewColor = EvaluateMaterialOpticsPreview(surface, In.WorldPos, viewDir);
            return float4(previewColor * surface.Opacity, surface.Opacity);
        }

        // 透過率は BSDF ローブの重みであり、(1-alpha) ではない。alpha は
        // 幾何的な被覆率なので、全面を覆うガラスでも alpha=1 を使える。
        float glassWeight = surface.Transmission * (1.0f - saturate(surface.Metallic));
        const bool transparentReceiver = transparent || glassWeight > 0.001f || surface.Opacity < 1.0f;
        float3 reflectedScene = 0;
        bool hasSurfaceReflection = false;
#ifdef SHADER_RAYTRACING
        hasSurfaceReflection = transparentReceiver && SceneRayMaterialFlags.w > 0.5f && SceneRayFlags.w > 0.5f;
        float3 geometryRadiance = 0;
        bool geometryGlass = false;
        // ジオメトリガラスの経路追跡が担当するピクセルは、後段の直接光ループを使わないため先に判定する。
        [branch] if (glassWeight > 0.001f)
        {
            bool ownsPixel;
            geometryGlass = TraceGeometryGlass(In.WorldPos, viewDir, glassRayDx, glassRayDy, glassOriginDx, glassOriginDy,
                                               surface, materialGraph.Active, geometryRadiance, ownsPixel);
            if (geometryGlass && !ownsPixel)
                discard;
        }
        [branch] if (hasSurfaceReflection && (glassWeight > 0.001f || surface.Transmission <= 0.0f))
        {
            reflectedScene = TraceTransparentReflection(In.WorldPos, surfaceNormal, viewDir, saturate(surface.Roughness));
        }
        [branch] if (geometryGlass)
        {
            float reflection = GlassFresnel(abs(dot(surfaceNormal, viewDir)), 1.0f, surface.IOR);
            geometryRadiance += reflectedScene * reflection;
            return float4(geometryRadiance * surface.Opacity, surface.Opacity);
        }
#endif

        uint width;
        uint height;
        SceneColorTexture.GetDimensions(width, height);
        float2 screenUv = In.Position.xy / float2(max(width, 1u), max(height, 1u));
        int filterRadius =
            clamp((int)round(lerp(max(VirtualShadowGlobal.z, 1.0f), 3.0f, saturate(shadowSoftness * 2.0f))), 1, 3);
        g_MLCellIndex = MLCellIndexFromWorld(In.WorldPos);

        // 純粋なガラス（glassWeight >= 0.999）では非ガラス側の color が lerp で完全に破棄されるため
        // 二重の直接光ループを避ける。
        float3 color = 0.0f;
        [branch] if (glassWeight < 0.999f)
        {
            float3 directLight;
            float3 lightDir;
            float3 lightColor;
            float lightAttenuation;
            float volumeScatter;
            float rangeBlend;
            float visibility;
            const float2 primaryDfgSource =
                ResolveSurfaceLightAggregateShadowed(In.WorldPos, worldPosDx, worldPosDy, surfaceNormal,
                                                 In.Position.xy, filterRadius, true, viewDir, surface.BaseColor,
                                                 material.rgb, shadowSoftness, directLight, lightDir, lightColor,
                                                 lightAttenuation, volumeScatter, rangeBlend, visibility, false);
            // ガラスは直接光だけを受ける。基本ローブに環境照明、
            // 画面空間 GI、反射プローブの寄与を加えない。
            const bool glassMaterial = surface.Transmission > 0.0f;
            if (glassMaterial)
            {
                color = directLight + surface.Emissive;
            }
            else
            {
                color = EvaluateSurfaceEnvironment(surface, viewDir, In.WorldPos, screenUv, shadowSoftness, directLight,
                                                   !transparentReceiver, hasSurfaceReflection, reflectedScene,
                                                   true, primaryDfgSource);
                if (Flags.w > 0.0f)
                {
                    const float4 media = AtmosphereTexture.SampleLevel(TextureSampler, screenUv, 0);
                    color = color * saturate(media.a) + media.rgb;
                }
            }
        }

        float3 premultiplied = color * surface.Opacity;
        float coverage = surface.Opacity;
        [branch] if (glassWeight > 0.001f)
        {
            float3 N = surfaceNormal;
            if (dot(surfaceNormal, viewDir) < 0.0f)
            {
                N = -surfaceNormal;
            }
            float pathLength;
            float3 background = ComputeRefraction(surface, In.WorldPos, N, viewDir, screenUv, pathLength);
            float F = GlassFresnel(dot(N, viewDir), 1.0f, surface.IOR);
            float3 beer = GlassBeer(surface.BaseColor, surface.AbsorptionColor, surface.Thickness, pathLength);
            float3 R;
            float3 T;
            GlassSlabWeights(F, beer, R, T);
            // フレネル項によって、透過光から反射分のエネルギーを引き続き除く。
            // ガラスの環境反射は意図的に無効にしている。
            // 既存のクラスター化された直接光の鏡面反射経路を、
            // 拡散アルベド 0 と IOR から導く誘電体の F0 で評価する。
            float glassRatio = (surface.IOR - 1.0f) / (surface.IOR + 1.0f);
            float f0 = glassRatio * glassRatio;
            float3 specularDirect;
            float3 glassLightDir;
            float3 glassLightColor;
            float glassAttenuation;
            float glassVolume;
            float glassRange;
            float glassVisibility;
            ResolveSurfaceLightAggregateShadowed(In.WorldPos, worldPosDx, worldPosDy, N, In.Position.xy,
                                                 filterRadius, true, viewDir, 0.0f, float3(0.0f, surface.Roughness, f0),
                                                 shadowSoftness, specularDirect, glassLightDir, glassLightColor,
                                                 glassAttenuation, glassVolume, glassRange, glassVisibility, false);
            float3 glassColor = specularDirect + R * reflectedScene + T * background + surface.Emissive;
            if (glassWeight >= 0.999f)
            {
                premultiplied = glassColor * surface.Opacity;
            }
            else
            {
                premultiplied = lerp(color, glassColor, glassWeight) * surface.Opacity;
            }
        }
        return float4(premultiplied, saturate(coverage));
    }

    // ここから下は従来マテリアル（shadow / lit / brdf / unlit）のみ到達する。
    bool useLegacyBrdf = brdf;
    bool needsLegacyLighting = shadow || lit || useLegacyBrdf;
    float3 lightDir = float3(0.0f, 1.0f, 0.0f);
    float3 lightColor = 0.0f;
    float lightAttenuation = 1.0f;
    float volumeScatter = 0.0f;
    float rangeBlend = 0.0f;
    float lightIntensity = LightColor.a;
    float roughnessParam = material.g;
    float3 NdotL = 0.0f;
    float3 environmentColor = 0.0f;
    float3 diffuse = 0.0f;
    float legacyShadowVisibility = 1.0f;

    [branch] if (needsLegacyLighting)
    {
        ResolveLightAggregate(In.WorldPos, In.Position.xy, lightDir, lightColor, lightAttenuation, volumeScatter,
                              rangeBlend);
        NdotL = saturate(dot(surfaceNormal, lightDir)) + lightIntensity;
        if ((shadow || lit) && Transparent0.y <= 0.0f)
        {
            environmentColor = EnvironmentTexture.SampleLevel(g_SamplerState, materialUv, roughnessParam * 10.0f).rgb;
        }
        if (lit)
        {
            float3 light = lightColor.rgb * saturate(dot(lightDir, surfaceNormal));
            float2 iblTexcoord;
            iblTexcoord.x = -atan2(surfaceNormal.x, surfaceNormal.z) / (PI * 2.0f);
            iblTexcoord.y = asin(surfaceNormal.y) / PI;
            if (Transparent0.y <= 0.0f)
            {
                light += EnvironmentTexture.SampleLevel(g_SamplerState, iblTexcoord, roughnessParam * 10.0f).rgb * 6.0f;
            }
            diffuse = light * baseColor.rgb / PI;
        }
        float3 shadowNormal = surfaceNormal;
        if (useLegacyBrdf)
        {
            shadowNormal = normalize(surfaceNormal + 0.00001f);
        }
        legacyShadowVisibility = SampleForwardDeferredShadowMap(In.WorldPos, shadowNormal, lightDir);
    }

    if (shadow)
    {
        float shadowVisibility = legacyShadowVisibility;
        float castShadow = saturate(1.0f - shadowVisibility);
        float lightLuminance = dot(lightColor.rgb, float3(0.299f, 0.587f, 0.114f));
        float lightShadowPower = saturate(lightLuminance / (lightLuminance + 1.0f));
        float shadowDensity = castShadow * shadowStrength * lerp(0.25f, 1.0f, lightShadowPower);
        float3 lightTint = float3(1.0f, 1.0f, 1.0f);
        if (lightLuminance > 0.0001f)
        {
            lightTint = lightColor.rgb / lightLuminance;
        }
        float3 shadowTint = saturate(float3(0.015f, 0.014f, 0.017f) + environmentColor * 0.16f + lightTint * 0.025f);
        float3 litColor = baseColor.rgb * (0.12f + NdotL * (0.22f + lightColor.rgb * 0.72f));
        baseColor.rgb = lerp(litColor, baseColor.rgb * shadowTint - 0.08f, shadowDensity);
    }

    if (lit)
    {
        float shadowVisibility = legacyShadowVisibility;
        float castShadow = saturate(1.0f - shadowVisibility);
        float lightLuminance = dot(lightColor.rgb, float3(0.299f, 0.587f, 0.114f));
        float lightShadowPower = saturate(lightLuminance / (lightLuminance + 1.0f));
        float shadowDensity = castShadow * shadowStrength * lerp(0.25f, 1.0f, lightShadowPower);
        float selfShadowMask =
            smoothstep(shadowThreshold - shadowSoftness, shadowThreshold + shadowSoftness, castShadow);
        shadowDensity =
            saturate(max(shadowDensity, selfShadowMask * shadowStrength * lerp(0.20f, 0.85f, lightShadowPower)));
        float3 lightTint = float3(1.0f, 1.0f, 1.0f);
        if (lightLuminance > 0.0001f)
        {
            lightTint = lightColor.rgb / lightLuminance;
        }
        float3 shadowTint = saturate(float3(0.018f, 0.016f, 0.020f) + environmentColor + lightTint * 0.025f);
        float3 litColor = baseColor.rgb * (lightColor.rgb * 0.72f + NdotL);
        baseColor.rgb = diffuse * lerp(litColor, litColor * shadowTint, shadowDensity);
    }

    if (brdf)
    {
        float3 N = normalize(surfaceNormal + 0.00001f);
        float3 L = normalize(lightDir + 0.00001f);
        float3 V = SurfaceViewDirectionCommon(In.WorldPos, CameraPos);
        float3 H = normalize(L + V + 0.00001f);
        float NdotLScalar = saturate(dot(N, L));
        float NdotV = saturate(dot(N, V));
        float NdotH = saturate(dot(N, H));
        float VdotH = saturate(dot(V, H));
        float metallic = saturate(material.r);
        float roughness = clamp(material.g, 0.04f, 1.0f);
        float specularF0 = max(material.b, 0.04f);
        float3 albedo = baseColor.rgb;
        float3 F0 = lerp(float3(specularF0, specularF0, specularF0), albedo, metallic);
        float a = roughness * roughness;
        float a2 = a * a;
        float d = NdotH * NdotH * (a2 - 1.0f) + 1.0f;
        float D = a2 / max(PI * d * d, 0.00001f);
        float k = ((roughness + 1.0f) * (roughness + 1.0f)) / 8.0f;
        float G_L = NdotLScalar / max(NdotLScalar * (1.0f - k) + k, 0.00001f);
        float G_V = NdotV / max(NdotV * (1.0f - k) + k, 0.00001f);
        float G = G_L * G_V;
        float FPower = pow(1.0f - VdotH, 5.0f);
        float3 F = F0 + (1.0f - F0) * FPower;
        float3 specularBRDF = (D * G * F) / max(4.0f * NdotLScalar * NdotV, 0.00001f);
        float3 diffuseBRDF = (1.0f - F) * (1.0f - metallic) * albedo / PI;
        float shadowVisibility = legacyShadowVisibility;
        float3 directReflection =
            (diffuseBRDF + specularBRDF) * lightColor.rgb * lightIntensity * NdotLScalar * shadowVisibility;
        float3 envReflection = SampleEnvironmentLatLong(normalize(reflect(-V, N)), roughness) * F;
        baseColor.rgb = directReflection + envReflection;
    }

    return FinishForwardLegacyColor(baseColor, assetEmissionAO);
}

// ---------------------------------------------------------------------------------------------
// 出力：SV_Target0 は乗算済みの色（通常の全パス）。
// OIT の透明パスでは、PSO がターゲット 0 をマスクし、SV_Target1/2 を
// 重み付きブレンド OIT の蓄積先と透過残量のターゲットへ合成する（McGuire & Bavoil 2013）。
// レンダーターゲットが 1 つのパスでは SV_Target1/2 を無視する。
// ---------------------------------------------------------------------------------------------
struct ForwardOutput
{
    float4 Color : SV_Target0;
    float4 Accumulation : SV_Target1;
    float4 Revealage : SV_Target2;
    float HardwareDepth : SV_DepthLessEqual; // POM のピクセル深度オフセット（常に補間深度以下）
};

// MODEL_SHADER_NO_ENTRY：ShadeForward だけを再利用するシェーダー（MekakurePS など）用。
#if !defined(IMPOSTOR_FORWARD) && !defined(MODEL_SHADER_NO_ENTRY)
ForwardOutput main(in PSInput3D In, bool frontFace : SV_IsFrontFace)
{
    float4 premultiplied = ShadeForward(In, frontFace);
    ForwardOutput output;
    output.Color = premultiplied;
    float alpha = saturate(premultiplied.a);
    float3 viewOffset = (In.WorldPos - SurfaceCameraOriginCommon(In.WorldPos, CameraPos)) / 200.0f;
    float distanceSquared = dot(viewOffset, viewOffset);
    // RGB と alpha の重みを同率で縮小し、HDR の FP16 蓄積に余裕を持たせる。
    float weight = (alpha / 64.0f) * clamp(0.03f / (0.00001f + distanceSquared * distanceSquared), 0.01f, 3000.0f);
    output.Accumulation = float4(premultiplied.rgb, alpha) * weight;
    output.Revealage = alpha.xxxx;
    output.HardwareDepth = min(g_PomForwardDepth, In.Position.z);
    return output;
}
#endif







