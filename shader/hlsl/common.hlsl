#include "noise.hlsl"
#include "CameraProjection.hlsli"
#include "StageLighting.hlsli"

float3 ReconstructPostProcessCameraOriginCommon(float3 worldPosition, float3 cameraPosition);

#ifdef SHADER_VISIBILITY_RESOLVE
static float2 VisibilityUvDx, VisibilityUvDy;
static float3 VisibilityWorldDx, VisibilityWorldDy;
#if GEOMETRIC_SPECULAR_AA
static float3 VisibilityNormalDx, VisibilityNormalDy;
#endif
#endif
#pragma warning(disable : 4000)
#include "SceneRayShadow.hlsli"

struct GBufferOutput
{
    float4 Color : SV_Target0;
    float4 Normal : SV_Target1;
    float4 Depth : SV_Target2;
    float4 Material : SV_Target3;
    float4 Shadow : SV_Target4;
    float4 EmissionAO : SV_Target5;
};

// POM のピクセル深度オフセット付き GBuffer 出力。深度は常に補間深度以上（奥）にしか動かさないので、
// SV_DepthLessEqual（保守的深度）で GREATER 比較の Early-Z を維持する。
struct GBufferDepthOutput
{
    float4 Color : SV_Target0;
    float4 Normal : SV_Target1;
    float4 Depth : SV_Target2;
    float4 Material : SV_Target3;
    float4 Shadow : SV_Target4;
    float4 EmissionAO : SV_Target5;
    float HardwareDepth : SV_DepthLessEqual;
};

struct PS_OUTPUT_GEOMETRY_DEPTH
{
    float4 Color : SV_Target0;
    float4 Normal : SV_Target1;
    float4 Depth : SV_Target2;
    float4 Material : SV_Target3;
    float4 Shadow : SV_Target4;
    float4 EmissionAO : SV_Target5;
    float HardwareDepth : SV_DepthLessEqual;
};

struct PS_OUTPUT_GEOMETRY
{
    float4 Color : SV_Target0;
    float4 Normal : SV_Target1;
    float4 Depth : SV_Target2;
    float4 Material : SV_Target3;
    float4 Shadow : SV_Target4;
    float4 EmissionAO : SV_Target5;
};

struct PS_OUTPUT
{
    float4 Color : SV_Target;
};

float4 MakeGBufferNormal(float3 normal)
{
    return float4(normalize(normal) * 0.5f + 0.5f, 1.0f);
}

float3 DecodeGBufferNormal(float3 normal)
{
    return normalize(normal * 2.0f - 1.0f);
}

#ifdef SHADER_3D

#ifndef SHADER_POSTPROCESS
cbuffer ConstantBuffer3D : register(b0)
{
    float4x4 World;
    float4x4 View;
    float4x4 Projection;
    int UseTexture;
    int FlipNormal;
    int UseNormalMap;
    int MaterialMode;
    float3 CameraPos;
    int ShaderClass;
    float mMetallic;
    float mRoughness;
    float mFresnel;
    float Padding;
    float ToonOutlineWidth;
    float ToonOutlineScreenWidth;
    float2 ViewportSize;
    int ToonOutlineUseScreenSpace;
    float MaterialAlpha;
    int MaterialIsTransparent;
    float ConstantPadding;
    float4x4 PreviousWorld;
    float4x4 PreviousViewProjection;
    // マテリアルグラフのオブジェクト情報（rendertypes.h と同じ並び。MaterialBindings::FillObjectConstants）
    float4 ObjectBoundsCenter;  // xyz = ローカルの範囲の中心, w = インスタンスの番号（乱数の種）
    float4 ObjectBoundsExtents; // xyz = ローカルの範囲の半分の大きさ, w = 1（有効）
    float4 ToonOutlineColor;
    // ディスプレイスメントの細部法線（ピクセル単位。VertexDeformation::GetPixelDetail）
    float4 DisplacementDetail0; // x = 高さマップ（テクスチャ表の番号、< 0 で無効）, y = 高さの倍率（ローカル）, zw = UV オフセット
    float4 DisplacementDetail1; // (Plane の幅と奥行き、または 0 と頂点の UV 間隔), 強さ, 読み込み済みミップ
#ifdef SHADER_DISPLAY_MATERIAL_DETAIL
    // 表示解像度のマテリアル再評価（GPUDrivenDisplayDetailCS.hlsl）だけが使う末尾の値（DisplayDetailConstants と同じ並び）
    // 解像度は各テクスチャの大きさから取る（定数バッファの 1 枠に収めるため）
    float4 DisplayDetailParams; // xy = このフレームのジッター（正規化 UV、+Y 下向き）, z = 強さ, w = 露出
    uint4 DisplayDetailIndices; // x = TSR 入力の SRV のヒープ番号、最上位ビットは時間で動くグラフの使用中フラグ
#endif
};

float3 SurfaceViewDirectionCommon(float3 worldPosition, float3 cameraPosition)
{
    return abs(Projection[3][3]) > 0.5f
               ? -normalize(float3(View[0][2], View[1][2], View[2][2]))
               : normalize(cameraPosition - worldPosition + 1e-20f);
}

float3 SurfaceCameraOriginCommon(float3 worldPosition, float3 cameraPosition)
{
    if (abs(Projection[3][3]) < 0.5f)
    {
        return cameraPosition;
    }
    float3 direction = -SurfaceViewDirectionCommon(worldPosition, cameraPosition);
    return worldPosition - direction * dot(worldPosition - cameraPosition, direction);
}

struct VSInput3D
{
    float3 Position : POSITION;
    float3 Normal : NORMAL;
    float2 TexCoord : TEXCOORD;
    float4 Diffuse : COLOR;
};

struct PSInput3D
{
#ifdef POM_PIXEL_DEPTH_OUTPUT
    noperspective centroid float4 Position : SV_POSITION;
#else
    float4 Position : SV_POSITION;
#endif
    float3 Normal : NORMAL;
    float2 TexCoord : TEXCOORD;
    float4 Diffuse : COLOR;
    float3 WorldPos : TEXCOORD1;
    float3 ViewPos : TEXCOORD2;
    float3 CameraPos : TEXCOORD3;
#ifdef SHADER_GPU_DRIVEN
    nointerpolation uint InstanceID : TEXCOORD4;
    float3 SniVector : TEXCOORD5;
#else
    float3 SniVector : TEXCOORD4;
#endif
};

Texture2DArray<float> g_ShadowMap : register(t1);
SamplerComparisonState g_ShadowSampler : register(s1);
#endif

cbuffer ShadowParams : register(b3)
{
    float4x4 LightViewProjection;
    float4 ShadowMapParams;
    float4 ShadowFilterParams;
    float4 ShadowTransmissionParams;
    float4 ShadowLightPositionType;
    float4 ShadowLightDirection;
};

#ifndef SHADER_POSTPROCESS
float SampleShadowMapPcf9(float2 shadowUv, float shadowLayer, float texelSize, float currentDepth, int filterRadius)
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
    int tapCount = filterRadius <= 0 ? 1 : 9;
    float visibility = 0.0f;
    [unroll] for (int tap = 0; tap < 9; ++tap)
    {
        if (tap >= tapCount)
        {
            break;
        }
        float2 offset = kernel[tap] * (float)max(filterRadius, 1) * texelSize;
        visibility +=
            g_ShadowMap.SampleCmpLevelZero(g_ShadowSampler, float3(shadowUv + offset, shadowLayer), currentDepth);
    }
    return visibility / (float)tapCount;
}

float SampleShadowMap(float3 worldPos, float3 normal, float3 lightDir)
{
#ifdef SHADER_RAYTRACING
    // フォワードライティングでは、寄与するライトごとにシーンの可視性を適用する。
    if (SceneRayFlags.x > 0.5f)
    {
        return 1.0f;
    }
#endif
    float normalLenSq = dot(normal, normal);
    float lightLenSq = dot(lightDir, lightDir);
    float3 n = (normalLenSq > 0.000001f) ? normal * rsqrt(normalLenSq) : float3(0.0f, 1.0f, 0.0f);
    float3 l = (lightLenSq > 0.000001f) ? lightDir * rsqrt(lightLenSq) : float3(0.0f, 1.0f, 0.0f);

    float4 lightClip = mul(float4(worldPos, 1.0f), LightViewProjection);
    float safeW = max(lightClip.w, 0.000001f);
    float3 lightNdc = lightClip.xyz / safeW;
    float2 shadowUv = float2(lightNdc.x * 0.5f + 0.5f, -lightNdc.y * 0.5f + 0.5f);

    float inBounds = (lightClip.w > 0.0f && shadowUv.x >= 0.0f && shadowUv.x <= 1.0f && shadowUv.y >= 0.0f &&
                      shadowUv.y <= 1.0f && lightNdc.z >= 0.0f && lightNdc.z <= 1.0f)
                         ? 1.0f
                         : 0.0f;

    float texelSize = ShadowMapParams.x;
    float nDotL = saturate(dot(n, l));
    float bias = max(ShadowMapParams.y * (1.0f - nDotL), ShadowMapParams.z);
    float currentDepth = lightNdc.z - bias;

    int filterRadius = clamp((int)round(ShadowFilterParams.x), 0, 3);
    float visibility = SampleShadowMapPcf9(shadowUv, 0.0f, texelSize, currentDepth, filterRadius);
    float shadowStrength = saturate(abs(ShadowMapParams.w));
    float outOfBoundsVisibility = 1.0f;
    return lerp(1.0f, lerp(outOfBoundsVisibility, visibility, inBounds), shadowStrength);
}
#endif

struct Light
{
    float3 Position;
    float3 Color;
    float3 Direction;
    float Intensity;
};

#endif

#if defined(SHADER_3D) || defined(SHADER_POSTPROCESS) || defined(SHADER_FROXEL_SHADOW)

#define MAX_SHADER_LIGHTS 160
#define LIGHT_TILE_SIZE 16
#define MAX_LIGHTS_PER_TILE 8

// FogInject は同じライト CB の影の範囲だけを参照する。b1 は MegaLights が使用中。
#ifdef SHADER_FROXEL_SHADOW
cbuffer LightParams : register(b3)
#else
cbuffer LightParams : register(b1)
#endif
{
    float4 LightDirection;
    float4 LightColor;
    float4 LightPositionType;
    float4 LightExtra;
    float4 LightCount;
    float4 LightDirections[MAX_SHADER_LIGHTS];
    float4 LightColors[MAX_SHADER_LIGHTS];
    float4 LightPositionTypes[MAX_SHADER_LIGHTS];
    float4 LightExtras[MAX_SHADER_LIGHTS];
    float4x4 LightViewProjections[MAX_SHADER_LIGHTS];
    float4 LightShadowData[MAX_SHADER_LIGHTS];
    float4 LightFlags[MAX_SHADER_LIGHTS];
    float4x4 VirtualShadowViewProjections[4];
    float4 VirtualShadowParams[4];
    float4 VirtualShadowPageOrigins[4];
    uint4 VirtualShadowResidency[16];
    float4 VirtualShadowGlobal;
    float4 ShadowRuntimeGlobal;
    float4 ShadowDebugGlobal;
#ifndef SHADER_FROXEL_SHADOW
    float4 DistanceFieldData0[16];
    float4 DistanceFieldData1[16];
    float4 DistanceFieldGlobal;
    float4 LocalFogData0[16];
    float4 LocalFogData1[16];
    float4 LocalFogColors[16];
    float4 LocalFogGlobal;
    float4 AtmosphereParams0;
    float4 AtmosphereParams1;
    float4 AtmosphereColor0;
    float4 AtmosphereColor1;
    float4 AtmosphereCamera;
    float4 SkySunDirection;
    float4 SkyParameters;
    float4 LightIesProfiles[MAX_SHADER_LIGHTS]; // x: 配光テクスチャ番号+1、y: 軸回りの回転（周）、z: 発光半径（m）
    // ライブ用トゥーンスタイル（source/rendering/livetoonstyle.h と同じ並び）
    float4 LiveToonStyle0; // x: ブレンド, y: 影乗算色の効き, z: 加算ライトの回り込み, w: 加算ライトの強さ
    float4 LiveToonStyle1; // rgb: 影の乗算色, w: 肌の血色
    float4 LiveToonStyle2; // x: ソフトリム, y: ハードリム, z: リム幅, w: リムのライト色
    float4 LiveToonStyle3; // x: ランプスペキュラ, y: 天使の輪, z: 環境スペキュラ, w: 落ち影の濃さ
    float4 LiveToonStyle4; // x: 陰影ランプのテクスチャ番号（<0 で無効）, y: 陰影ランプの強さ
    float4 LiveToonStyle5; // Local specular, backlight diffuse, environment roughness
    float4 LiveToonStyle6; // キャラ別陰影ランプ スロット 1..4 のテクスチャ番号（< 0 で無効）
    float4 LiveToonStyle7; // x, y: スロット 5, 6, z: 質感ランプの行数, w: 未使用
    float4 LiveToonStyle8; // x: 画面空間リムの強さ, y: 幅（m）, z: 背景とみなす深度差（m）, w: リムの彩度
    float4 LiveToonStyle9; // x: 目のライト応答, y: 暗所でのハイライト発光, z: 発光し始める明るさ, w: 瞳の発光
    float4 ReflectionProbeCenters[8];
    float4 ReflectionProbeSettings[8];
    // x = テクスチャ Mip LOD バイアス（DLSS / TSR 時に log2(内部/表示)）、y = 2^x（source/rendering/texturemipbias.h）
    float4 TextureSamplingParams;
    // 高さフォグ（source/rendering/heightfogconstants.h の HeightFogShader::Build）
    float4 HeightFogParams0; // x: 有効, y: 基準高度の消散係数 [1/m], z: 基準高度 [m], w: スケールハイト [m]
    float4 HeightFogParams1; // rgb: 単一散乱アルベド, w: 位相関数の g
    float4 HeightFogParams2; // x: 光芒のレイマーチ距離 [m], y: 空の積分距離 [m],
                             // z: 遠景の大気のかすみの距離スケール（ワールド → m、0 = 無効）, w: 空の光の倍率
    float4 HeightFogParams3; // x: 密度のむら（0..1）, y: 1 / むらの大きさ [1/m], zw: 風で流したノイズのオフセット [格子]
    float4 HeightFogParams4; // x: 多重散乱の強さ, y: フロクセルが積分した先の距離（物体）, z: 同（空）。0 = フロクセル無効
    float4 SkySunToaIrradiance; // RGB: automatic sun above atmosphere, w: enabled for the selected Sun
#endif
};

#ifndef SHADER_FROXEL_SHADOW
#define RP_HAS_TEXTURE_SAMPLING_PARAMS 1

StructuredBuffer<uint> LightTileIndices : register(t11);
StructuredBuffer<uint> VolumetricLightIndices : register(t24);

bool SceneLightCastsShadowCommon(uint index, bool legacyHasShadow)
{
#ifdef SHADER_RAYTRACING
    if (SceneRayFlags.x > 0.5f)
    {
        return index < MAX_SHADER_LIGHTS && SceneShadowLights[index].x != 0;
    }
#endif
    return legacyHasShadow;
}

// RGB の透過率（マテリアル対応の影レイでは半透明キャスターの色が付く。無効時は 0 / 1 の可視性）
float3 SceneShadowForLightColorCommon(uint index, float3 worldPos, float3 normal, float3 lightDir)
{
#ifdef SHADER_RAYTRACING
    if (SceneRayFlags.x > 0.5f)
    {
        if (index >= 160u || SceneShadowLights[index].x == 0u)
        {
            return 1.0f;
        }
        if (LightPositionTypes[index].w < 0.5f)
        {
            return TraceSceneShadowColor(worldPos, normal, lightDir, SceneRayParameters.x);
        }
        if (LightPositionTypes[index].w == 6.0f)
        {
            // One ray to the actual channel, not the short local-light shadow
            // distance. A ridge between the camera-side roof and a distant bolt
            // must still hide the flash. Only active, in-range pixels get here.
            RayDesc ray;
            ray.Origin = SceneShadowOrigin(worldPos, normal, lightDir);
            float3 segment = LightPositionTypes[index].xyz - ray.Origin;
            float distanceToSource = length(segment);
            if (distanceToSource <= 2 * SceneRayParameters.y)
                return 1.0f;
            ray.Direction = segment / distanceToSource;
            ray.TMin = SceneRayParameters.y * 0.25f;
            ray.TMax = distanceToSource - SceneRayParameters.y;
            return TraceSceneShadowRayColor(ray);
        }
        return TraceSceneLocalShadowColor(worldPos, normal, lightDir, LightPositionTypes[index].xyz,
                                          LightIesProfiles[index].z);
    }
#endif
    return 1.0f;
}

float SceneShadowForLightCommon(uint index, float3 worldPos, float3 normal, float3 lightDir)
{
#ifdef SHADER_RAYTRACING
    return SceneShadowScalar(SceneShadowForLightColorCommon(index, worldPos, normal, lightDir));
#else
    return 1.0f;
#endif
}

bool HasLightTileGridCommon()
{
    return LightCount.y >= 1.0f && LightCount.z >= 1.0f && LightCount.w >= 1.0f;
}

uint LightTileBaseCommon(float2 pixelPosition)
{
    uint tileCountX = max((uint)round(LightCount.y), 1u);
    uint tileCountY = max((uint)round(LightCount.z), 1u);
    uint2 tile =
        min((uint2)max(pixelPosition, float2(0.0f, 0.0f)) / LIGHT_TILE_SIZE, uint2(tileCountX - 1u, tileCountY - 1u));
    return (tile.y * tileCountX + tile.x) * MAX_LIGHTS_PER_TILE;
}
#endif

uint VirtualShadowResidencyRowCommon(int level, int row)
{
    uint4 packedRows = VirtualShadowResidency[level * 4 + (row >> 2)];
    return packedRows[row & 3];
}

bool VirtualShadowPageResidentCommon(int level, int2 localPage)
{
    int pageGrid = max((int)round(VirtualShadowPageOrigins[level].z), 1);
    if (level < 0 || level >= 4 || localPage.x < 0 || localPage.x >= pageGrid || localPage.y < 0 ||
        localPage.y >= pageGrid)
    {
        return false;
    }
    uint rowMask = VirtualShadowResidencyRowCommon(level, localPage.y);
    return (rowMask & (1u << localPage.x)) != 0u;
}

int VirtualShadowPositiveModuloCommon(int value, int modulus)
{

    return value & (modulus - 1);
}

float2 VirtualShadowMapUvCommon(int level, float2 virtualUv, out bool resident, out int2 localPage)
{
    int pageGrid = max((int)round(VirtualShadowPageOrigins[level].z), 1);
    float2 pagePosition = virtualUv * (float)pageGrid;
    localPage = (int2)floor(pagePosition);
    resident = all(virtualUv >= 0.0f) && all(virtualUv < 1.0f) && VirtualShadowPageResidentCommon(level, localPage);
    if (!resident)
    {
        return float2(0.0f, 0.0f);
    }

    int2 globalPage = (int2)round(VirtualShadowPageOrigins[level].xy) + localPage;
    int2 physicalPage = int2(VirtualShadowPositiveModuloCommon(globalPage.x, pageGrid),
                             VirtualShadowPositiveModuloCommon(globalPage.y, pageGrid));
    float2 inPageUv = frac(pagePosition);
    float halfLocalTexel = VirtualShadowParams[level].y * (float)pageGrid * 0.5f;
    inPageUv =
        clamp(inPageUv, float2(halfLocalTexel, halfLocalTexel), float2(1.0f - halfLocalTexel, 1.0f - halfLocalTexel));
    return ((float2)physicalPage + inPageUv) / (float)pageGrid;
}

float VirtualShadowLevelInteriorCommon(int level, float2 virtualUv, float3 worldPos)
{
    float pageGrid = max(VirtualShadowPageOrigins[level].z, 1.0f);
    float residentGrid = max(ShadowDebugGlobal.z, 1.0f);
    float firstResident = (pageGrid - residentGrid) * 0.5f;
    float2 pagePosition = virtualUv * pageGrid;
    float2 edgeDistance = min(pagePosition - firstResident, firstResident + residentGrid - pagePosition);

    float overlapPages = max(residentGrid * 0.5f * clamp(VirtualShadowGlobal.w, 0.05f, 0.40f), 0.25f);
    return smoothstep(0.0f, overlapPages, min(edgeDistance.x, edgeDistance.y));
}

float CascadedShadowLevelInteriorCommon(int level, float2 shadowUv, float3 worldPos)
{
    float2 edgeDistance = min(shadowUv, 1.0f - shadowUv);
    float overlapUv = max(0.5f * clamp(VirtualShadowGlobal.w, 0.05f, 0.40f), 2.0f / 2048.0f);
    return smoothstep(0.0f, overlapUv, min(edgeDistance.x, edgeDistance.y));
}

#endif

#if defined(SHADER_3D) || defined(SHADER_POSTPROCESS)
float ShadowWorldFilterScaleCommon(int level)
{
    float finestWorldTexel = max(VirtualShadowPageOrigins[0].w, 0.000001f);
    float levelWorldTexel = max(VirtualShadowPageOrigins[level].w, finestWorldTexel);
    return clamp(finestWorldTexel / levelWorldTexel, 0.125f, 1.0f);
}

float3 SafeNormalizeCommon(float3 value, float3 fallback)
{
    float lenSq = dot(value, value);
    return (lenSq > 0.000001f) ? value * rsqrt(lenSq) : fallback;
}

float3 ApplyNormalMapCommon(float3 meshNormal, float3 worldPos, float2 texCoord, float3 tangentNormal)
{
    float3 n = SafeNormalizeCommon(meshNormal, float3(0.0f, 1.0f, 0.0f));
#ifdef SHADER_VISIBILITY_RESOLVE
    float3 dp1 = VisibilityWorldDx;
    float3 dp2 = VisibilityWorldDy;
    float2 duv1 = VisibilityUvDx;
    float2 duv2 = VisibilityUvDy;
#else
    float3 dp1 = ddx(worldPos);
    float3 dp2 = ddy(worldPos);
    float2 duv1 = ddx(texCoord);
    float2 duv2 = ddy(texCoord);
#endif

    float det = duv1.x * duv2.y - duv1.y * duv2.x;
    float useTbn = (abs(det) >= 0.000000000000000001f) ? 1.0f : 0.0f;
    float invDet = rcp(lerp(1.0f, det, useTbn));
    float3 tangent = (dp1 * duv2.y - dp2 * duv1.y) * invDet;
    tangent = SafeNormalizeCommon(tangent - n * dot(n, tangent), float3(1.0f, 0.0f, 0.0f));
    float3 uvBitangent = (dp2 * duv1.x - dp1 * duv2.x) * invDet;
    float3 bitangent = SafeNormalizeCommon(cross(n, tangent), float3(0.0f, 0.0f, 1.0f));
    // 反転 UV や反射変換でも接空間の左右の向きを保つ。
    if (dot(bitangent, uvBitangent) < 0.0f)
    {
        bitangent = -bitangent;
    }
    float3 mappedNormal =
        SafeNormalizeCommon(tangentNormal.x * tangent + tangentNormal.y * bitangent + tangentNormal.z * n, n);
    return SafeNormalizeCommon(lerp(n, mappedNormal, useTbn), n);
}

float RayleighPhaseCommon(float cosTheta)
{
    return 0.0596831f * (1.0f + cosTheta * cosTheta);
}

float HenyeyGreensteinCommon(float cosTheta, float g)
{
    g = clamp(g, -0.95f, 0.95f);
    float g2 = g * g;
    float denom = max(1.0f + g2 - 2.0f * g * cosTheta, 0.0001f);

    float invSqrtDenom = rsqrt(denom);
    return 0.0795775f * (1.0f - g2) * invSqrtDenom * invSqrtDenom * invSqrtDenom;
}

float AtmosphereDensityCommon(float3 worldPos)
{
    float density = max(AtmosphereParams0.w, 0.0f);
    float heightFalloff = max(AtmosphereParams1.x, 0.0f);
    float heightDensity = exp(-max(worldPos.y, 0.0f) * heightFalloff);
    return density * heightDensity;
}

// Receiver-only transport. One basis serves all shadowed/unshadowed lights at the same surface.
struct SurfaceAtmosphereReceiver
{
    float3 DirectionToCamera;
    float OpticalDepth;
    float Transmittance;
    bool HasCameraDirection;
};

SurfaceAtmosphereReceiver PrepareSurfaceAtmosphereReceiver(float3 worldPos)
{
    SurfaceAtmosphereReceiver receiver = (SurfaceAtmosphereReceiver)0;
    [branch] if (AtmosphereParams0.x < 0.5f)
        return receiver;
#ifdef SHADER_POSTPROCESS
    float3 origin = ReconstructPostProcessCameraOriginCommon(worldPos, AtmosphereCamera.xyz);
#else
    float3 origin = SurfaceCameraOriginCommon(worldPos, AtmosphereCamera.xyz);
#endif
    float3 toCamera = origin - worldPos;
    float viewDistance = length(toCamera);
    // Preserve SafeNormalizeCommon's per-light fallback when the receiver is at the camera.
    const float lengthSquared = dot(toCamera, toCamera);
    receiver.HasCameraDirection = lengthSquared > 0.000001f;
    receiver.DirectionToCamera = receiver.HasCameraDirection ? toCamera * rsqrt(lengthSquared) : 0.0f;
    float opticalDepth =
        AtmosphereDensityCommon(worldPos) * (1.0f - exp(-viewDistance * max(AtmosphereParams1.w, 0.0001f)));
    float transmittance = exp(-max(AtmosphereParams1.y, 0.0f) * opticalDepth);

    receiver.OpticalDepth = opticalDepth;
    receiver.Transmittance = transmittance;
    return receiver;
}

float3 ApplySurfaceAtmosphereReceiver(SurfaceAtmosphereReceiver receiver, float3 lightDir, float3 lightColor,
                                      inout float volumeScatter)
{
    [branch] if (AtmosphereParams0.x < 0.5f)
    {
        return lightColor;
    }

    const float3 viewToCamera = receiver.HasCameraDirection ? receiver.DirectionToCamera : -lightDir;
    const float opticalDepth = receiver.OpticalDepth;
    const float transmittance = receiver.Transmittance;
    float3 toLight = SafeNormalizeCommon(lightDir, float3(0.0f, 1.0f, 0.0f));
    // 修正：位相関数の角度は「光の進行方向（-toLight）」と「カメラへ向かう散乱方向」の内積。
    // 以前は符号が逆で、Mie の前方散乱ピークが太陽の反対側（地面の下の「月」の位置）に出ていた。
    float cosTheta = clamp(dot(-toLight, viewToCamera), -1.0f, 1.0f);

    float rayleighPhase = RayleighPhaseCommon(cosTheta);
    float miePhase = HenyeyGreensteinCommon(cosTheta, AtmosphereParams1.z);
    float3 rayleigh = AtmosphereColor0.rgb * max(AtmosphereParams0.y, 0.0f) * rayleighPhase;
    float3 mie = AtmosphereColor1.rgb * max(AtmosphereParams0.z, 0.0f) * miePhase;
    float3 inScatter = (rayleigh + mie) * opticalDepth * lightColor;

    float shaftStrength = max(AtmosphereColor0.a, 0.0f);
    volumeScatter += dot((rayleigh + mie) * opticalDepth, float3(0.299f, 0.587f, 0.114f)) * shaftStrength;
    return lightColor * transmittance + inScatter;
}

float3 ApplyAtmosphereToLightCommon(float3 worldPos, float3 lightDir, float3 lightColor, inout float volumeScatter)
{
    return ApplySurfaceAtmosphereReceiver(PrepareSurfaceAtmosphereReceiver(worldPos), lightDir, lightColor, volumeScatter);
}

float3 AtmosphereAmbientCommon(float3 worldPos, float3 lightDir)
{
    float atmosphereEnabled = step(0.5f, AtmosphereParams0.x);
    float upScatter = saturate(SafeNormalizeCommon(lightDir, float3(0.0f, 1.0f, 0.0f)).y * 0.5f + 0.5f);
    float density = AtmosphereDensityCommon(worldPos);
    return AtmosphereColor0.rgb * AtmosphereColor1.a * density * lerp(0.35f, 1.0f, upScatter) * atmosphereEnabled;
}

void ResolveSingleLightCommon(float3 worldPos, float4 lightDirectionData, float4 lightPositionTypeData,
                              float4 lightExtraData, out float3 lightDir, out float attenuation,
                              out float volumeScatter);

float3 AtmosphereSingleScatterFromDensityCommon(float sampleDensity, float3 viewToCamera, float3 lightDir,
                                                float3 lightColor)
{
    float3 toLight = SafeNormalizeCommon(lightDir, float3(0.0f, 1.0f, 0.0f));
    // 修正：位相関数の角度は「光の進行方向（-toLight）」と「カメラへ向かう散乱方向」の内積。
    // 以前は符号が逆で、Mie の前方散乱ピークが太陽の反対側（地面の下の「月」の位置）に出ていた。
    float cosTheta = clamp(dot(-toLight, viewToCamera), -1.0f, 1.0f);
    float rayleighPhase = RayleighPhaseCommon(cosTheta);
    float miePhase = HenyeyGreensteinCommon(cosTheta, AtmosphereParams1.z);
    float3 rayleigh = AtmosphereColor0.rgb * max(AtmosphereParams0.y, 0.0f) * rayleighPhase;
    float3 mie = AtmosphereColor1.rgb * max(AtmosphereParams0.z, 0.0f) * miePhase;
    return (rayleigh + mie) * sampleDensity * lightColor;
}

float3 AtmosphereSingleScatterCommon(float3 samplePos, float3 viewToCamera, float3 lightDir, float3 lightColor)
{
    return AtmosphereSingleScatterFromDensityCommon(AtmosphereDensityCommon(samplePos), viewToCamera, lightDir,
                                                    lightColor);
}

float SampleAtmosphereShadowMap(float3 worldPos, float3 lightDir, Texture2DArray<float> shadowMap,
                                SamplerComparisonState shadowSampler, float4x4 lightViewProjection,
                                float4 shadowMapParams, float shadowLayer)
{
#ifdef SHADER_RAYTRACING
    if (SceneRayFlags.x > 0.5f)
    {
        return 1.0f;
    }
#endif
    float3 l = SafeNormalizeCommon(lightDir, float3(0.0f, 1.0f, 0.0f));

    float4 lightClip = mul(float4(worldPos, 1.0f), lightViewProjection);
    float safeW = max(lightClip.w, 0.000001f);
    float3 lightNdc = lightClip.xyz / safeW;
    float2 shadowUv = float2(lightNdc.x * 0.5f + 0.5f, -lightNdc.y * 0.5f + 0.5f);

    float inBounds = (lightClip.w > 0.0f && shadowUv.x >= 0.0f && shadowUv.x <= 1.0f && shadowUv.y >= 0.0f &&
                      shadowUv.y <= 1.0f && lightNdc.z >= 0.0f && lightNdc.z <= 1.0f)
                         ? 1.0f
                         : 0.0f;

    float blur = saturate(AtmosphereCamera.w);
    float texelSize = shadowMapParams.x * (1.0f + blur * 4.0f);
    float bias = max(shadowMapParams.y, shadowMapParams.z);
    float currentDepth = lightNdc.z - bias;

    float visibility = 0.0f;
    [unroll] for (int y = -2; y <= 2; ++y)
    {
        [unroll] for (int x = -2; x <= 2; ++x)
        {
            float2 offset = float2((float)x, (float)y) * texelSize;
            visibility +=
                shadowMap.SampleCmpLevelZero(shadowSampler, float3(shadowUv + offset, shadowLayer), currentDepth);
        }
    }

    visibility /= 25.0f;
    float shadowStrength = saturate(abs(shadowMapParams.w));
    float outOfBoundsVisibility = 1.0f;
    return lerp(1.0f, lerp(outOfBoundsVisibility, visibility, inBounds), shadowStrength);
}

float SampleVirtualAtmosphereShadowMapCommon(float3 worldPos, Texture2DArray<float> shadowMap,
                                             SamplerComparisonState shadowSampler)
{
    int levelCount = clamp((int)round(VirtualShadowGlobal.y), 1, 4);
    float fineVisibility = 1.0f;
    float fineInterior = 1.0f;
    bool hasFine = false;
    [unroll] for (int level = 0; level < 4; ++level)
    {
        if (level >= levelCount)
        {
            break;
        }
        float4 clip = mul(float4(worldPos, 1.0f), VirtualShadowViewProjections[level]);
        if (clip.w <= 0.000001f)
        {
            continue;
        }
        float3 ndc = clip.xyz / clip.w;
        if (ndc.z < 0.0f || ndc.z > 1.0f)
        {
            continue;
        }
        float2 virtualUv = float2(ndc.x * 0.5f + 0.5f, -ndc.y * 0.5f + 0.5f);
        bool resident;
        int2 localPage;
        float2 physicalUv = VirtualShadowMapUvCommon(level, virtualUv, resident, localPage);
        if (!resident)
        {
            continue;
        }

        float4 params = VirtualShadowParams[level];
        float currentDepth = ndc.z - max(params.z, params.w) * (1.0f + level * 0.45f);
        float levelVisibility =
            shadowMap.SampleCmpLevelZero(shadowSampler, float3(physicalUv, max(params.x, 0.0f)), currentDepth);
        float levelInterior = VirtualShadowLevelInteriorCommon(level, virtualUv, worldPos);
        if (!hasFine)
        {
            fineVisibility = levelVisibility;
            fineInterior = levelInterior;
            hasFine = true;
            if (fineInterior >= 0.999f || level == levelCount - 1)
            {
                return fineVisibility;
            }
            continue;
        }
        return lerp(levelVisibility, fineVisibility, fineInterior);
    }
    return hasFine ? fineVisibility : 1.0f;
}

float SampleCascadedAtmosphereShadowMapCommon(float3 worldPos, Texture2DArray<float> shadowMap,
                                              SamplerComparisonState shadowSampler)
{
    int levelCount = clamp((int)round(VirtualShadowGlobal.y), 1, 4);
    float fineVisibility = 1.0f;
    float fineInterior = 1.0f;
    bool hasFine = false;
    [unroll] for (int level = 0; level < 4; ++level)
    {
        if (level >= levelCount)
        {
            break;
        }
        float4 clip = mul(float4(worldPos, 1.0f), VirtualShadowViewProjections[level]);
        if (clip.w <= 0.000001f)
        {
            continue;
        }
        float3 ndc = clip.xyz / clip.w;
        float2 uv = float2(ndc.x * 0.5f + 0.5f, -ndc.y * 0.5f + 0.5f);
        if (any(uv < 0.0f) || any(uv > 1.0f) || ndc.z < 0.0f || ndc.z > 1.0f)
        {
            continue;
        }

        float4 params = VirtualShadowParams[level];
        float levelVisibility = SampleAtmosphereShadowMap(
            worldPos, float3(0.0f, 1.0f, 0.0f), shadowMap, shadowSampler, VirtualShadowViewProjections[level],
            float4(params.y * ShadowWorldFilterScaleCommon(level), params.z, params.w, 1.0f), params.x);
        float levelInterior = CascadedShadowLevelInteriorCommon(level, uv, worldPos);
        if (!hasFine)
        {
            fineVisibility = levelVisibility;
            fineInterior = levelInterior;
            hasFine = true;
            if (fineInterior >= 0.999f || level == levelCount - 1)
            {
                return fineVisibility;
            }
            continue;
        }
        return lerp(levelVisibility, fineVisibility, fineInterior);
    }
    return hasFine ? fineVisibility : 1.0f;
}

float3 WorldToScreenUV(float3 worldPos);
float3 ReconstructPostProcessViewRayCommon(float2 uv);
float3 ReconstructPostProcessWorldPositionCommon(float2 uv, float depth);
bool ProjectWorldToScreenCommon(float3 worldPos, out float2 screenUv);
void ResolveSingleLightCommon(float3 worldPos, float4 lightDirectionData, float4 lightPositionTypeData,
                              float4 lightExtraData, out float3 lightDir, out float attenuation,
                              out float volumeScatter);

float ScreenSpaceShaftVisibilityCommon(float2 screenUv, float2 lightUv, Texture2D<float> depthTexture,
                                       SamplerState depthSampler)
{
    const int stepCount = 8;
    float occlusion = 0.0f;
    float weightSum = 0.0f;
    float blurScale = lerp(0.70f, 1.35f, saturate(AtmosphereCamera.w));
    float2 rayToLight = lightUv - screenUv;
    [unroll] for (int stepIndex = 0; stepIndex < stepCount; ++stepIndex)
    {
        float t = ((float)stepIndex + 1.0f) / ((float)stepCount + 1.0f);
        float sampleT = saturate(t * blurScale);
        float sampleDepth = depthTexture.SampleLevel(depthSampler, screenUv + rayToLight * sampleT, 0);
        float skyVisibility = (sampleDepth <= 0.0f ? 1.0f : 0.0f);
        float weight = 1.0f - sampleT * 0.55f;
        occlusion += skyVisibility * weight;
        weightSum += weight;
    }

    return lerp(0.35f, 1.0f, occlusion / max(weightSum, 0.0001f));
}

float3 RayMarchAtmosphereViewCommon(float3 worldPos, Texture2DArray<float> shadowMap,
                                    SamplerComparisonState shadowSampler, float4x4 lightViewProjection,
                                    float4 shadowMapParams)
{
    float atmosphereActive =
        step(0.5f, AtmosphereParams0.x) * step(0.0001f, AtmosphereColor0.a) * step(0.0001f, AtmosphereParams0.w);
#ifdef SHADER_POSTPROCESS
    float3 cameraPos = ReconstructPostProcessCameraOriginCommon(worldPos, AtmosphereCamera.xyz);
#else
    float3 cameraPos = SurfaceCameraOriginCommon(worldPos, AtmosphereCamera.xyz);
#endif
    float3 viewDelta = worldPos - cameraPos;
    float rawViewDistance = length(viewDelta);
    float validDistance = step(0.0001f, rawViewDistance);
    float viewDistance = clamp(rawViewDistance, 0.0001f, 80.0f);

    int stepCount = 50;
    float3 viewDir = viewDelta / max(rawViewDistance, 0.0001f);
    float3 viewToCamera = -viewDir;
    float stepLength = viewDistance / (float)max(stepCount, 1);
    float scaledStep = stepLength * max(AtmosphereParams1.w, 0.0001f);
    float transmittance = 1.0f;
    float3 result = float3(0.0f, 0.0f, 0.0f);
    int count = min((int)round(LightCount.x), 5);

    [loop] for (int stepIndex = 0; stepIndex < stepCount; ++stepIndex)
    {
        float t = ((float)stepIndex + 0.5f) / (float)stepCount;
        float3 samplePos = cameraPos + viewDir * viewDistance * t;
        float3 stepScatter = float3(0.0f, 0.0f, 0.0f);
        float sampleDensity = AtmosphereDensityCommon(samplePos);

        [loop] for (int lightIndex = 0; lightIndex < count; ++lightIndex)
        {
            float3 singleDir;
            float singleAttenuation;
            float singleVolume;
            ResolveSingleLightCommon(samplePos, LightDirections[lightIndex], LightPositionTypes[lightIndex],
                                     LightExtras[lightIndex], singleDir, singleAttenuation, singleVolume);
            float3 rawSingleColor =
                max(LightColors[lightIndex].rgb, float3(0.0f, 0.0f, 0.0f)) * max(LightColors[lightIndex].a, 0.0f);
            float3 singleColor = rawSingleColor * singleAttenuation;
            float shadowVisibility = 1.0f;
            if (LightShadowData[lightIndex].x >= -0.5f)
            {
                float4 perLightShadowParams = float4(LightShadowData[lightIndex].y, LightShadowData[lightIndex].z,
                                                     LightShadowData[lightIndex].w, 1.0f);
                shadowVisibility = SampleAtmosphereShadowMap(samplePos, singleDir, shadowMap, shadowSampler,
                                                             LightViewProjections[lightIndex], perLightShadowParams,
                                                             LightShadowData[lightIndex].x);
            }
#ifdef SHADER_RAYTRACING
            if (SceneRayFlags.x > 0.5f)
            {
                shadowVisibility = SceneShadowForLightCommon(lightIndex, samplePos, singleDir, singleDir);
            }
#endif
            float3 shadowedColor = singleColor * shadowVisibility;
            float localLight = step(0.5f, LightPositionTypes[lightIndex].w);
            float volumeVisibility = lerp(shadowVisibility, max(shadowVisibility, 0.45f), localLight);
            float3 volumeColor = rawSingleColor * sqrt(saturate(singleAttenuation)) * volumeVisibility;
            float volumeLight =
                step(2.5f, LightPositionTypes[lightIndex].w) * step(LightPositionTypes[lightIndex].w, 3.5f);
            float localVolumeStepBoost = lerp(1.0f, 0.35f / max(AtmosphereParams1.w, 0.0001f), localLight);
            float phase = saturate(
                HenyeyGreensteinCommon(clamp(dot(-singleDir, viewToCamera), -1.0f, 1.0f), AtmosphereParams1.z) * 6.0f);
            float shaftBoost = lerp(0.55f, 1.75f, phase) * lerp(1.0f, 2.35f, volumeLight);
            float3 singleAtmosphere =
                AtmosphereSingleScatterFromDensityCommon(sampleDensity, viewToCamera, singleDir, shadowedColor);
            stepScatter += singleAtmosphere * lerp(1.0f, 0.45f, volumeLight);
            stepScatter += volumeColor * singleVolume * sampleDensity * shaftBoost * localVolumeStepBoost *
                           lerp(0.22f, lerp(0.82f, 1.05f, volumeLight), localLight);
        }

        if (count <= 0)
        {
            float3 singleDir;
            float singleAttenuation;
            float singleVolume;
            ResolveSingleLightCommon(samplePos, LightDirection, LightPositionType, LightExtra, singleDir,
                                     singleAttenuation, singleVolume);
            float3 rawSingleColor = max(LightColor.rgb, float3(0.0f, 0.0f, 0.0f)) * max(LightColor.a, 0.0f);
            float3 singleColor = rawSingleColor * singleAttenuation;
            float shadowVisibility = SampleAtmosphereShadowMap(samplePos, singleDir, shadowMap, shadowSampler,
                                                               lightViewProjection, shadowMapParams, 0.0f);
            float3 shadowedColor = singleColor * shadowVisibility;
            float localLight = step(0.5f, LightPositionType.w);
            float volumeVisibility = lerp(shadowVisibility, max(shadowVisibility, 0.45f), localLight);
            float3 volumeColor = rawSingleColor * sqrt(saturate(singleAttenuation)) * volumeVisibility;
            float volumeLight = step(2.5f, LightPositionType.w) * step(LightPositionType.w, 3.5f);
            float localVolumeStepBoost = lerp(1.0f, 0.35f / max(AtmosphereParams1.w, 0.0001f), localLight);
            float phase = saturate(
                HenyeyGreensteinCommon(clamp(dot(-singleDir, viewToCamera), -1.0f, 1.0f), AtmosphereParams1.z) * 6.0f);
            float shaftBoost = lerp(0.55f, 1.75f, phase) * lerp(1.0f, 2.35f, volumeLight);
            float3 singleAtmosphere =
                AtmosphereSingleScatterFromDensityCommon(sampleDensity, viewToCamera, singleDir, shadowedColor);
            stepScatter += singleAtmosphere * lerp(1.0f, 0.45f, volumeLight);
            stepScatter += volumeColor * singleVolume * sampleDensity * shaftBoost * localVolumeStepBoost *
                           lerp(0.22f, lerp(0.82f, 1.05f, volumeLight), localLight);
        }

        result += stepScatter * transmittance * scaledStep;
        transmittance *= exp(-max(AtmosphereParams1.y, 0.0f) * sampleDensity * scaledStep);
        if (transmittance <= 0.01f)
        {
            break;
        }
    }

    return result * max(AtmosphereColor0.a, 0.0f) * atmosphereActive * validDistance;
}

float3 AtmosphereBackgroundCommon(float2 uv)
{
    float atmosphereEnabled = step(0.5f, AtmosphereParams0.x);
    float3 viewDir = SafeNormalizeCommon(float3((uv.x - 0.5f) * 1.45f, (0.5f - uv.y) * 0.9f + 0.25f, 1.0f),
                                         float3(0.0f, 0.2f, 1.0f));
    float3 lightDir = SafeNormalizeCommon(LightDirection.xyz, float3(0.0f, 1.0f, 0.0f));
    float3 lightColor = max(LightColor.rgb, float3(0.0f, 0.0f, 0.0f)) * max(LightColor.a, 0.0f);

    int count = min((int)round(LightCount.x), MAX_SHADER_LIGHTS);
    if (count > 0)
    {
        lightDir = SafeNormalizeCommon(LightDirections[0].xyz, lightDir);
        lightColor = max(LightColors[0].rgb, float3(0.0f, 0.0f, 0.0f)) * max(LightColors[0].a, 0.0f);
    }

    // 修正：AtmosphereGBufferPS / SkyAtmosphere と同じ向き（太陽の方向を見たときに前方散乱が最大）
    float cosTheta = clamp(dot(lightDir, viewDir), -1.0f, 1.0f);
    float rayleighPhase = RayleighPhaseCommon(cosTheta);
    float miePhase = HenyeyGreensteinCommon(cosTheta, AtmosphereParams1.z);
    float skyDensity = max(AtmosphereParams0.w, 0.0f) * lerp(1.15f, 0.35f, saturate(uv.y));
    float horizon = pow(saturate(1.0f - abs(uv.y - 0.55f) * 1.35f), 2.0f);
    float3 rayleigh = AtmosphereColor0.rgb * max(AtmosphereParams0.y, 0.0f) * rayleighPhase;
    float3 mie = AtmosphereColor1.rgb * max(AtmosphereParams0.z, 0.0f) * miePhase * (0.35f + horizon * 1.25f);
    return (rayleigh + mie) * lightColor * skyDensity * max(AtmosphereColor0.a, 0.0f) * atmosphereEnabled;
}

void ResolveSingleLightCommon(float3 worldPos, float4 lightDirectionData, float4 lightPositionTypeData,
                              float4 lightExtraData, out float3 lightDir, out float attenuation,
                              out float volumeScatter)
{
    int lightType = (int)round(lightPositionTypeData.w);
    float lightRange = max(lightDirectionData.w, 0.01f);
    lightDir = SafeNormalizeCommon(lightDirectionData.xyz, float3(0.0f, 1.0f, 0.0f));
    attenuation = 1.0f;
    volumeScatter = 0.0f;

    // The weather source is not an authored LightType. Legacy/unshadowed paths
    // must not turn an unknown kind into their default unit-attenuation light.
    if (lightType == 6)
    {
        attenuation = 0.0f;
        return;
    }

    if (lightType == 0)
    {
        float density = StageVolumeDensity(lightExtraData.z);
        volumeScatter = density * 0.025f;
        return;
    }

    if (lightType == 1 || lightType == 2 || lightType == 3)
    {
        float3 toLight = lightPositionTypeData.xyz - worldPos;
        float distanceSq = dot(toLight, toLight);
        // Point / Spot は有効半径外で減衰・散乱ともに厳密に 0 のため、正規化と指数関数を省略する。
        if (lightType != 3 && distanceSq >= lightRange * lightRange)
        {
            attenuation = 0.0f;
            return;
        }
        float distanceToLight = sqrt(distanceSq);
        if (distanceToLight > 0.000001f)
        {
            lightDir = toLight / distanceToLight;
        }
        float rangeFade = saturate(1.0f - distanceToLight / lightRange);
        attenuation = StageRangeAttenuation(distanceToLight, lightRange, lightExtraData.z);
        float density = StageVolumeDensity(lightExtraData.z);

        if (lightType == 1)
        {
            if (density > 0.00001f)
            {
                float radialGlow = pow(rangeFade, 2.2f);
                volumeScatter = radialGlow * density * 0.16f;
            }
            return;
        }

        float3 fromLight = float3(0.0f, -1.0f, 0.0f);
        if (distanceToLight > 0.000001f)
        {
            fromLight = -lightDir;
        }
        float3 spotForward = SafeNormalizeCommon(lightDirectionData.xyz, fromLight);

        if (lightType == 2)
        {
            float spotCos = dot(fromLight, spotForward);
            float spotMask = smoothstep(lightExtraData.y, lightExtraData.x, spotCos);
            attenuation *= spotMask;
            if (spotMask <= 0.0f || density <= 0.00001f)
            {
                return;
            }
            float3 fromLightOffset = -toLight;
            float axialDistance = max(dot(fromLightOffset, spotForward), 0.0f);
            float radialDistance = length(fromLightOffset - spotForward * axialDistance);
            float outerCos = clamp(lightExtraData.y, 0.001f, 0.999f);
            float outerSin = sqrt(saturate(1.0f - outerCos * outerCos));
            float outerTan = outerSin / outerCos;
            float coneRadius = max(axialDistance * outerTan, 0.001f);
            float coneRadialAlpha = saturate(radialDistance / coneRadius);
            float axialAlpha = saturate(axialDistance / lightRange);
            float coneBodyMask = exp(-coneRadialAlpha * coneRadialAlpha * 2.0f) * exp(-axialAlpha * 2.5f) * spotMask *
                                 step(0.0f, axialDistance);
            volumeScatter = coneBodyMask * density * 0.32f;
            return;
        }

        // lightType == 3（ボリュームライト）
        float volumeShape = saturate(lightExtraData.w);
        float3 fromLightOffset = -toLight;
        float axialDistance = dot(fromLightOffset, spotForward);
        float radialDistance = length(fromLightOffset - spotForward * axialDistance);
        float outerCos = clamp(lightExtraData.y, 0.001f, 0.999f);
        float outerSin = sqrt(saturate(1.0f - outerCos * outerCos));
        float outerTan = outerSin / outerCos;
        float coneEndRadius = max(lightRange * outerTan, 0.001f);
        float coneRootRadius = max(coneEndRadius * 0.04f, 0.05f);
        float coneRadiusSlope = max(coneEndRadius - coneRootRadius, 0.0f) / lightRange;
        float coneRadius = max(coneRootRadius + axialDistance * coneRadiusSlope, coneRootRadius);
        float cylinderRadius = max(coneEndRadius * 0.45f, 0.001f);

        float insideAxial = step(0.0f, axialDistance) * step(axialDistance, lightRange);
        float axialAlpha = saturate(axialDistance / lightRange);
        float coneRadialAlpha = radialDistance / coneRadius;
        float cylinderRadialAlpha = radialDistance / cylinderRadius;

        float coneEdge = 1.0f - smoothstep(0.78f, 1.0f, coneRadialAlpha);
        float cylinderEdge = 1.0f - smoothstep(0.78f, 1.0f, cylinderRadialAlpha);
        float endFade = 1.0f - smoothstep(0.72f, 1.0f, axialAlpha);

        float coneMask = exp(-coneRadialAlpha * coneRadialAlpha * 1.35f) * coneEdge * endFade * insideAxial;
        float cylinderMask =
            exp(-cylinderRadialAlpha * cylinderRadialAlpha * 1.7f) * cylinderEdge * endFade * insideAxial;

        float shapeMask = lerp(coneMask, cylinderMask, volumeShape);

        attenuation *= shapeMask;
        volumeScatter = shapeMask * density * 0.55f;
        return;
    }

    if (lightType == 5)
    {
        float3 offset = worldPos - lightPositionTypeData.xyz;
        float axial = StageCapsuleAxial(dot(offset, lightDir), lightExtraData.x);
        float3 toSource = lightDir * axial - offset;
        float distanceToSource = max(length(toSource) - max(lightExtraData.y, 0.0f), 0.0f);
        lightDir = SafeNormalizeCommon(toSource, lightDir);
        attenuation = StageRangeAttenuation(distanceToSource, lightRange, lightExtraData.z);
        return;
    }

    if (lightType == 4)
    {
        // 矩形面光源：非 PBR パス、影、GI、フォグでは中心点で近似する。
        // PBR の面では LTC で矩形全体を評価する（SurfaceLighting.hlsli）。
        float3 toLight = lightPositionTypeData.xyz - worldPos;
        float distanceSq = dot(toLight, toLight);
        if (distanceSq >= lightRange * lightRange)
        {
            attenuation = 0.0f;
            return;
        }
        float distanceToLight = sqrt(distanceSq);
        if (distanceToLight > 0.000001f)
        {
            lightDir = toLight / distanceToLight;
        }
        float3 emitNormal = SafeNormalizeCommon(lightDirectionData.xyz, float3(0.0f, -1.0f, 0.0f));
        float emitterCosine = saturate(dot(-lightDir, emitNormal));
        float area = max(lightExtraData.x, 0.01f) * max(lightExtraData.y, 0.01f);
        // 小さな光源は、総出力が同じ点光源として振る舞う。
        float areaFactor = 1.0f;
        if (lightExtraData.z >= 0.0f)
        {
            areaFactor = saturate(area);
        }
        attenuation = StageRangeAttenuation(distanceToLight, lightRange, lightExtraData.z) * emitterCosine * areaFactor;
        volumeScatter = 0.0f;
    }
}

void ResolveLightCommon(float3 worldPos, out float3 lightDir, out float attenuation, out float volumeScatter)
{
    ResolveSingleLightCommon(worldPos, LightDirection, LightPositionType, LightExtra, lightDir, attenuation,
                             volumeScatter);
}

void ResolveLightAggregate(float3 worldPos, float2 pixelPosition, out float3 lightDir, out float3 lightColor,
                           out float attenuation, out float volumeScatter, out float rangeBlend)
{
    lightDir = SafeNormalizeCommon(LightDirection.xyz, float3(0.0f, 1.0f, 0.0f));
    lightColor = max(LightColor.rgb, float3(0.0f, 0.0f, 0.0f)) * max(LightColor.a, 0.0f);
    attenuation = 1.0f;
    volumeScatter = 0.0f;
    rangeBlend = saturate((max(LightDirection.w, 1.0f) - 1.0f) / 7.0f);

    int count = min((int)round(LightCount.x), MAX_SHADER_LIGHTS);
    float3 dirSum = float3(0.0f, 0.0f, 0.0f);
    float3 colorSum = float3(0.0f, 0.0f, 0.0f);
    float weightSum = 0.0f;
    float maxAttenuation = 0.0f;
    float volumeSum = 0.0f;
    float rangeSum = 0.0f;

    bool useLightGrid = HasLightTileGridCommon();
    uint tileBase = useLightGrid ? LightTileBaseCommon(pixelPosition) : 0u;
    int iterationCount = useLightGrid ? min(MAX_LIGHTS_PER_TILE, max((int)round(LightCount.w), 1)) : count;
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
        if (lightIndex >= (uint)count || LightFlags[lightIndex].y < 0.5f || LightFlags[lightIndex].w >= 0.5f)
        {
            continue;
        }
        // キャラ専用ライト（照射チャンネル bit0 なし）は背景側の Forward に入れない（ToonLighting.hlsli と同じ符号化）
        if (LightIesProfiles[lightIndex].w >= 0.5f && (((uint)floor(LightIesProfiles[lightIndex].w)) & 1u) == 0u)
        {
            continue;
        }

        int i = (int)lightIndex;

        float3 singleDir;
        float singleAttenuation;
        float singleVolume;
        ResolveSingleLightCommon(worldPos, LightDirections[i], LightPositionTypes[i], LightExtras[i], singleDir,
                                 singleAttenuation, singleVolume);
        float lightIntensityValue = max(LightColors[i].a, 0.0f);
        if (singleAttenuation <= 0.000001f || lightIntensityValue <= 0.000001f)
        {
            continue;
        }

        float3 singleColor =
            max(LightColors[i].rgb, float3(0.0f, 0.0f, 0.0f)) * lightIntensityValue * singleAttenuation;
        singleColor *= SceneShadowForLightCommon(lightIndex, worldPos, float3(0.0f, 0.0f, 0.0f), singleDir);
        singleColor = ApplyAtmosphereToLightCommon(worldPos, singleDir, singleColor, singleVolume);
        float weight = max(dot(singleColor, float3(0.299f, 0.587f, 0.114f)), 0.0001f) * singleAttenuation;
        dirSum += singleDir * weight;
        colorSum += singleColor;
        weightSum += weight;
        maxAttenuation = max(maxAttenuation, singleAttenuation);
        volumeSum += singleVolume * lightIntensityValue;
        rangeSum += saturate((max(LightDirections[i].w, 1.0f) - 1.0f) / 7.0f) * weight;
    }

    if (count <= 0)
    {
        float legacyVolume = 0.0f;
        ResolveLightCommon(worldPos, lightDir, attenuation, legacyVolume);
        lightColor = max(LightColor.rgb, float3(0.0f, 0.0f, 0.0f)) * max(LightColor.a, 0.0f) * attenuation;
        lightColor = ApplyAtmosphereToLightCommon(worldPos, lightDir, lightColor, legacyVolume);
        volumeScatter = legacyVolume * max(LightColor.a, 0.0f);
        rangeBlend = saturate((max(LightDirection.w, 1.0f) - 1.0f) / 7.0f);
        return;
    }

    if (weightSum <= 0.000001f)
    {
        lightColor = float3(0.0f, 0.0f, 0.0f);
        attenuation = 0.0f;
        volumeScatter = 0.0f;
        rangeBlend = 0.0f;
        return;
    }

    lightDir = SafeNormalizeCommon(dirSum, SafeNormalizeCommon(LightDirection.xyz, float3(0.0f, 1.0f, 0.0f)));
    lightColor = colorSum + AtmosphereAmbientCommon(worldPos, lightDir);
    attenuation = saturate(maxAttenuation);
    volumeScatter = volumeSum;
    rangeBlend = saturate(rangeSum / weightSum);
}

struct MaterialPartShaderParams
{
    float4 Basic;
    float4 Base;
    float4 Shadow0;
    float4 Shadow1;
    float4 Highlight;
    float4 RimStyle;
    float4 RimLight;
    float4 Skin0;
    float4 Skin1;
};

#include "ProceduralTexture.hlsli"

cbuffer PBRParams : register(b2)
{
    float Metallic;
    float Roughness;
    float Fresnel;
    float NormalBlend;
    float NormalBias;
    float BaseSaturation;
    float BaseBrightness;
    float ShadowThreshold;
    float ShadowSoftness;
    float ShadowStrength;
    float MidStrength;
    float LitStrength;
    float RimStrength;
    float RimThreshold;
    float RimSoftness;
    float RimPower;
    float3 RimColor;
    float RimAlbedoBlend;
    float RimLightBlend;
    float SpecularStrength;
    float SpecularThreshold;
    float KawaiiBlend;
    float SkinScatterStrength;
    float SkinScatterWrap;
    float SkinBacklightStrength;
    float SkinRimScatterStrength;
    float SkinOilSpecularStrength;
    float SkinShadowScatter;
    float CastShadowThreshold;
    float CastShadowSoftness;
    float3 PBRPadding;
    float4 Transparent0;
    float4 Transparent1;
    MaterialPartShaderParams PartParams[15];
    float4 AssetBaseColor;
    float4 AssetSurface;
    float4 AssetEmission;
    uint4 AssetTextures;
    float4 AssetParallax;
    ProceduralTexture::Parameters AssetNoise[3]; // Base Color, Normal, Height. Width is enabled.
    // ライブトゥーンのマテリアルテクスチャ（ベクトル 190, 191。GPU Scene の 192 ベクトルにちょうど収まる）
    uint4 LiveToonTextures;       // x: Def, y: 顔陰影反転, z: 質感ランプ（テクスチャ表の番号、UINT_MAX で無効）, w: フラグ
    float4 LiveToonMaterialParams; // x: Def の強さ, y: 顔陰影反転の強さ, z: 質感ランプ（乗算）, w: 質感ランプ（加算）

    // 球面法線補間 (SNI) パラメータ: xyz = 球中心(ワールド空間), w = 半径（>0 で有効）
    float4 SniParams;
    // ライブトゥーン拡張（ベクトル 193, 194。LiveToonMaterial.hlsli: ApplyLiveToonMaterialTextures）
    uint4 LiveToonTextures2;  // x: シェードカラー, y: レイヤー（汗）, z: 陰影ランプのスロット | 質感ランプ行 << 8, w: フラグ
    float4 LiveToonParams2;   // x: シェードカラーの強さ, y: レイヤーのブレンド, z: リムマスクの効き, w: スペキュラマスクの効き
};

MaterialPartShaderParams ResolveMaterialPartParams(float materialPartId)
{
    int index = clamp((int)round(materialPartId), 0, 14);
    return PartParams[index];
}

#endif

#ifdef SHADER_2D

float3 SafeNormalizeCommon(float3 value, float3 fallback)
{
    float lenSq = dot(value, value);
    return (lenSq > 0.000001f) ? value * rsqrt(lenSq) : fallback;
}

float3 ApplyNormalMapCommon(float3 meshNormal, float3 worldPos, float2 texCoord, float3 tangentNormal)
{
    float3 n = SafeNormalizeCommon(meshNormal, float3(0.0f, 0.0f, -1.0f));
#ifdef SHADER_VISIBILITY_RESOLVE
    float3 dp1 = VisibilityWorldDx;
    float3 dp2 = VisibilityWorldDy;
    float2 duv1 = VisibilityUvDx;
    float2 duv2 = VisibilityUvDy;
#else
    float3 dp1 = ddx(worldPos);
    float3 dp2 = ddy(worldPos);
    float2 duv1 = ddx(texCoord);
    float2 duv2 = ddy(texCoord);
#endif

    float det = duv1.x * duv2.y - duv1.y * duv2.x;
    float useTbn = (abs(det) >= 0.0000000000000000001f) ? 1.0f : 0.0f;
    float invDet = rcp(lerp(1.0f, det, useTbn));
    float3 tangent = (dp1 * duv2.y - dp2 * duv1.y) * invDet;
    tangent = SafeNormalizeCommon(tangent - n * dot(n, tangent), float3(1.0f, 0.0f, 0.0f));
    float3 bitangent = SafeNormalizeCommon(cross(n, tangent), float3(0.0f, 1.0f, 0.0f));
    float3 mappedNormal =
        SafeNormalizeCommon(tangentNormal.x * tangent + tangentNormal.y * bitangent + tangentNormal.z * n, n);
    return SafeNormalizeCommon(lerp(n, mappedNormal, useTbn), n);
}

cbuffer ConstantBuffer2D : register(b0)
{
    float2 Offset;
    int UseTexture;
    float AspectRatio;
    float2 Scale;
    int UseNormalMap;
    int MaterialMode;
    int ShaderClass;
    float MaterialAlpha2D;
    float2 Padding2D;
};

struct VSInput2D
{
    float3 Position : POSITION;
    float4 Color : COLOR;
};

struct PSInput2D
{
    float4 Position : SV_POSITION;
    float3 Normal : NORMAL;
    float4 Color : COLOR;
    float2 TexCoord : TEXCOORD;
    float3 WorldPos : TEXCOORD1;
};

#endif

#ifdef SHADER_DEBUG_LINE

cbuffer cbModelDebugLine : register(b0)
{
    float4x4 World;
    float4x4 View;
    float4x4 Projection;
    int UseTexture;
};

struct VSInputDebugLine
{
    float3 Position : POSITION;
    float3 Normal : NORMAL;
    float2 TexCoord : TEXCOORD;
    float4 Color : COLOR;
};

struct PSInputDebugLine
{
    float4 Position : SV_POSITION;
    float4 Color : COLOR;
    float3 WorldPos : TEXCOORD0;
};

#endif

#if defined(SHADER_POSTPROCESS) || defined(SHADER_FORWARD_LIGHTING)

float3 ACESToneMap(float3 color)
{
    float a = 2.51f;
    float b = 0.03f;
    float c = 2.43f;
    float d = 0.59f;
    float e = 0.14f;
    color = saturate((color * (a * color + b)) / (color * (c * color + d) + e));
    return color;
}

#ifdef SHADER_FORWARD_LIGHTING
cbuffer PostProcessParams : register(b6)
#else
cbuffer PostProcessParams : register(b0)
#endif
{
    float4 Flags;
    float4 PPCameraPos;
    float4 HdrFlags;
    float4 BloomParams;
    float4x4 PPInvViewProjection;
    float4x4 PPViewProjection;
    float4 RaytracingFlags;
    float4 RaytracingSunDirection;
    // 描画品質の設定（renderquality.h）
    float4 GradeParams0; // トーンマッパー、コントラスト、彩度、自然な彩度
    float4 GradeParams1; // 色温度、色かぶり、AgX のパンチ、GT の黒の締まり（c）
    float4 GradeLift;
    float4 GradeGamma;
    float4 GradeGain;
    float4 LensParams0;    // ビネット、ビネットの滑らかさ、色収差（px）、フィルムグレイン
    float4 LensParams1;    // 時刻、フレーム、ディファード大気の全域中立フラグ、未使用
    float4 WeatherParams0; // 濡れ、水たまり、雪、雨
    float4 WeatherParams1; // 降雪、風の x、風の z、未使用
    float4 QualityFlags;   // エネルギー補償、面光源、OIT の有効フラグ、RT 屈折
    float4 QualityReserved; // GT トーンマッパー：P（最大輝度）、a（コントラスト）、m（線形の開始）、l（線形の長さ）
};

float3 ReconstructPostProcessViewRayCommon(float2 uv)
{
    return CameraRayDirection(uv, PPInvViewProjection);
}

float3 ReconstructPostProcessCameraOriginCommon(float3 worldPosition, float3 cameraPosition)
{
    return CameraRayOriginFromWorld(worldPosition, cameraPosition, PPInvViewProjection);
}

#include "ToneMapping.hlsli"

// 露出 → シーン基準の色調整 → トーンマッパー → ディスプレイ基準の色調整。
// 出力は線形のまま（スワップチェーンと sRGB 変換は変更しない）。
float3 ApplyHdrOutput(float3 color)
{
    float exposure = Flags.x;
    float enableToneMap = HdrFlags.y;
    if (exposure > 0.001f)
    {
        color *= exposure;
    }
    color = GradeSceneLinear(max(color, 0.0f));
    if (enableToneMap > 0.5f)
    {
        color = ApplyToneMapper(color);
        color = GradeDisplay(color);
    }
    return color;
}

struct PSInputPostProcess
{
    float4 Position : SV_POSITION;
    float2 TexCoord : TEXCOORD0;
};

float3 WorldToScreenUV(float3 worldPos)
{
    float4 clipPos = mul(float4(worldPos, 1.0f), PPViewProjection);
    clipPos.xyz /= max(abs(clipPos.w), 0.000001f);
    float2 screenUV = float2(clipPos.x * 0.5f + 0.5f, -clipPos.y * 0.5f + 0.5f);
    return float3(screenUV, clipPos.z);
}

bool ProjectWorldToScreenCommon(float3 worldPos, out float2 screenUv)
{
    float4 clipPos = mul(float4(worldPos, 1.0f), PPViewProjection);
    if (clipPos.w <= 0.000001f)
    {
        screenUv = float2(0.0f, 0.0f);
        return false;
    }

    float3 ndc = clipPos.xyz / clipPos.w;
    screenUv = float2(ndc.x * 0.5f + 0.5f, -ndc.y * 0.5f + 0.5f);
    return ndc.z >= 0.0f && ndc.z <= 1.0f;
}

float3 ScreenSpaceRayMarch(float3 origin, float3 direction, Texture2D<float> depthTex, SamplerState depthSampler)
{
    const float maxDist = 15.0f;
    const int maxSteps = 64;
    const int refineSteps = 6;
    const float stepSize = maxDist / (float)maxSteps;

    float previousT = 0.0f;
    float previousDepthDiff = -1.0f;
    bool hasFrontSample = false;

    [loop] for (int i = 1; i <= maxSteps; ++i)
    {
        float currentT = stepSize * (float)i;
        float3 rayPos = origin + direction * currentT;
        float4 clipPos = mul(float4(rayPos, 1.0f), PPViewProjection);
        if (clipPos.w <= 0.000001f)
        {
            break;
        }

        float3 rayNdc = clipPos.xyz / clipPos.w;
        float3 rayUVZ = float3(rayNdc.x * 0.5f + 0.5f, -rayNdc.y * 0.5f + 0.5f, rayNdc.z);

        if (rayUVZ.x < 0.0f || rayUVZ.x > 1.0f || rayUVZ.y < 0.0f || rayUVZ.y > 1.0f)
        {
            break;
        }

        if (rayUVZ.z < 0.0f || rayUVZ.z > 1.0f)
        {
            break;
        }

        float sceneDepth = depthTex.SampleLevel(depthSampler, rayUVZ.xy, 0).r;
        if (sceneDepth <= 0.0f)
        {
            previousT = currentT;
            continue;
        }

        float depthDiff = sceneDepth - rayUVZ.z;
        if (depthDiff <= 0.0f)
        {
            hasFrontSample = true;
            previousT = currentT;
            previousDepthDiff = depthDiff;
            continue;
        }

        if (hasFrontSample && previousDepthDiff <= 0.0f)
        {
            float lowT = previousT;
            float highT = currentT;

            [unroll] for (int refine = 0; refine < refineSteps; ++refine)
            {
                float midT = (lowT + highT) * 0.5f;
                float3 midPos = origin + direction * midT;
                float4 midClip = mul(float4(midPos, 1.0f), PPViewProjection);
                float3 midNdc = midClip.xyz / max(midClip.w, 0.000001f);
                float2 midUv = float2(midNdc.x * 0.5f + 0.5f, -midNdc.y * 0.5f + 0.5f);
                float midSceneDepth = depthTex.SampleLevel(depthSampler, midUv, 0).r;

                if (midNdc.z < midSceneDepth)
                {
                    highT = midT;
                }
                else
                {
                    lowT = midT;
                }
            }

            float hitT = (lowT + highT) * 0.5f;
            float3 hitPos = origin + direction * hitT;
            float4 hitClip = mul(float4(hitPos, 1.0f), PPViewProjection);
            float3 hitNdc = hitClip.xyz / max(hitClip.w, 0.000001f);
            float2 hitUv = float2(hitNdc.x * 0.5f + 0.5f, -hitNdc.y * 0.5f + 0.5f);
            return float3(hitUv, hitT);
        }

        previousT = currentT;
        previousDepthDiff = depthDiff;
    }

    return float3(-1.0f, -1.0f, -1.0f);
}

float3 ReconstructPostProcessWorldPositionCommon(float2 uv, float depth)
{
    float2 ndc = uv * float2(2.0f, -2.0f) + float2(-1.0f, 1.0f);
    float4 world = mul(float4(ndc, depth, 1.0f), PPInvViewProjection);
    return world.xyz / max(abs(world.w), 1.0e-20f);
}

#endif

// ---------------------------------------------------------------------------------------------
// マテリアルテクスチャの Mip LOD バイアス（時間方向アップスケール用）
//   - 暗黙微分の Sample は SampleBias で、明示勾配の SampleGrad は勾配を 2^bias 倍して同じ効果にする
//     （SampleGrad は命令側のバイアスを受け付けないため）。
//   - 影・半透明の深度剥離など、表示解像度と関係ないパスは RP_NO_MATERIAL_MIP_BIAS で無効にする。
//   - 暗黙微分が無いコンピュート（Visibility 解決以外）では使わないこと。
// ---------------------------------------------------------------------------------------------
// GPU 駆動のルートシグネチャは POM_LIGHT_CBV を定義したシェーダーだけ b1 を持つ（MaterialSurface.hlsli と同じ規則）。
#if defined(RP_HAS_TEXTURE_SAMPLING_PARAMS) && !defined(RP_NO_MATERIAL_MIP_BIAS) &&                                    \
    (!defined(SHADER_GPU_DRIVEN) || defined(POM_LIGHT_CBV))
#define RP_MATERIAL_MIP_BIAS_ACTIVE 1
#endif

float MaterialMipBiasCommon()
{
#ifdef RP_MATERIAL_MIP_BIAS_ACTIVE
    float bias = TextureSamplingParams.x;
    return isfinite(bias) ? clamp(bias, -3.0f, 1.0f) : 0.0f;
#else
    return 0.0f;
#endif
}

// ---------------------------------------------------------------------------------------------
// 浅い角度の足跡の安定化（TextureSamplingParams.zw = 異方性比の開始・終了。終了 <= 開始で無効）
//   浅い角度では画素の足跡が UV 上で細長い楕円になる。負のバイアスは「ジッターの積み重ねで細部を復元する」前提だが、
//   浅い角度は再投影の誤差が大きく履歴が当てにならないので、長軸方向は毎フレーム単独で帯域制限しておく必要がある。
//   そこで負のバイアスを楕円の軸ごとに分ける：
//     短軸（画面上で面を横切る方向）… バイアスをそのまま掛ける（シャープさを保つ）
//     長軸（奥へ向かう圧縮方向）    … 異方性比に応じてバイアスを 0（内部解像度の正しいフィルタ）へ戻す
//   ハードウェアの異方性フィルタ（静的サンプラーは最大 16 倍）に収まらない足跡は、長軸に沿って分割して
//   複数回読む（最大 kMaterialFootprintMaxTaps 回）。難しい画素にだけサンプルを足す「逆の可変レート」。
//   どれも現在フレームのサンプリングだけを変えるので、TSR の履歴（ゴースト）には影響しない。
// ---------------------------------------------------------------------------------------------
static const float kMaterialSamplerMaxAnisotropy = 16.0f; // マテリアル用の静的サンプラー（s0）の MaxAnisotropy
static const uint kMaterialFootprintMaxTaps = 4u;

float2 MaterialFootprintStabilizationRange()
{
#ifdef RP_MATERIAL_MIP_BIAS_ACTIVE
    float2 range = TextureSamplingParams.zw;
    return all(isfinite(range)) ? range : float2(0.0f, 0.0f);
#else
    return float2(0.0f, 0.0f);
#endif
}

// UV 足跡の楕円（画面の 1 画素 → UV の線形写像 J = [uvDx uvDy]）。
//   majorAxis：長軸の単位方向、majorLength / minorLength：半軸ではなく 1 画素ぶんの長さ（特異値）
struct MaterialFootprint
{
    float2 MajorAxis;
    float MajorLength;
    float MinorLength;
};

MaterialFootprint AnalyzeMaterialFootprint(float2 uvDx, float2 uvDy)
{
    // J J^T = [[p, q], [q, r]] の固有値が特異値の 2 乗。短軸は |det J| / 長軸で求め、桁落ちを避ける。
    const float p = uvDx.x * uvDx.x + uvDy.x * uvDy.x;
    const float q = uvDx.x * uvDx.y + uvDy.x * uvDy.y;
    const float r = uvDx.y * uvDx.y + uvDy.y * uvDy.y;
    const float halfDifference = 0.5f * (p - r);
    const float majorSquared = 0.5f * (p + r) + sqrt(halfDifference * halfDifference + q * q);
    const float determinant = abs(uvDx.x * uvDy.y - uvDx.y * uvDy.x);

    MaterialFootprint footprint;
    footprint.MajorLength = sqrt(max(majorSquared, 0.0f));
    footprint.MinorLength = footprint.MajorLength > 0.0f ? determinant / footprint.MajorLength : 0.0f;
    // 固有ベクトルは 2 通りの式のうち、成分の大きい方を使う（q ≈ 0 の軸平行な足跡でも安定させる）。
    const float2 fromRow0 = float2(q, majorSquared - p);
    const float2 fromRow1 = float2(majorSquared - r, q);
    const float2 axis = dot(fromRow0, fromRow0) > dot(fromRow1, fromRow1) ? fromRow0 : fromRow1;
    const float axisLengthSquared = dot(axis, axis);
    footprint.MajorAxis = axisLengthSquared > 1.0e-30f ? axis * rsqrt(axisLengthSquared) : float2(1.0f, 0.0f);
    return footprint;
}

// 勾配の長軸成分だけを majorScale 倍、それ以外を minorScale 倍する。
float2 ScaleFootprintGradient(float2 gradient, float2 majorAxis, float minorScale, float majorScale)
{
    return gradient * minorScale + majorAxis * (dot(gradient, majorAxis) * (majorScale - minorScale));
}

float4 SampleMaterialFootprintCommon(Texture2D source, SamplerState samplerState, float2 uv, float2 uvDx, float2 uvDy,
                                     float bias, out bool handled)
{
    handled = false;
    const float2 range = MaterialFootprintStabilizationRange();
    if (bias >= 0.0f || range.y <= range.x)
    {
        return 0;
    }
    const MaterialFootprint footprint = AnalyzeMaterialFootprint(uvDx, uvDy);
    if (!(footprint.MinorLength > 0.0f) || !isfinite(footprint.MajorLength))
    {
        return 0; // 退化した足跡（面と平行な視線など）は従来どおり
    }
    const float anisotropy = footprint.MajorLength / footprint.MinorLength;
    const float stabilization = smoothstep(range.x, range.y, anisotropy);
    if (stabilization <= 0.0f)
    {
        return 0;
    }
    handled = true;

    const float minorScale = exp2(bias);
    // 長軸方向に読み込む UV の総延長（1 画素の長軸の長さ × 長軸側のバイアス）
    const float majorSpan = footprint.MajorLength * exp2(bias * (1.0f - stabilization));
    // 1 回の読み込みでハードウェアの異方性に収まる長軸の長さ。超えた分だけ長軸に沿って分割する。
    const float minorFiltered = footprint.MinorLength * minorScale;
    const float tapLimit = minorFiltered * kMaterialSamplerMaxAnisotropy;
    const uint taps = (uint)clamp(ceil(majorSpan / max(tapLimit, 1.0e-30f)), 1.0f, (float)kMaterialFootprintMaxTaps);
    const float tapSpan = majorSpan / taps;
    const float majorScale = tapSpan / footprint.MajorLength;
    const float2 tapDx = ScaleFootprintGradient(uvDx, footprint.MajorAxis, minorScale, majorScale);
    const float2 tapDy = ScaleFootprintGradient(uvDy, footprint.MajorAxis, minorScale, majorScale);

    float4 sum = 0;
    [loop] for (uint tap = 0; tap < taps; ++tap)
    {
        // 総延長を taps 等分した区間の中心（1 回のときは中心そのもの）
        const float offset = ((tap + 0.5f) / taps - 0.5f) * majorSpan;
        sum += source.SampleGrad(samplerState, uv + footprint.MajorAxis * offset, tapDx, tapDy);
    }
    return sum / taps;
}

float4 SampleMaterialBiasCommon(Texture2D source, SamplerState samplerState, float2 uv)
{
#ifdef RP_MATERIAL_MIP_BIAS_ACTIVE
    const float bias = MaterialMipBiasCommon();
    // 微分は分岐の外で取る（足跡の判定は画素ごとに分かれる）
    const float2 uvDx = ddx(uv);
    const float2 uvDy = ddy(uv);
    bool handled;
    const float4 stabilized = SampleMaterialFootprintCommon(source, samplerState, uv, uvDx, uvDy, bias, handled);
    if (handled)
    {
        return stabilized;
    }
    return source.SampleBias(samplerState, uv, bias);
#else
    return source.Sample(samplerState, uv);
#endif
}

float4 SampleMaterialGradCommon(Texture2D source, SamplerState samplerState, float2 uv, float2 uvDx, float2 uvDy)
{
    const float bias = MaterialMipBiasCommon();
    bool handled;
    const float4 stabilized = SampleMaterialFootprintCommon(source, samplerState, uv, uvDx, uvDy, bias, handled);
    if (handled)
    {
        return stabilized;
    }
    float scale = exp2(bias);
    return source.SampleGrad(samplerState, uv, uvDx * scale, uvDy * scale);
}




