#define SHADER_POSTPROCESS
#define SHADER_3D
#define SHADER_RAYTRACING
#define SKY_COMPUTE
#include "ClusterPrimitive.hlsli"
#include "common.hlsl"
#include "PbrMicrofacet.hlsli"
#include "ToonLighting.hlsli"
// 大気 LUT の物理的な空（ルート引数 13、space6、クランプサンプラー s1）。
#define SKY_LUT 1
#define SKY_LUT_SCATTER_REGISTER t0, space6
#define SKY_LUT_TRANSMISSION_REGISTER t1, space6
#define SKY_LUT_SAMPLER_REGISTER s1
#include "SkyAtmosphere.hlsli"
#include "CloudPanorama.hlsli"
#define CLOUD_SUN_VOLUME_REGISTER t37
#include "CloudMedium.hlsli"
#include "HeightFog.hlsli"
#include "ReflectionMedia.hlsli"
// 雲のパノラマ（ルート引数 26、t2 space6）。前フレームの CloudRenderer::Render が作る。
// 雲が無効の間は null SRV（0 = 雲なし）が入る。
Texture2D<float4> CloudPanoramaTexture : register(t2, space6);
#if USE_NRD
#include "../../External/NRD/sdk/Shaders/NRD.hlsli"
#endif

#include "RayTelemetry.hlsli"
#include "Rtxdi/GI/ReSTIRGIParameters.h"
// SDK storage helpers are unused: the engine retains its byte-address layout.
// DXC strips this unreferenced resource and the SDK storage helpers from each entry point.
#define RTXDI_GI_RESERVOIR_BUFFER RtxdiGiUnusedStorage
#define RTXDI_ENABLE_STORE_RESERVOIR 0
RWStructuredBuffer<RTXDI_PackedGIReservoir> RtxdiGiUnusedStorage : register(u2, space8);
#include "Rtxdi/GI/Reservoir.hlsli"
#include "ProceduralTexture.hlsli"
Texture2D<float> ReflectionDepth : register(t1);
Texture2D<float4> ReflectionNormal : register(t2);
Texture2D<float4> ReflectionMaterial : register(t3);
Texture2D<float4> FilteredRadiance : register(t4);
ByteAddressBuffer SceneVertices[] : register(t0, space1);
ByteAddressBuffer SceneIndices[] : register(t0, space2);
Texture2D<float4> SceneTextures[] : register(t0, space3);
Texture2D<float4> EmissionTextures[] : register(t0, space4);
Texture2D<float4> HeightTextures[] : register(t0, space12); // POM の高さマップ（Surface.z != 0 のメッシュのみ）
StructuredBuffer<uint> EmissiveMeshes : register(t6);
SamplerState MaterialSampler : register(s0);
RWTexture2D<float4> NoisyRadiance : register(u0);
RWTexture2D<float4> ReflectionRadiance : register(u1);

struct ReflectionGeometry
{
    float4x4 World;
    float4x4 NormalToWorld;
    uint4 Layout;    // 頂点ストライド、インデックス形式（0/16/32）、頂点オフセット、インデックスオフセット
    float4 Material; // 粗さ、金属度、テクスチャの有効フラグ、POM の深さ（UV 単位）
    float4 BaseColor;
    float4 Emission;
    uint4 Surface; // 三角形数、発光テクスチャの有無、高さマップの有無、マテリアルアセット
    ProceduralTexture::Parameters Noise[3];
    float4 NoiseSurface; // x: normal scale, y: dielectric F0 (same as GBuffer material.b)
    // マテリアルグラフの描画時評価（ラスターと同じ VM をヒット点で評価する）。
    // x = プログラムのテクスチャ表の番号 + 1（0 = なし）、y = オブジェクトの乱数の種、z = 種の有無
    uint4 Graph;
    float4 GraphBoundsCenter;  // ローカルの範囲の中心
    float4 GraphBoundsExtents; // ローカルの範囲の半径（0 = 不明）
};

StructuredBuffer<ReflectionGeometry> ReflectionMeshes : register(t0);

struct ReflectionLight
{
    float4 Direction, Color, PositionType, Extras;
    uint4 Flags; // x: casts geometry shadows, y: scene Sun, z: asuint(packed channels/specular)
};

// Match AccumulateSurfaceLight on the Sun-to-hit segment only. Geometry
// visibility is sampled separately, and camera fog belongs to the primary path.
float ReflectionLightTransmission(uint isSun, float3 position, float3 direction)
{
    [branch] if (isSun == 0u)
        return 1.0f;
    return CloudSunVisibility(position) * HeightFogLightTransmittance(position, direction);
}

StructuredBuffer<ReflectionLight> ReflectionLights : register(t5);

cbuffer ReflectionConstants : register(b6)
{
    float4x4 ReflectionInvViewProjection;
    float4x4 ReflectionView;
    float4x4 ReflectionViewProjection;
    float4 ReflectionCamera;
    uint4 ReflectionExtent;  // 幅、高さ、シーケンス、ライト数
    float4 GiParameters;     // 距離、強度、チェッカーボードの有効フラグ、発光メッシュ数
    float4 CacheParameters;  // 有効フラグ、基本セルサイズ（m）、容量、履歴の最大フレーム数
    float4 ReSTIRParameters; // 有効フラグ、時間方向の最大 M、空間サンプル数、空間半径（px）
    float4x4 AdaptivePreviousViewProjection;
    float4 AdaptiveSampling;
    uint4 ReSTIRState; // history valid, reservoir width (traced columns), spatial visibility, 反射レイの粗さ上限 × 1000
    float4 ReflectionStability; // w: NRD specular guide without adaptive replay
    float4 SharcPreviousCamera;
    float4 ReflectionCloudParallax; // x = 雲の代表高度（ワールド）、y = 有効フラグ
};

// 雲のパノラマはカメラ位置から見た方向で作ってある。反射レイの始点（水面など）はカメラから離れているので、
// 方向だけで引くと雲が実際と違う位置・形で映る。雲の代表高度でレイと交わる点を求め、
// カメラからその点への方向で引き直す（パノラマの視差補正）。
float3 CloudPanoramaLookupDirection(float3 origin, float3 direction)
{
    const float cloudHeight = ReflectionCloudParallax.x;
    const bool upward = direction.y > 1e-4f;
    const bool belowClouds = origin.y < cloudHeight && ReflectionCamera.y < cloudHeight;
    if (ReflectionCloudParallax.y < 0.5f || !upward || !belowClouds)
    {
        return direction;
    }
    const float distanceToClouds = (cloudHeight - origin.y) / direction.y;
    const float3 cloudPoint = origin + direction * distanceToClouds;
    return normalize(cloudPoint - ReflectionCamera.xyz);
}

// 物理的な空に、レイマーチの雲を重ねる（CloudPanorama.hlsli を参照）。
// 太陽と月の円盤も雲の透過率で隠れるので、空の評価の後に掛ける。
float3 AddReflectionClouds(float3 origin, float3 direction, float3 skyRadiance)
{
    const float3 lookup = CloudPanoramaLookupDirection(origin, direction);
    const float4 cloud = CloudPanoramaTexture.SampleLevel(SkyLutSampler, CloudPanoramaUv(lookup), 0);
    return skyRadiance * saturate(1.0f - cloud.a) + max(cloud.rgb, 0.0f);
}

// Use the same Sun and intensity as the primary fog, even when the list of
// hit lights was truncated or reordered. No per-ray scan of that list.
float3 ReflectionSunIrradiance()
{
    const int index = CloudSunIndex();
    if (index < 0)
        return 0.0f;
    return max(LightColors[index].rgb, 0.0f) * max(LightColors[index].a, 0.0f);
}

float ReflectionCameraDistance(float3 position)
{
    float3 origin = CameraRayOriginFromWorld(position, ReflectionCamera.xyz, ReflectionInvViewProjection);
    return length(position - origin);
}

// The panorama already contains distant height fog on its cloud contribution.
// Fog the background behind it first, then the remaining near segment over
// both layers. Share one lighting estimate and never fog a blocked sky query.
float3 ApplyReflectionSkyMedia(float3 origin, float3 direction, float cameraDistance, float3 sky)
{
    const float3 sun = ReflectionSunIrradiance();
    const float distance = ReflectionSkyFogDistance(cameraDistance);
    const float nearLength = min(distance, max(HeightFogParams4.z - cameraDistance, 0.0f));
    const float nearT = ReflectionHeightFogTransmittance(origin, direction, nearLength, cameraDistance);
    const float farT = ReflectionHeightFogTransmittance(origin + direction * nearLength, direction,
                                                        distance - nearLength, cameraDistance + nearLength);
    float3 source = 0.0f;
    [branch] if (nearT < 1.0f || farT < 1.0f)
        source = ReflectionHeightFogSource(origin, direction, distance, sun);
    sky = AddReflectionClouds(origin, direction, sky * farT + source * (1.0f - farT));
    sky = sky * nearT + source * (1.0f - nearT);
    return ApplyReflectionSkyAtmosphere(origin, direction, cameraDistance, sun, sky);
}

// ---- マテリアルグラフの描画時評価（ラスターの MaterialSurface と同じ VM）
// 反射の二次ヒットでは、焼いた UV テクスチャではなくヒット点の 3D 位置・法線・時刻でグラフを評価する。
// 焼いたテクスチャは平面（UV）上で評価した値なので、ソリッドテクスチャ / オブジェクト空間の模様や
// 時間で動く模様が、実際の表面と違う形・速さで映っていた。
// プログラムとグラフが読むテクスチャは、ラスターと同じ番号（テクスチャ表の番号）で space13 の表から読む。
#define MATERIAL_TEXTURE_HEAP_INCLUDED
#define REFLECTION_MATERIAL_TEXTURE_COUNT 512u
Texture2D ReflectionMaterialTextures[REFLECTION_MATERIAL_TEXTURE_COUNT] : register(t0, space13);
Texture2D LoadMaterialTexture(uint index)
{
    return ReflectionMaterialTextures[NonUniformResourceIndex(min(index, REFLECTION_MATERIAL_TEXTURE_COUNT - 1u))];
}
// 反射の二次ヒットは b0（View / Projection）を持たないので、主カメラの行列を使う。
// 視線方向は呼び出し側が置く仮想カメラ（反射レイを逆にたどった位置）から求める。
#define MG_VM_STANDALONE
#define MG_VM_VIEW_MATRIX ReflectionView
#define MG_VM_CLIP_POSITION(worldPos) mul(float4((worldPos), 1), ReflectionViewProjection)
#define MG_VM_VIEW_DIRECTION(worldPos, cameraPos) normalize((cameraPos) - (worldPos) + 1e-20f)
#include "MaterialGraphVM.hlsli"

#include "../../source/rendering/stablesampling.h"
#include "Stbn.hlsli"
// Screen depth includes POM (< 0, view-ray return) or terrain displacement lift (> 1, normal lift).
float3 ReflectionMeshPositionFromNormalAlpha(float3 position, float3 normal, float normalAlpha)
{
    if (normalAlpha < 0.0f)
    {
        return position + CameraViewDirection(position, ReflectionCamera.xyz, ReflectionInvViewProjection) * (-normalAlpha);
    }
    if (normalAlpha > 1.0f)
    {
        return position + normal * (normalAlpha - 1.0f);
    }
    return position;
}

float3 ReflectionMeshPosition(float3 position, uint2 pixel)
{
    const float4 normalSample = ReflectionNormal.Load(int3(pixel, 0));
    const float3 normal = normalize(normalSample.xyz * 2.0f - 1.0f);
    return ReflectionMeshPositionFromNormalAlpha(position, normal, normalSample.a);
}

float FastPow32(float value)
{
    float x2 = value * value;
    float x4 = x2 * x2;
    float x8 = x4 * x4;
    float x16 = x8 * x8;
    return x16 * x16;
}

#include "../../source/rendering/giresampling.h"
#include "LumenSurfaceCache.hlsli"

Texture2D<float4> AdaptiveRadiance : register(t0, space10);
Texture2D<float4> AdaptiveGuide : register(t1, space10);
RWTexture2D<float4> AdaptiveGuideOut : register(u0, space10);

// ---------------------------------------------------------------------------------------------
// ReSTIR GI（Ouyang ほか 2021）：二次反射に対する重要度の再サンプリング。
// 追跡した各ピクセルはリザーバーを格納する（サンプル点、法線、出射放射輝度、重み W、
// 信頼度 M、再利用の検証用の可視点の深度と法線）。
// 時間パス：前フレームの再投影済みリザーバー（履歴）を統合する。
// 空間パス：立体角変化のヤコビアンと、任意の可視性レイで近傍 k 個を統合し、
// デノイザー用の最終放射照度を書き込む。
// リザーバーは追跡解像度に置く（NRD 有効時はチェッカーボードの列を詰める）。
// ---------------------------------------------------------------------------------------------
uint ReflectionHash(uint value)
{
    value ^= value >> 16;
    value *= 0x7feb352du;
    value ^= value >> 15;
    value *= 0x846ca68bu;
    return value ^ (value >> 16);
}

RWByteAddressBuffer ReservoirCurrent : register(u0, space8);
RWByteAddressBuffer ReservoirHistory : register(u1, space8);
Texture2D<float4> GiVelocity : register(t0, space8);

struct GiReservoir
{
    float3 Position;    // 二次ヒット（空のサンプルではレイ上の遠点）
    float3 Normal;      // 二次ヒットの法線（空では -ray）
    float3 Radiance;    // サンプルから可視点へ向かう出射放射輝度
    float W;            // 不偏な寄与の重み
    float M;            // 信頼度
    float VisibleDepth; // リザーバーを生成・保持するピクセルの線形ビュー深度
    float3 VisibleNormal;
};

RTXDI_GIReservoir ToRtxdiGi(GiReservoir source)
{
    RTXDI_GIReservoir reservoir = RTXDI_EmptyGIReservoir();
    reservoir.position = source.Position;
    reservoir.normal = source.Normal;
    reservoir.radiance = source.Radiance;
    reservoir.weightSum = source.W;
    reservoir.M = uint(source.M);
    return reservoir;
}

GiReservoir FromRtxdiGi(RTXDI_GIReservoir reservoir, GiReservoir surface)
{
    surface.Position = reservoir.position;
    surface.Normal = reservoir.normal;
    surface.Radiance = reservoir.radiance;
    surface.W = reservoir.weightSum;
    surface.M = float(reservoir.M);
    return surface;
}

// ベクトル条件式を使わず成分ごとの符号を求める（HLSL 2021 ではベクトル条件式が無効）。
float2 OctSign(float2 v)
{
    return step(0.0f, v) * 2.0f - 1.0f;
}

uint PackOctahedral16(float3 n)
{
    n /= max(abs(n.x) + abs(n.y) + abs(n.z), 0.000001f);
    float2 e = n.xy;
    if (n.z < 0.0f)
    {
        e = (1.0f - abs(n.yx)) * OctSign(n.xy);
    }
    uint2 q = (uint2)round(saturate(e * 0.5f + 0.5f) * 65535.0f);
    return q.x | (q.y << 16);
}

float3 UnpackOctahedral16(uint packed)
{
    float2 e = float2(packed & 0xffffu, packed >> 16) / 65535.0f * 2.0f - 1.0f;
    float3 n = float3(e, 1.0f - abs(e.x) - abs(e.y));
    if (n.z < 0.0f)
    {
        n.xy = (1.0f - abs(n.yx)) * OctSign(n.xy);
    }
    return normalize(n);
}

uint PackOctahedral8(float3 n)
{
    n /= max(abs(n.x) + abs(n.y) + abs(n.z), 0.000001f);
    float2 e = n.xy;
    if (n.z < 0.0f)
    {
        e = (1.0f - abs(n.yx)) * OctSign(n.xy);
    }
    uint2 q = (uint2)round(saturate(e * 0.5f + 0.5f) * 255.0f);
    return q.x | (q.y << 8);
}

float3 UnpackOctahedral8(uint packed)
{
    float2 e = float2(packed & 0xffu, (packed >> 8) & 0xffu) / 255.0f * 2.0f - 1.0f;
    float3 n = float3(e, 1.0f - abs(e.x) - abs(e.y));
    if (n.z < 0.0f)
    {
        n.xy = (1.0f - abs(n.yx)) * OctSign(n.xy);
    }
    return normalize(n);
}

void StoreReservoir(RWByteAddressBuffer buffer, uint index, GiReservoir r)
{
    uint4 a = uint4(asuint(r.Position), PackOctahedral16(r.Normal));
    uint4 b =
        uint4(f32tof16(r.Radiance.r) | (f32tof16(r.Radiance.g) << 16), f32tof16(r.Radiance.b) | (f32tof16(r.M) << 16),
              asuint(r.W), f32tof16(r.VisibleDepth) | (PackOctahedral8(r.VisibleNormal) << 16));
    buffer.Store4(index * 32u, a);
    buffer.Store4(index * 32u + 16u, b);
}

void InvalidateReSTIRReservoir(uint2 storage)
{
    // Only touch the bound reservoir, not dispatch padding. M is the upper
    // half of the DWORD containing blue radiance; readers reject M == 0.
    if (ReSTIRParameters.x > 0.5f && storage.x < ReSTIRState.y && storage.y < ReflectionExtent.y)
    {
        uint index = storage.y * ReSTIRState.y + storage.x;
        ReservoirCurrent.Store(index * 32u + 20u, 0u);
    }
}

GiReservoir LoadReservoir(RWByteAddressBuffer buffer, uint index)
{
    uint4 a = buffer.Load4(index * 32u);
    uint4 b = buffer.Load4(index * 32u + 16u);
    GiReservoir r;
    r.Position = asfloat(a.xyz);
    r.Normal = UnpackOctahedral16(a.w);
    r.Radiance = float3(f16tof32(b.x), f16tof32(b.x >> 16), f16tof32(b.y));
    r.M = f16tof32(b.y >> 16);
    r.W = asfloat(b.z);
    r.VisibleDepth = f16tof32(b.w);
    r.VisibleNormal = UnpackOctahedral8(b.w >> 16);
    if (any(isnan(r.Radiance)) || isnan(r.W) || isinf(r.W))
    {
        r.W = 0.0f;
        r.M = 0.0f;
    }
    return r;
}

float ReSTIRImportance(float3 c)
{
    return GiRadianceImportance(c.r, c.g, c.b);
}

// 色成分を考慮した目標値で、有色の反射を再利用するときに赤や青の経路が不足するのを防ぐ。
float ReSTIRTarget(GiReservoir r, float3 position, float3 normal)
{
    float3 direction = r.Position - position;
    float distance = length(direction);
    if (distance < 0.0001f)
    {
        return 0.0f;
    }
    float cosine = saturate(dot(normal, direction / distance));
    return ReSTIRImportance(r.Radiance) * cosine;
}

float ReSTIRRandom(inout uint state)
{
    state = ReflectionHash(state + 0x9e3779b9u);
    return ((state >> 8) + 0.5f) / 16777216.0f;
}

// 再投影済みや近傍のリザーバーは、似た面でのみ再利用する。
bool ReSTIRSimilarSurface(float depthA, float3 normalA, float depthB, float3 normalB)
{
    return abs(depthA - depthB) < max(depthA, 0.01f) * 0.1f && dot(normalA, normalB) > 0.9f;
}

uint2 ReSTIRStorageToPixel(uint2 storage)
{
    uint2 pixel = storage;
    if (GiParameters.z > 0.5f)
    {
        pixel.x = 2 * storage.x + ((storage.y + ReflectionExtent.z) & 1u);
    }
    return pixel;
}

bool ReSTIRVisiblePosition(uint2 pixel, out float3 position)
{
    position = 0;
    if (any(pixel >= ReflectionExtent.xy))
    {
        return false;
    }
    float depth = ReflectionDepth.Load(int3(pixel, 0));
    if (depth <= 0.0f)
    {
        return false;
    }
    float2 uv = (pixel + 0.5f) / ReflectionExtent.xy;
    float4 world = mul(float4(uv.x * 2 - 1, 1 - uv.y * 2, depth, 1), ReflectionInvViewProjection);
    position = world.xyz / world.w;
    return true;
}

bool ReSTIRVisiblePointWithAlpha(uint2 pixel, out float3 position, out float3 normal, out float normalAlpha,
                                 out float viewDepth)
{
    position = 0;
    normal = float3(0, 1, 0);
    normalAlpha = 0.0f;
    viewDepth = 0;
    if (!ReSTIRVisiblePosition(pixel, position))
    {
        return false;
    }
    float4 normalSample = ReflectionNormal.Load(int3(pixel, 0));
    normal = normalize(normalSample.xyz * 2 - 1);
    normalAlpha = normalSample.a;
    viewDepth = abs(mul(float4(position, 1), ReflectionView).z);
    return true;
}

bool ReSTIRVisiblePoint(uint2 pixel, out float3 position, out float3 normal, out float viewDepth)
{
    float normalAlpha;
    return ReSTIRVisiblePointWithAlpha(pixel, position, normal, normalAlpha, viewDepth);
}

// ---------------------------------------------------------------------------------------------
// ワールド空間の放射照度キャッシュ（SHaRC 形式のハッシュグリッド）。
// 各 GI サンプルは、空・反射・発光体を含む放射照度の推定値（ヒット点で評価する
// 解析的なライトを除く）を、主表面のセルへ書き込む。
// GI レイがキャッシュ済みセルにヒットすると、1 回反射の放射輝度に albedo/pi * E_cache を加える。
// 間接光がフレームをまたいで伝播し、1 回の参照コストで多重反射を実現する。
// ---------------------------------------------------------------------------------------------
#if RTXGI_SHARC
#include "RtxgiSharcIrradiance.hlsli"
#else
RWByteAddressBuffer CacheKeys : register(u0, space7);
RWByteAddressBuffer CacheAccumulation : register(u1, space7); // uint4：rgb の固定小数点値、サンプル数

struct CacheValue
{
    float4 Signal;
    float4 Distance;
};

RWStructuredBuffer<CacheValue> CacheResolved : register(u2, space7); // rgb = 放射照度、履歴フレーム数
RWByteAddressBuffer CacheAges : register(u3, space7);
static const float kCacheScale = 256.0f; // 蓄積用の固定小数点スケール
static const float kCacheMaxIrradiance = 256.0f;
static const uint kCacheProbes = 8;
static const uint kCacheMaxAge = 240; // サンプルがない状態で退去させるまでのフレーム数

uint CacheHash(uint value)
{
    value ^= value >> 16;
    value *= 0x7feb352du;
    value ^= value >> 15;
    value *= 0x846ca68bu;
    return value ^ (value >> 16);
}

// カメラから 8 m を超えると、距離が倍になるごとにセルサイズも倍にする（画面上の投影範囲を一定に保つ）。
void CacheCell(float3 position, float3 normal, out uint key, out uint bucket)
{
    float distance = length(position - ReflectionCamera.xyz);
    uint level = (uint)clamp(floor(log2(max(distance, 1.0f) / 8.0f)) + 1.0f, 0.0f, 12.0f);
    float cellSize = CacheParameters.y * exp2((float)level);
    int3 cell = int3(floor(position / cellSize));
    float3 magnitude = abs(normal);
    uint axis = 2u;
    if (magnitude.x > magnitude.y)
    {
        if (magnitude.x > magnitude.z)
        {
            axis = 0u;
        }
    }
    else if (magnitude.y > magnitude.z)
    {
        axis = 1u;
    }
    uint orientation = axis * 2u + (normal[axis] < 0 ? 1u : 0u);
    uint hash = CacheHash(
        asuint(cell.x) + CacheHash(asuint(cell.y) + CacheHash(asuint(cell.z) + CacheHash(level | (orientation << 4)))));
    key = hash | 1u; // 0 は空きスロットを表す
    bucket = CacheHash(hash ^ 0x9e3779b9u) & ((uint)CacheParameters.z - 1u);
}

// CacheCell と LumenWorldCell の有効キーは必ず奇数。0 は未使用、2 は失効済み。
// 失効スロットの先には同じバケットに属する有効キーが残ることがある。
static const uint kCacheTombstone = 2u;

// キーを削除する Resolve は全書き込みの後。空きの間に他のレーンが登録しても上書きしない。
bool CacheClaimSlot(uint slot, uint key)
{
    uint previous;
    CacheKeys.InterlockedCompareExchange(slot * 4, 0u, key, previous);
    if (previous == kCacheTombstone)
    {
        CacheKeys.InterlockedCompareExchange(slot * 4, kCacheTombstone, key, previous);
        return previous == kCacheTombstone || previous == key;
    }
    return previous == 0u || previous == key;
}

bool CacheLookupSignal(float3 position, float3 normal, out float3 irradiance, out float hitDistance)
{
    irradiance = 0;
    hitDistance = 0;
    if (CacheParameters.x < 0.5f)
    {
        return false;
    }
    uint key, bucket;
    CacheCell(position, normal, key, bucket);
    uint mask = (uint)CacheParameters.z - 1u;
    [loop] for (uint probe = 0; probe < kCacheProbes; ++probe)
    {
        uint slot = (bucket + probe) & mask;
        if (CacheKeys.Load(slot * 4) == key)
        {
            float4 resolved = CacheResolved[slot].Signal;
            hitDistance = CacheResolved[slot].Distance.x;
            irradiance = resolved.rgb;
            return resolved.w > 0 && CacheAges.Load(slot * 4) <= 8u && all(isfinite(resolved)) && isfinite(hitDistance);
        }
    }
    return false;
}

bool CacheLookup(float3 position, float3 normal, out float3 irradiance)
{
    float distance;
    return CacheLookupSignal(position, normal, irradiance, distance);
}

void CacheInsert(float3 position, float3 normal, float3 irradiance, float hitDistance)
{
    if (CacheParameters.x < 0.5f || any(isnan(irradiance)) || any(isinf(irradiance)))
    {
        return;
    }
    uint key, bucket;
    CacheCell(position, normal, key, bucket);
    uint mask = (uint)CacheParameters.z - 1u;
    int found = -1;
    [loop] for (uint probe = 0; probe < kCacheProbes && found < 0; ++probe)
    {
        uint slot = (bucket + probe) & mask;
        if (CacheKeys.Load(slot * 4) == key)
        {
            found = (int)slot;
        }
    }
    [loop] for (uint claim = 0; claim < kCacheProbes && found < 0; ++claim)
    {
        uint slot = (bucket + claim) & mask;
        if (CacheClaimSlot(slot, key))
        {
            found = (int)slot;
        }
    }
    if (found < 0)
    {
        return; // 近傍が満杯の場合、このサンプルはキャッシュしない
    }
    uint3 value = (uint3)(min(max(irradiance, 0), kCacheMaxIrradiance) * kCacheScale + 0.5f);
    uint address = (uint)found * 32;
    uint ignored;
    CacheAccumulation.InterlockedAdd(address + 0, value.x, ignored);
    CacheAccumulation.InterlockedAdd(address + 4, value.y, ignored);
    CacheAccumulation.InterlockedAdd(address + 8, value.z, ignored);
    CacheAccumulation.InterlockedAdd(address + 12, 1u, ignored);
    CacheAccumulation.InterlockedMax(address + 16, asuint(clamp(hitDistance, 0, 65504)), ignored);
}

#endif

// NVIDIA MathLib v11 と同様の有界 VNDF サンプリング。反射レイを面の上側に保つ。
// https://github.com/NVIDIA-RTX/MathLib/blob/aa432ad9a80691eb8c3ec4d576bbad5ac100fdc8/ml.hlsli
float3 SampleVisibleGgx(float3 view, float3 normal, float roughness, float2 random)
{
    float3 tangent = normalize(cross(abs(normal.y) < 0.95f ? float3(0, 1, 0) : float3(1, 0, 0), normal));
    float3 bitangent = cross(normal, tangent);
    float alpha = roughness * roughness;
    float3 localView = float3(dot(view, tangent), dot(view, bitangent), max(dot(view, normal), 0.0001f));
    float3 stretchedView = normalize(float3(localView.xy * alpha, localView.z));
    float boundScale = 1 + length(localView.xy);
    float boundSquared = boundScale * boundScale;
    float bound = (1 - alpha * alpha) * boundSquared / (boundSquared + alpha * alpha * localView.z * localView.z);
    float height = 1 - random.y * (1 + bound * stretchedView.z);
    float radius = sqrt(max(1 - height * height, 0));
    float angle = 6.2831853f * random.x;
    float3 hemisphereNormal = float3(radius * cos(angle), radius * sin(angle), height) + stretchedView;
    float3 localHalf = normalize(float3(hemisphereNormal.xy * alpha, max(hemisphereNormal.z, 0)));
    return normalize(tangent * localHalf.x + bitangent * localHalf.y + normal * localHalf.z);
}

// RT Clusters（クラスター BLAS）のヒットを元の三角形番号に戻す（ClusterPrimitive.hlsli）。
// 変換表はインデックスバッファのリソース先頭にある。
uint ResolveReflectionPrimitive(uint instance, uint geometryIndex, uint primitive)
{
    return ResolveClusterPrimitive(SceneIndices[NonUniformResourceIndex(instance)], geometryIndex, primitive);
}

#define REFLECTION_COMMITTED_PRIMITIVE(query) \
    ResolveReflectionPrimitive((query).CommittedInstanceID(), (query).CommittedGeometryIndex(), (query).CommittedPrimitiveIndex())

uint LoadReflectionIndex(uint instance, uint index, ReflectionGeometry mesh)
{
    if (mesh.Layout.y == 0)
    {
        return index;
    }
    uint offset = mesh.Layout.w + index * (mesh.Layout.y / 8);
    uint packed = SceneIndices[NonUniformResourceIndex(instance)].Load(offset & ~3u);
    return mesh.Layout.y == 16 ? (packed >> ((offset & 2) * 8)) & 0xffff : packed;
}

float3 SampleEmission(uint instance, float2 uv)
{
    ReflectionGeometry mesh = ReflectionMeshes[instance];
    float3 emission = mesh.Emission.rgb * mesh.Emission.a;
    if (mesh.Surface.y != 0)
    {
        emission *= EmissionTextures[NonUniformResourceIndex(instance)].SampleLevel(MaterialSampler, uv, 0).rgb;
    }
    return emission;
}

float TraceBounceVisibility(float3 position, float3 normal, float3 direction, float distance)
{
    RayDesc ray;
    ray.Origin = position + normal * SceneRayParameters.y;
    ray.Direction = direction;
    ray.TMin = SceneRayParameters.y * 0.25f;
    ray.TMax = max(distance - SceneRayParameters.y, ray.TMin + 0.001f);
    RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> query;
    CountTelemetryRay(RAY_TELEMETRY_RADIANCE_SHADOW);
    query.TraceRayInline(LightingScene, RAY_FLAG_NONE, 0x01, ray);
    while (query.Proceed())
    {
    }
    return query.CommittedStatus() == COMMITTED_NOTHING ? 1 : 0;
}

#include "NeuralGiVisibility.hlsli"

float3 SampleVisibleReflectionSky(float3 position, float3 normal, float3 direction, float angularFootprint,
                                  bool includeDiscs, bool includeClouds = false, float travelledDistance = 0.0f)
{
    // 環境の参照はレイが何にもヒットしなかったことを表す。空を参照する前に、
    // 影の投影を無効に設定した物体も含め、全ての反射形状を検査する。
    RayDesc ray;
    ray.Origin = position + normal * SceneRayParameters.y;
    ray.Direction = direction;
    ray.TMin = SceneRayParameters.y * 0.25f;
    ray.TMax = SceneRayParameters.x;
    RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> query;
    CountTelemetryRay(RAY_TELEMETRY_REFLECTION);
    query.TraceRayInline(LightingScene, RAY_FLAG_NONE, 0x03, ray);
    while (query.Proceed())
    {
    }
    if (query.CommittedStatus() != COMMITTED_NOTHING)
    {
        return 0;
    }
    // 雲の散乱光は加算項なので、空の色が 0 でも遮蔽とは限らない。ミス時だけ合成する。
    float3 sky = EvaluatePhysicalSkyFast(direction, angularFootprint, includeDiscs);
    if (includeClouds)
    {
        return ApplyReflectionSkyMedia(position, direction, travelledDistance, sky);
    }
    return sky;
}

// 鏡面方向の空。SampleVisibleReflectionSky に雲を重ねる。
// 拡散の空の近似（法線方向の 1 点参照）には使わない。雲の輪郭が粗い面にまだらに出るため。
float3 SampleVisibleReflectionSkyWithClouds(float3 position, float3 normal, float3 direction, float angularFootprint,
                                            bool includeDiscs, float travelledDistance)
{
    return SampleVisibleReflectionSky(position, normal, direction, angularFootprint, includeDiscs, true,
                                      travelledDistance);
}

// 反射の二次ヒットでの POM。レイ上では画素微分が無いので、1 回の視差オフセット（Offset Limiting）と
// 高さマップの中心差分による法線に絞る。ラスター側と同じく白 = 上面、黒 = 最深部。
// noise は呼び出し側で読み込み済みのメッシュ情報から渡す（サンプルごとに構造化バッファを読み直さない）。
float ReflectionHeight(uint instance, ProceduralTexture::Parameters noise, float2 uv, float lod)
{
    if (noise.Width != 0) return ProceduralTexture::Scalar(noise, uv);
    return saturate(HeightTextures[NonUniformResourceIndex(instance)].SampleLevel(MaterialSampler, uv, lod).r);
}

void ApplyReflectionParallax(uint instance, ReflectionGeometry mesh, float3 p0, float3 p1, float3 p2, float2 t0,
                             float2 t1, float2 t2, float3 incoming, float hitDistance, inout float2 uv,
                             inout float3 normal, float3 hitPosition, out float2 colorFootprint)
{
    colorFootprint = 0;
    float depthScale = clamp(mesh.Material.w, 0.0f, 0.2f);
    bool heightActive = mesh.Surface.z != 0u && depthScale > 0.0f;
    if (!heightActive && mesh.Noise[1].Width == 0 && mesh.Noise[0].Width == 0)
    {
        return;
    }
    float3 e1 = p1 - p0, e2 = p2 - p0;
    float2 d1 = t1 - t0, d2 = t2 - t0;
    float determinant = d1.x * d2.y - d1.y * d2.x;
    if (abs(determinant) < 1e-12f)
    {
        return;
    }
    float3 tangent = (e1 * d2.y - e2 * d1.y) / determinant;
    float3 uvBitangent = (e2 * d1.x - e1 * d2.x) / determinant;
    // Estimate UV derivatives from the actual trace resolution. Keep UV axes
    // separate: a geometric mean would blur anisotropic texture mappings.
    float4 clip = mul(float4(hitPosition, 1), ReflectionViewProjection);
    float t2Length = dot(tangent, tangent), b2Length = dot(uvBitangent, uvBitangent);
    float tangentDot = dot(tangent, uvBitangent);
    float gramDeterminant = t2Length * b2Length - tangentDot * tangentDot;
    if (abs(clip.w) > 1e-6f && gramDeterminant > 1e-20f && all(ReflectionExtent.xy > 0))
    {
        float3 projected = clip.xyz / clip.w;
        float4 worldX = mul(float4(projected + float3(2.0f / ReflectionExtent.x, 0, 0), 1), ReflectionInvViewProjection);
        float4 worldY = mul(float4(projected + float3(0, 2.0f / ReflectionExtent.y, 0), 1), ReflectionInvViewProjection);
        if (abs(worldX.w) > 1e-6f && abs(worldY.w) > 1e-6f)
        {
            float3 gradientU = (b2Length * tangent - tangentDot * uvBitangent) / gramDeterminant;
            float3 gradientV = (t2Length * uvBitangent - tangentDot * tangent) / gramDeterminant;
            float3 dx = worldX.xyz / worldX.w - hitPosition;
            float3 dy = worldY.xyz / worldY.w - hitPosition;
            colorFootprint = max(abs(float2(dot(gradientU, dx), dot(gradientV, dx))),
                                 abs(float2(dot(gradientU, dy), dot(gradientV, dy))));
        }
    }
    tangent -= normal * dot(normal, tangent);
    if (dot(tangent, tangent) < 1e-12f || dot(uvBitangent, uvBitangent) < 1e-12f)
    {
        return;
    }
    float worldPerUv = sqrt(length(tangent) * length(uvBitangent));
    if (!heightActive && mesh.Noise[1].Width == 0)
    {
        return;
    }
    tangent = normalize(tangent);
    float3 bitangent = normalize(cross(normal, tangent));
    if (dot(bitangent, uvBitangent) < 0.0f)
    {
        bitangent = -bitangent;
    }
    uint width = 1, height = 1, levels = 1;
    if (heightActive && mesh.Noise[2].Width == 0)
        HeightTextures[NonUniformResourceIndex(instance)].GetDimensions(0u, width, height, levels);
    // レイの到達距離から UV のフットプリントを見積もり、ミップを選ぶ（遠い反射ほど粗く・安定に）。
    float uvFootprint = max(hitDistance, 0.01f) * 0.002f / max(worldPerUv, 1e-4f);
    float lod = clamp(log2(max(uvFootprint * max(width, height), 1.0f)), 0.0f, (float)max(levels, 1u) - 1.0f);
    float3 view = -incoming;
    float facing = dot(normal, view);
    if (heightActive && facing > 0.05f)
    {
        float3 viewTS = float3(dot(view, tangent), dot(view, bitangent), facing);
        float depth = 1.0f - ReflectionHeight(instance, mesh.Noise[2], uv, lod);
        // Offset Limiting：facing で割らず、寝た角度でも破綻しない。
        uv -= viewTS.xy * depth * depthScale * smoothstep(0.05f, 0.2f, facing);
    }
    if (mesh.Noise[1].Width != 0)
    {
        float3 tangentNormal = ProceduralTexture::Normal(mesh.Noise[1], uv, uvFootprint.xx);
        tangentNormal.xy *= mesh.NoiseSurface.x;
        normal = normalize(tangentNormal.x * tangent + tangentNormal.y * bitangent + tangentNormal.z * normal);
        return;
    }
    float2 heightSlope;
    [branch] if (mesh.Noise[2].Width != 0)
    {
        // ノイズの高さは Scalar そのもの。勾配は自動微分か中心差分で求める
        heightSlope = ProceduralTexture::Slope(mesh.Noise[2], uv, max(uvFootprint, 1e-5f).xx);
    }
    else
    {
        float2 e = max(1.0f / float2(max(width, 1u), max(height, 1u)) * exp2(lod), 1e-5f);
        float left = ReflectionHeight(instance, mesh.Noise[2], uv - float2(e.x, 0), lod);
        float right = ReflectionHeight(instance, mesh.Noise[2], uv + float2(e.x, 0), lod);
        float down = ReflectionHeight(instance, mesh.Noise[2], uv - float2(0, e.y), lod);
        float up = ReflectionHeight(instance, mesh.Noise[2], uv + float2(0, e.y), lod);
        heightSlope = float2(right - left, up - down) / (2.0f * e);
    }
    float2 slope = heightSlope * depthScale;
    float3 tangentNormal = normalize(float3(-slope, 1.0f));
    float3 mapped = tangentNormal.x * tangent + tangentNormal.y * bitangent + tangentNormal.z * normal;
    normal = dot(mapped, mapped) > 1e-8f ? normalize(mapped) : normal;
}

float3 FiniteNonNegative(float3 value)
{
    return float3(isfinite(value.x) ? max(value.x, 0.0f) : 0.0f, isfinite(value.y) ? max(value.y, 0.0f) : 0.0f,
                  isfinite(value.z) ? max(value.z, 0.0f) : 0.0f);
}

// 反射レイのヒット点で、ラスターの SampleSurfaceMaterial と同じ入力を作ってグラフを評価する。
// 視点に関わる入力（Camera Position / 視線 / Camera Distance）は、反射レイを逆にたどった仮想カメラを使う。
// 仮想カメラまでの距離は主カメラからヒット点までの直線距離で近似する（鏡面の経路長の下限）。
MaterialGraphVmOutput EvaluateReflectionMaterialGraph(ReflectionGeometry mesh, float3 position, float3 geometryNormal,
                                                      float faceSign, float2 uv, float3 incoming)
{
    const float cameraDistance = length(position - ReflectionCamera.xyz);
    MaterialGraphVmInput input;
    input.WorldPos = position;
    input.Normal = geometryNormal;
    input.CameraPos = position - incoming * cameraDistance;
    input.UV = uv;
    input.VertexColor = float4(1, 1, 1, 1); // マテリアルアセットは頂点色を使わない（ラスターと同じ）
    input.FaceSign = faceSign;
    input.DepthSeparation = 1e20f;
    input.PixelPos = float2(0, 0);
    const bool hasBounds = mesh.GraphBoundsExtents.w > 0.5f;
    MaterialGraphSetObject(input, mesh.World, mesh.GraphBoundsCenter.xyz,
                           hasBounds ? mesh.GraphBoundsExtents.xyz : float3(0, 0, 0), mesh.Graph.y,
                           mesh.Graph.z != 0u);
    return EvaluateMaterialGraphVm(mesh.Graph.x, input, MaterialSampler);
}

#if defined(USE_SM610_RT_POSITIONS) && (USE_SM610_RT_POSITIONS != 0)
float3 ShadeReflectionHit(uint instance, uint primitive, float2 barycentrics, float3 position, float3 incoming,
                          bool diffuseOnly, uint randomSeed, BuiltInTrianglePositions objectPositions,
                          out float3 surfaceDiffuse, out float3 surfaceNormal, float travelledDistance = 0.0f)
#else
float3 ShadeReflectionHit(uint instance, uint primitive, float2 barycentrics, float3 position, float3 incoming,
                          bool diffuseOnly, uint randomSeed, out float3 surfaceDiffuse, out float3 surfaceNormal,
                          float travelledDistance = 0.0f)
#endif
{
    ReflectionGeometry mesh = ReflectionMeshes[instance];
    float3 weights = float3(1 - barycentrics.x - barycentrics.y, barycentrics);
    float3 normal = 0;
    float2 uv = 0;
    float3 albedo = 0;
    // 頂点オフセットは必要な属性ロードや POM 計算で使い回す。
    // Lumen 拡散ヒットなど UV / 頂点色が不要な経路では頂点バッファ読み取りを省く。
    uint cornerOffset[3];
    float2 cornerUv[3];
    bool hasParallaxOrNoise = mesh.Surface.z != 0u || mesh.Noise[1].Width != 0u || mesh.Noise[0].Width != 0u;
    // 鏡面反射のヒットだけ、マテリアルグラフをヒット点で評価する（拡散 GI は Lumen / ベイク値のまま）。
    const bool evaluateGraph = !diffuseOnly && mesh.Graph.x != 0u;
    const bool cornerUvLoaded = hasParallaxOrNoise || evaluateGraph;
    [unroll] for (uint corner = 0; corner < 3; ++corner)
    {
        uint vertex = LoadReflectionIndex(instance, primitive * 3 + corner, mesh);
        uint offset = mesh.Layout.z + vertex * mesh.Layout.x;
        cornerOffset[corner] = offset;
        normal += asfloat(SceneVertices[NonUniformResourceIndex(instance)].Load3(offset + 12)) * weights[corner];
        if (cornerUvLoaded)
        {
            cornerUv[corner] = asfloat(SceneVertices[NonUniformResourceIndex(instance)].Load2(offset + 24));
            uv += cornerUv[corner] * weights[corner];
        }
        else
        {
            cornerUv[corner] = 0;
        }
    }
    normal = normalize(mul(float4(normal, 0), mesh.NormalToWorld).xyz);
    // マテリアルグラフには、ラスターと同じく裏返す前のジオメトリ法線と面の向きを渡す。
    const float3 graphGeometryNormal = normal;
    float graphFaceSign = 1.0f;
    if (dot(normal, incoming) > 0)
    {
        normal = -normal;
        graphFaceSign = -1.0f;
    }
    float2 colorFootprint = 0;
    [branch] if (hasParallaxOrNoise)
    {
        float3 corners[3];
#if defined(USE_SM610_RT_POSITIONS) && (USE_SM610_RT_POSITIONS != 0)
        // SM 6.10: BLAS から直接取得した三角形頂点を使い、頂点バッファからの位置ロード 3 回を省く。
        corners[0] = mul(float4(objectPositions.p0, 1.0f), mesh.World).xyz;
        corners[1] = mul(float4(objectPositions.p1, 1.0f), mesh.World).xyz;
        corners[2] = mul(float4(objectPositions.p2, 1.0f), mesh.World).xyz;
#else
        [unroll] for (uint c = 0; c < 3; ++c)
        {
            corners[c] = mul(float4(asfloat(SceneVertices[NonUniformResourceIndex(instance)].Load3(cornerOffset[c])), 1),
                             mesh.World).xyz;
        }
#endif
        float hitDistance = length(position - ReflectionCamera.xyz);
        ApplyReflectionParallax(instance, mesh, corners[0], corners[1], corners[2], cornerUv[0], cornerUv[1],
                                cornerUv[2], incoming, hitDistance, uv, normal, position, colorFootprint);
    }
    float metallic = saturate(mesh.Material.y);
    float3 lumenTotal = 0;
    float3 lumenIndirect = 0;
    float3 lumenAlbedo = 0;
    float3 lumenEmission = 0;
    bool lumenCached = false;
    if (diffuseOnly)
    {
        // 拡散 GI のヒットは合計放射照度とアルベドだけを使うため、間接・発光アトラスの参照を省く。
        lumenCached = LumenLookupDiffuse(instance, position, normal, lumenTotal, lumenAlbedo);
        if (lumenCached)
        {
            float3 cachedDiffuse = max(lumenAlbedo, 0) * (1 - metallic) / 3.14159265f;
            surfaceDiffuse = cachedDiffuse;
            surfaceNormal = normal;
            return cachedDiffuse * lumenTotal;
        }
    }
    else
    {
        lumenCached =
            LumenLookupMaterial(instance, position, normal, lumenTotal, lumenIndirect, lumenAlbedo, lumenEmission);
    }
    // modelshaderPS と合わせ、共有マテリアルアセットは頂点 RGB を無視する。
    if (lumenCached)
    {
        albedo = lumenAlbedo;
    }
    else
    {
        bool needUv = !cornerUvLoaded && (mesh.Material.z > 0.5f || (!diffuseOnly && mesh.Surface.y != 0u));
        bool loadVertexAlbedo = (mesh.Surface.w & 1u) == 0u;
        if (needUv || loadVertexAlbedo)
        {
            [unroll] for (uint attrCorner = 0; attrCorner < 3; ++attrCorner)
            {
                uint offset = cornerOffset[attrCorner];
                if (needUv)
                {
                    uv += asfloat(SceneVertices[NonUniformResourceIndex(instance)].Load2(offset + 24)) *
                          weights[attrCorner];
                }
                if (loadVertexAlbedo)
                {
                    albedo += asfloat(SceneVertices[NonUniformResourceIndex(instance)].Load3(offset + 32)) *
                              weights[attrCorner];
                }
            }
        }
        if (!loadVertexAlbedo)
        {
            albedo = 1.0f;
        }
        if (mesh.Material.z > 0.5f)
        {
            albedo *= SceneTextures[NonUniformResourceIndex(instance)].SampleLevel(MaterialSampler, uv, 0).rgb;
        }
        if (mesh.Noise[0].Width != 0)
        {
            albedo *= ProceduralTexture::CachedColorReadOnly(mesh.Noise[0], uv, colorFootprint);
        }
        albedo *= mesh.BaseColor.rgb;
    }
    // マテリアルグラフが出力する値は、ラスター（ApplyMaterialGraphSurface）と同じく置き換える。
    // Lumen のサーフェスキャッシュや焼いたテクスチャより優先する（模様の形と時刻を画面の表面に揃える）。
    float graphRoughness = -1.0f;
    bool graphOwnsEmission = false;
    float3 graphEmission = 0;
    [branch] if (evaluateGraph)
    {
        const MaterialGraphVmOutput graph =
            EvaluateReflectionMaterialGraph(mesh, position, graphGeometryNormal, graphFaceSign, uv, incoming);
        if (graph.Active)
        {
            if (graph.Out0.x >= 0)
            {
                albedo = FiniteNonNegative(graph.BaseColor.rgb);
            }
            if (graph.Out0.y >= 0)
            {
                metallic = saturate(graph.Metallic);
            }
            if (graph.Out0.z >= 0)
            {
                graphRoughness = saturate(graph.Roughness);
            }
            if (graph.Out1.x >= 0)
            {
                graphOwnsEmission = true;
                graphEmission = FiniteNonNegative(graph.Emissive);
            }
        }
    }
    float3 diffuse = max(albedo, 0) * (1 - metallic) / 3.14159265f;
    surfaceDiffuse = diffuse;
    surfaceNormal = normal;
    float roughness = 0.0f;
    float3 f0 = 0.0f;
    float3 view = 0.0f;
    float nDotV = 0.0f;
    float alphaSquared = 0.0f;
    float smithView = 0.0f;
    float3 radiance = 0;
    if (!diffuseOnly)
    {
        // Match the raster GGX lobe at the hit, evaluated from the reflected ray's viewpoint.
        roughness = clamp(graphRoughness >= 0.0f ? graphRoughness : mesh.Material.x, 0.04f, 1.0f);
        f0 = lerp(saturate(mesh.NoiseSurface.y), max(albedo, 0), metallic);
        view = -incoming;
        nDotV = saturate(dot(normal, view));
        const float alpha = roughness * roughness;
        alphaSquared = alpha * alpha;
        smithView = PbrSmithRoot(nDotV, alphaSquared);
        float oneMinusNdotV = 1.0f - saturate(nDotV);
        float oneMinusNdotV2 = oneMinusNdotV * oneMinusNdotV;
        float3 skyFresnel = f0 + (1.0f - f0) * (oneMinusNdotV2 * oneMinusNdotV2 * oneMinusNdotV);
        // 空が見える場所だけで、低コストの二次環境近似を維持する。
        // 太陽と月の円盤は直接光に属し、拡散環境光の近似には含めない。
        radiance =
            (lumenCached ? diffuse * lumenIndirect
                         : diffuse * SampleVisibleReflectionSky(position, normal, normal, 0.01f, false) * 0.12f) +
            skyFresnel * SampleVisibleReflectionSkyWithClouds(position, normal, reflect(incoming, normal),
                                                              max(0.001f, roughness * 0.02f), true, travelledDistance) +
            (graphOwnsEmission ? graphEmission : (lumenCached ? lumenEmission : SampleEmission(instance, uv)));
    }
    int count = (int)ReflectionExtent.w;
    [branch] if (diffuseOnly)
    {
        // GI の各反射にシャドウレイを 1 本使い、遮蔽前の寄与に比例してライトを選ぶ
        // （1 パスの重み付きリザーバーサンプリング）。以前の一様選択では、
        // 弱いライトや範囲外のライトにレイの大半を費やし、0.5 rpp ではノイズになっていた。
        // 不偏な推定値：estimate = f_i * V_i / (w_i / W)。
        float random = ((ReflectionHash(randomSeed) >> 8) + 0.5f) / 16777216.0f;
        float totalWeight = 0;
        float selectedWeight = 0;
        float3 selectedDirection = 0;
        float3 selectedRadiance = 0;
        float selectedRange = 0;
        bool selectedShadow = false;
#if NEURAL_GI_VISIBILITY
        uint neuralLight = 0xffffffffu;
        bool neuralLocalLight = false;
#endif
        // Lumen モードでは、ライトの部分集合を制限する（包含確率 M/N、N/M 倍で補正）。キャッシュの
        // ミスやプローブのヒットで O(ライト数) を払わない。既存の DXR GI は全ループを維持する。
        uint candidates = (uint)count;
        uint stride = 1;
        uint start = 0;
        float subsetScale = 1;
        if (LumenCounts.x != 0 && count > 32)
        {
            candidates = 32;
            stride = (uint)count / 32;
            start = ReflectionHash(randomSeed * 747796405u + 2891336453u) % (uint)count;
            subsetScale = count / 32.0f;
        }
        [loop] for (uint k = 0; k < candidates; ++k)
        {
            const uint lightIndex = (start + k * stride) % (uint)count;
            ReflectionLight light = ReflectionLights[lightIndex];
            if (light.Color.a <= 0.0f)
            {
                continue;
            }
            float3 direction;
            float attenuation, volume;
            ResolveSingleLightCommon(position, light.Direction, light.PositionType, light.Extras, direction,
                                     attenuation, volume);
            float cosine = saturate(dot(normal, direction));
            if (cosine <= 0.0f)
            {
                continue;
            }
            attenuation *= ReflectionLightTransmission(light.Flags.y, position, direction);
            float3 incident = light.Color.rgb * light.Color.a * cosine * attenuation;
            float weight = dot(incident, float3(0.2126f, 0.7152f, 0.0722f));
            if (weight <= 0.0000001f)
            {
                continue;
            }
            totalWeight += weight;
            float probability = weight / totalWeight;
            if (random < probability)
            {
                random /= probability;
                selectedWeight = weight;
                selectedDirection = direction;
                selectedRadiance = incident;
                selectedShadow = light.Flags.x != 0;
#if NEURAL_GI_VISIBILITY
                // Directional, point and spot lights use one deterministic endpoint or direction.
                neuralLight = light.PositionType.w < 2.5f ? lightIndex : 0xffffffffu;
                neuralLocalLight = light.PositionType.w >= 0.5f;
#endif
                selectedRange = light.PositionType.w < 0.5f
                                    ? SceneRayParameters.x
                                    : min(length(light.PositionType.xyz - position), SceneRayParameters.x);
            }
            else
            {
                random = (random - probability) / max(1 - probability, 0.000001f);
            }
        }
        if (selectedWeight > 0)
        {
            float shadow = 1.0f;
            if (selectedShadow)
            {
#if NEURAL_GI_VISIBILITY
                if (neuralLight != 0xffffffffu && mesh.Surface.z == 0u && mesh.Noise[1].Width == 0u &&
                    dot(normal, selectedDirection) > 0.25f)
                {
                    shadow = EvaluateNeuralGiVisibility(instance, primitive, neuralLight, randomSeed, position, normal,
                                                        selectedDirection, selectedRange, neuralLocalLight);
                }
                else
#endif
                {
                    shadow = TraceBounceVisibility(position, normal, selectedDirection, selectedRange);
                }
            }
            radiance += diffuse * selectedRadiance * (shadow * totalWeight / selectedWeight * subsetScale);
        }
        return radiance;
    }
    float shadowRandom = ((ReflectionHash(randomSeed ^ 0x5bd1e995u) >> 8) + 0.5f) / 16777216.0f;
    float shadowTotalWeight = 0;
    float shadowSelectedWeight = 0;
    float3 shadowSelectedContribution = 0;
    float3 shadowSelectedDirection = 0;
    float shadowSelectedRange = 0;
    [loop] for (int i = 0; i < count; ++i)
    {
        ReflectionLight light = ReflectionLights[i];
        float3 direction;
        float attenuation, volume;
        ResolveSingleLightCommon(position, light.Direction, light.PositionType, light.Extras, direction, attenuation,
                                 volume);
        float cosine = saturate(dot(normal, direction));
        if (cosine * attenuation < 0.00001f)
        {
            continue;
        }
        attenuation *= ReflectionLightTransmission(light.Flags.y, position, direction);
        float3 halfVector = SafeNormalizeCommon(view + direction, normal);
        float nDotH = saturate(dot(normal, halfVector));
        float oneMinusVdotH = 1.0f - saturate(dot(view, halfVector));
        float oneMinusVdotH2 = oneMinusVdotH * oneMinusVdotH;
        float distribution = PbrGgxDistribution(nDotH, alphaSquared);
        [branch] if (light.Flags.y != 0u)
        {
            // Use the same finite solar disc as standard direct lighting. A secondary
            // hit has no raster pixel derivatives, so only the disc widens the lobe.
            distribution = PbrSunSpecularDistribution(normal, halfVector, direction, nDotH, alphaSquared,
                                                      0.0f, 0.0f, .00465f);
        }
        float visibility = PbrSmithVisibility(nDotV, cosine, alphaSquared, smithView);
        float3 fresnel = f0 + (1 - f0) * (oneMinusVdotH2 * oneMinusVdotH2 * oneMinusVdotH);
        float3 specular = distribution * visibility * fresnel;
        float3 response = (1 - fresnel) * diffuse + specular * LightSpecularScaleCommon(asfloat(light.Flags.z));
        float3 contribution = response * light.Color.rgb * max(light.Color.a, 0) * cosine * attenuation;
        // 結果は同じだが、ピクセルを変えないライトにはシャドウレイを発行しない。
        if (all(contribution < 0.000001f))
        {
            continue;
        }
        if (light.Flags.x == 0)
        {
            radiance += contribution; // 影を落とさないライトはそのまま足す（レイ不要）
            continue;
        }
        // 負荷削減：影を落とすライトは「寄与に比例して 1 灯選び、影のレイは 1 本だけ」（重み付きリザーバー、不偏）。
        // 以前はライトごとに影のレイを飛ばしていたので、ライトが多いと反射のコストがライト数に比例していた
        float weight = dot(contribution, float3(0.2126f, 0.7152f, 0.0722f));
        if (weight <= 0.0000001f)
        {
            continue;
        }
        shadowTotalWeight += weight;
        float probability = weight / shadowTotalWeight;
        if (shadowRandom < probability)
        {
            shadowRandom /= probability;
            shadowSelectedWeight = weight;
            shadowSelectedContribution = contribution;
            shadowSelectedDirection = direction;
            shadowSelectedRange = light.PositionType.w < 0.5f
                                      ? SceneRayParameters.x
                                      : min(length(light.PositionType.xyz - position), SceneRayParameters.x);
        }
        else
        {
            shadowRandom = (shadowRandom - probability) / max(1 - probability, 0.000001f);
        }
    }
    if (shadowSelectedWeight > 0)
    {
        float shadow = TraceSceneShadow(position, normal, shadowSelectedDirection, shadowSelectedRange);
        radiance += shadowSelectedContribution * (shadow * shadowTotalWeight / shadowSelectedWeight);
    }
    return radiance;
}

#if defined(USE_SM610_RT_POSITIONS) && (USE_SM610_RT_POSITIONS != 0)
float3 ShadeReflectionHit(uint instance, uint primitive, float2 barycentrics, float3 position, float3 incoming,
                          bool diffuseOnly, uint randomSeed, BuiltInTrianglePositions objectPositions,
                          float travelledDistance = 0.0f)
{
    float3 surfaceDiffuse, surfaceNormal;
    return ShadeReflectionHit(instance, primitive, barycentrics, position, incoming, diffuseOnly, randomSeed,
                              objectPositions, surfaceDiffuse, surfaceNormal, travelledDistance);
}
#else
float3 ShadeReflectionHit(uint instance, uint primitive, float2 barycentrics, float3 position, float3 incoming,
                          bool diffuseOnly = false, uint randomSeed = 0, float travelledDistance = 0.0f)
{
    float3 surfaceDiffuse, surfaceNormal;
    return ShadeReflectionHit(instance, primitive, barycentrics, position, incoming, diffuseOnly, randomSeed,
                              surfaceDiffuse, surfaceNormal, travelledDistance);
}
#endif

bool ReflectionSkyOnly(float roughness)
{
    const float roughnessCutoff = (ReSTIRState.w & 0xffffu) / 1000.0f;
    return roughnessCutoff < 0.999f && roughness > roughnessCutoff;
}

// 同じ法線・深度でも、空近似と物体ヒットの履歴は互換ではない。
// 専用ガイドの深度の符号だけで区別する。読み戻しで正なら同じ方式、0 は背景。
float AdaptiveSignedDepth(float depth, float roughness)
{
    return ReflectionSkyOnly(roughness) ? -depth : depth;
}

bool AdaptiveReflection(uint2 pixel, float depth, float3 position, float3 normal, float roughness,
                        bool checkerboard, out float4 signal)
{
    signal = 0;
    if (AdaptiveSampling.x < .5 || AdaptiveSampling.y < .5 || roughness < AdaptiveSampling.z)
    {
        return false;
    }
    const bool neural = AdaptiveSampling.x > 1.5f;
    const uint refreshPhase = pixel.x + pixel.y * 2u + PixelSampleIndex(ReflectionExtent.z, checkerboard);
    const uint defaultPeriod = roughness > .55 ? 4u : 2u;
    if ((!neural && refreshPhase % defaultPeriod == 0) || (neural && refreshPhase % 4u == 0))
    {
        return false;
    }
    float2 motion = GiVelocity.Load(int3(pixel, 0)).zw;
    const float motionPixels = length(motion * ReflectionExtent.xy);
    if (!isfinite(motionPixels) || motionPixels > .5)
    {
        return false;
    }
    float tolerance = max(2e-5, abs(depth) * .005);
    float maxDepthError = 0;
    float minNormalAgreement = 1;
    [unroll] for (uint i = 0; i < 4; ++i)
    {
        int2 offset = int2(0, -1);
        if (i == 0)
        {
            offset = int2(1, 0);
        }
        else if (i == 1)
        {
            offset = int2(-1, 0);
        }
        else if (i == 2)
        {
            offset = int2(0, 1);
        }
        int2 p = clamp(int2(pixel) + offset, 0, int2(ReflectionExtent.xy) - 1);
        const float depthError = abs(ReflectionDepth.Load(int3(p, 0)) - depth);
        if (!(depthError <= tolerance))
        {
            return false;
        }
        const float normalAgreement = dot(normalize(ReflectionNormal.Load(int3(p, 0)).xyz * 2 - 1), normal);
        if (!(normalAgreement >= .995))
        {
            return false;
        }
        maxDepthError = max(maxDepthError, depthError);
        minNormalAgreement = min(minNormalAgreement, normalAgreement);
    }
    float4 previous = mul(float4(position, 1), AdaptivePreviousViewProjection);
    if (previous.w <= 0)
    {
        return false;
    }
    float3 ndc = previous.xyz / previous.w;
    float2 uv = ndc.xy * float2(.5, -.5) + .5;
    if (any(uv <= 0) || any(uv >= 1) || ndc.z < 0 || ndc.z > 1)
    {
        return false;
    }
    uint2 old = min(uint2(uv * ReflectionExtent.xy), ReflectionExtent.xy - 1);
    float4 guide = AdaptiveGuide.Load(int3(old, 0));
    const float previousDepth = AdaptiveSignedDepth(guide.w, roughness);
    const float historyDepthError = abs(previousDepth - ndc.z);
    const float historyNormalAgreement = dot(guide.xyz, normal);
    if (!(previousDepth > 0 && historyDepthError <= tolerance && historyNormalAgreement >= .995))
    {
        return false;
    }
    [branch] if (neural)
    {
        const float4 features = saturate(float4(roughness, 2 * motionPixels,
            (1 - min(minNormalAgreement, historyNormalAgreement)) / .005f,
            max(maxDepthError, historyDepthError) / tolerance));
        const float confidence = PredictReflectionHistoryConfidence(features);
        if (confidence < .74f || (confidence < .84f && refreshPhase % 2u == 0))
        {
            return false;
        }
    }
    signal = AdaptiveRadiance.Load(int3(old, 0));
    return all(isfinite(signal)) && all(signal.rgb >= 0);
}

uint ReflectionColumnParity(uint row)
{
    return (row + ReflectionExtent.z) & 1u;
}

[numthreads(8, 8, 1)] void CaptureAdaptiveGuide(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= ReflectionExtent.xy))
    {
        return;
    }
    // 未追跡の列には今回の生の RGB / ヒット距離がない。ゼロ法線なら再投影後の法線判定で必ず棄却される。
    if ((ReSTIRState.w & 0x10000u) != 0u && (id.x & 1u) != ReflectionColumnParity(id.y))
    {
        AdaptiveGuideOut[id.xy] = 0;
        return;
    }
    // 再利用先だけでなく、元の画素にも同じ粗さの下限を適用する。
    // 同一平面上を移動するとき、鏡面の鋭い反射が隣の粗い面へ残るのを防ぐ。
    const float roughness = clamp(ReflectionMaterial.Load(int3(id.xy, 0)).y, 0.02f, 1);
    [branch] if (roughness < AdaptiveSampling.z)
    {
        AdaptiveGuideOut[id.xy] = 0;
        return;
    }
    const float depth = ReflectionDepth.Load(int3(id.xy, 0));
    AdaptiveGuideOut[id.xy] = float4(normalize(ReflectionNormal.Load(int3(id.xy, 0)).xyz * 2 - 1),
                                     AdaptiveSignedDepth(depth, roughness));
}

#if !defined(REFLECTION_SER)
#define REFLECTION_SER 0
#endif

#if REFLECTION_SER
// SER（DXR 1.2 / SM 6.9）：インラインでトレースした結果を HitObject に変換し、ヒットしたインスタンス
// （≒ メッシュ・マテリアル）ごとにスレッドを並べ替えてから ShadeReflectionHit を実行する。
// 粗い面の反射はウェーブ内でヒット先がばらばらになり、テクスチャ読み出しと分岐が発散しやすい。
// MaybeReorderThread は raygeneration シェーダーでのみ使えるため、DXR パイプライン版でだけ有効にする。
// RayQuery の状態は並べ替えをまたいで保持せず、必要な値を先にローカルへ取り出す。
#define REFLECTION_SER_HINT_BITS 16u
#endif

// 反射トレースの本体。コンピュート版（main）と DXR パイプライン版（ReflectionRayGen）で共有する。
void TraceReflectionPixel(uint3 id)
{
    // 負荷削減：NRD がある場合は半分のピクセル（チェッカーボード）だけトレースし、NRD が残りを復元する
    // （GI と同じ列を (x >> 1, y) に格納。NRD 4.17.3 の SPECULAR は WHITE でパリティ 0）
    uint2 storage = id.xy;
    uint2 pixel = id.xy;
    const bool checkerboard = (ReSTIRState.w & 0x10000u) != 0u;
    if (checkerboard)
    {
        pixel.x = 2 * pixel.x + ReflectionColumnParity(pixel.y);
        if (storage.y >= ReflectionExtent.y || storage.x >= (ReflectionExtent.x + 1) / 2)
        {
            return;
        }
        if (pixel.x >= ReflectionExtent.x)
        {
            NoisyRadiance[storage] = 0;
            return;
        }
    }
    else if (any(pixel >= ReflectionExtent.xy))
    {
        return;
    }
    float depth = ReflectionDepth.Load(int3(pixel, 0));
    if (depth <= 0.0f)
    {
        NoisyRadiance[storage] = 0;
        ReflectionRadiance[pixel] = 0;
        return;
    }
    float2 uv = (pixel + 0.5f) / ReflectionExtent.xy;
    float4 world = mul(float4(uv.x * 2 - 1, 1 - uv.y * 2, depth, 1), ReflectionInvViewProjection);
    float3 position = world.xyz / world.w;
    // 法線と POM のオフセット（a）は 1 回だけ読み、サンプルごとのレイ原点計算で使い回す。
    const float4 normalSample = ReflectionNormal.Load(int3(pixel, 0));
    float3 normal = normalize(normalSample.xyz * 2 - 1);
    const float parallaxDistance = max(-normalSample.a, 0.0f);
    const float displacementLift = max(normalSample.a - 1.0f, 0.0f);
    float3 view = CameraViewDirection(position, ReflectionCamera.xyz, ReflectionInvViewProjection);
    float roughness = clamp(ReflectionMaterial.Load(int3(pixel, 0)).y, 0.02f, 1);
    float4 adaptiveSignal;
    if (AdaptiveReflection(pixel, depth, position, normal, roughness, checkerboard, adaptiveSignal))
    {
        ReflectionRadiance[pixel] = adaptiveSignal;
        float distance = abs(adaptiveSignal.w) > 0 ? abs(adaptiveSignal.w) : 65504;
#if USE_NRD
        float viewZ = abs(mul(float4(position, 1), ReflectionView).z);
        float normalized = REBLUR_FrontEnd_GetNormHitDist(distance, viewZ, float3(3, .1, 20), roughness);
        NoisyRadiance[storage] = REBLUR_FrontEnd_PackRadianceAndNormHitDist(adaptiveSignal.rgb, normalized, true);
#else
        NoisyRadiance[storage] = float4(adaptiveSignal.rgb, distance);
#endif
        return;
    }

    uint seed = ReflectionHash(pixel.x + pixel.y * ReflectionExtent.x + ReflectionExtent.z * 104729u);
    float2 random = float2((seed & 0xffff) + 0.5f, (seed >> 16) + 0.5f) / 65536;
    if (ReflectionStability.x > .5)
    {
        // GI と異なる系列を使い、追跡したフレームごとに反射ローブを均等に覆う。
        // チェッカーボードで飛ばしたフレームはサンプル番号に数えない。
        SamplePair reflectionSample =
            SampleSequence(pixel.x, pixel.y, PixelSampleIndex(ReflectionExtent.z, checkerboard), 3u);
        reflectionSample = StbnSequence(pixel, PixelSampleIndex(ReflectionExtent.z, checkerboard), 5u, reflectionSample);
        random = float2(reflectionSample.x, reflectionSample.y);
    }
    // 粗い面ではヒットのシェーディングを省くが、空を使う前の可視性レイは必要。
    if (ReflectionSkyOnly(roughness))
    {
        // POM で奥にずれた深度から直接撃つと、TLAS 上の元の面が空を遮ってしまう。
        // 通常の反射レイと同じく、法線バイアスを加える前にメッシュ上へ戻す。
        const float3 meshPosition = position + view * parallaxDistance + normal * displacementLift;
        float3 skyRadiance = SampleVisibleReflectionSkyWithClouds(meshPosition, normal, reflect(-view, normal),
                                                                  max(0.001f, roughness * 0.02f), true,
                                                                  ReflectionCameraDistance(meshPosition));
        ReflectionRadiance[pixel] = float4(skyRadiance, 0);
#if USE_NRD
        float viewZCut = abs(mul(float4(position, 1), ReflectionView).z);
        NoisyRadiance[storage] = REBLUR_FrontEnd_PackRadianceAndNormHitDist(
            skyRadiance, REBLUR_FrontEnd_GetNormHitDist(65504, viewZCut, float3(3, 0.1f, 20), roughness), true);
#else
        NoisyRadiance[storage] = float4(skyRadiance, 65504);
#endif
        return;
    }
    float alpha = roughness * roughness;
    RayDesc ray;
    ray.Origin = position; // サンプルごとにループ内で設定する
    ray.TMin = SceneRayParameters.y * 0.25f;
    ray.TMax = SceneRayParameters.x;
    // Only direct NRD starts at zero. Any outgoing direction, even a black
    // sky miss, restores the normal distance for this entire sample group.
    float guideScale = 1.0f - ReflectionStability.w;
    bool hit = false;
    float hitDistance = 65504;
    float3 radiance = 0;
    float3 nearestHitPosition = position;
    uint sampleCount = 1;
    if (ReflectionStability.x > .5 && ReflectionStability.y > 0 && ReflectionStability.y <= .25 && roughness < .25)
    {
        sampleCount = 4;
    }
    [loop] for (uint sampleIndex = 0; sampleIndex < sampleCount; ++sampleIndex)
    {
        float3 samplePosition = position;
        float3 sampleView = view;
        float2 sampleRandom = random;
        if (sampleCount > 1)
        {
            uint sequence = PixelSampleIndex(ReflectionExtent.z, checkerboard) * sampleCount + sampleIndex;
            // ローブと画素内位置は、相関した R2 ペアではなく 4 次元の系列で覆う。
            // GI の系列とは画素のスクランブルを分離する。
            uint reflectionPixel = pixel.x ^ 0x68bc21ebu;
            SamplePair lobeSample = SampleSequence(reflectionPixel, pixel.y, sequence, 1u);
            SamplePair footprintSample = SampleSequence(reflectionPixel, pixel.y, sequence, 2u);
            sampleRandom = float2(lobeSample.x, lobeSample.y);
            // 鏡の画素内でも位置を変え、反射像の輪郭を面積としてサンプリングする。
            // 現在の接平面とカメラレイの交点なので、同じ深度を横へずらす誤差を避ける。
            float2 sampleUv = uv + (float2(footprintSample.x, footprintSample.y) - .5) / ReflectionExtent.xy;
            float4 sampleWorld =
                mul(float4(sampleUv * float2(2, -2) + float2(-1, 1), depth, 1), ReflectionInvViewProjection);
            float3 sampleOrigin = CameraRayOrigin(sampleUv, ReflectionCamera.xyz, ReflectionInvViewProjection);
            float3 cameraDirection = CameraRayDirection(sampleUv, ReflectionInvViewProjection);
            float planeDenominator = dot(cameraDirection, normal);
            if (abs(planeDenominator) > .001)
            {
                float planeDistance = dot(position - sampleOrigin, normal) / planeDenominator;
                if (planeDistance > 0)
                {
                    samplePosition = sampleOrigin + cameraDirection * planeDistance;
                    sampleView = -cameraDirection;
                }
            }
        }
        float3 halfVector = SampleVisibleGgx(sampleView, normal, roughness, sampleRandom);
        float3 direction = reflect(-sampleView, halfVector);
        ray.Origin = samplePosition + sampleView * parallaxDistance + normal * (displacementLift + SceneRayParameters.y);
        ray.Direction = direction;
        float nDotL = dot(normal, direction);
        if (nDotL <= 0)
        {
            continue;
        }
        RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> query;
        guideScale = 1.0f;
        CountTelemetryRay(RAY_TELEMETRY_REFLECTION);
        query.TraceRayInline(LightingScene, RAY_FLAG_NONE, 0x03, ray);
        while (query.Proceed())
        {
        }
        bool sampleHit = query.CommittedStatus() != COMMITTED_NOTHING;
        float sampleDistance = sampleHit ? query.CommittedRayT() : 65504;
        // シェーディングに必要なヒット情報を先に取り出す（SER の並べ替えで RayQuery を持ち越さない）。
        uint hitInstance = 0;
        uint hitPrimitive = 0;
        float2 hitBarycentrics = 0;
#if defined(USE_SM610_RT_POSITIONS) && (USE_SM610_RT_POSITIONS != 0)
        BuiltInTrianglePositions hitObjectPositions;
        hitObjectPositions.p0 = 0.0f;
        hitObjectPositions.p1 = 0.0f;
        hitObjectPositions.p2 = 0.0f;
#endif
        if (sampleHit)
        {
            hitInstance = query.CommittedInstanceID();
            hitPrimitive = REFLECTION_COMMITTED_PRIMITIVE(query);
            hitBarycentrics = query.CommittedTriangleBarycentrics();
#if defined(USE_SM610_RT_POSITIONS) && (USE_SM610_RT_POSITIONS != 0)
            hitObjectPositions = query.CommittedTriangleObjectPositions();
#endif
        }
#if REFLECTION_SER
        {
            dx::HitObject hitObject = dx::HitObject::FromRayQuery(query);
            // 0 はミス（空のシェーディング）。ヒットはインスタンス ID + 1 でまとめる。
            const uint coherenceHint =
                sampleHit ? 1u + (hitInstance % ((1u << REFLECTION_SER_HINT_BITS) - 1u)) : 0u;
            dx::MaybeReorderThread(hitObject, coherenceHint, REFLECTION_SER_HINT_BITS);
        }
#endif
        float3 sampleRadiance;
        const float cameraDistance = ReflectionCameraDistance(ray.Origin);
        if (sampleHit)
        {
#if defined(USE_SM610_RT_POSITIONS) && (USE_SM610_RT_POSITIONS != 0)
            sampleRadiance = ShadeReflectionHit(hitInstance, hitPrimitive, hitBarycentrics,
                                                ray.Origin + direction * sampleDistance, direction, false,
                                                seed * 7919u + 17u + sampleIndex * 104729u, hitObjectPositions,
                                                cameraDistance + sampleDistance);
#else
            sampleRadiance = ShadeReflectionHit(hitInstance, hitPrimitive, hitBarycentrics,
                                                ray.Origin + direction * sampleDistance, direction, false,
                                                seed * 7919u + 17u + sampleIndex * 104729u,
                                                cameraDistance + sampleDistance);
#endif
            // 水面からヒットした物体までの霧と大気の媒質。
            sampleRadiance = ApplyReflectionMedia(ray.Origin, direction, sampleDistance,
                                                  cameraDistance, ReflectionSunIrradiance(), sampleRadiance);
        }
        else
        {
            float3 sky = EvaluatePhysicalSky(direction, max(0.001f, roughness * 0.02f));
            sampleRadiance = ApplyReflectionSkyMedia(ray.Origin, direction, cameraDistance, sky);
        }
        // 最も近い実ヒットを履歴追跡に使い、空との距離平均で反射像を遠ざけない。
        if (sampleHit && sampleDistance < hitDistance)
        {
            hit = true;
            hitDistance = sampleDistance;
            nearestHitPosition = ray.Origin + direction * sampleDistance;
        }
        // サンプリング密度で除算した後の Smith のマスキングと有界ローブの確率。
        float masking = 2 * nDotL / (nDotL + sqrt(alpha * alpha + (1 - alpha * alpha) * nDotL * nDotL));
        float nDotV = max(dot(normal, sampleView), 0.0001f);
        float projectedView = sqrt(max(1 - nDotV * nDotV, 0));
        float boundSquared = (1 + projectedView) * (1 + projectedView);
        float bound = (1 - alpha * alpha) * boundSquared / (boundSquared + alpha * alpha * nDotV * nDotV);
        float stretchedLength = sqrt(alpha * alpha * (1 - nDotV * nDotV) + nDotV * nDotV);
        sampleRadiance *= masking * (bound * nDotV + stretchedLength) / (nDotV + stretchedLength);
        radiance += min(max(sampleRadiance, 0), 1000) / sampleCount;
    }
    radiance = min(max(radiance, 0), 1000);
    float4 hitClip = mul(float4(nearestHitPosition, 1), ReflectionViewProjection);
    bool offscreen = hitClip.w <= 0 || any(abs(hitClip.xy) > hitClip.w) || hitClip.z < 0 || hitClip.z > hitClip.w;
    // 符号付き距離はキャプチャ検証に使い、RGB はシェーディング信号として扱う。
    float signedHitDistance = 0;
    if (hit)
    {
        signedHitDistance = hitDistance;
        if (offscreen)
        {
            signedHitDistance = -hitDistance;
        }
    }
    ReflectionRadiance[pixel] = float4(radiance, signedHitDistance);
#if USE_NRD
    float viewZ = abs(mul(float4(position, 1), ReflectionView).z);
    // Normalize zero to NRD_EPS, not a sky miss (1) or absent data (0).
    const float guideDistance = hitDistance * guideScale;
    float normalizedDistance = REBLUR_FrontEnd_GetNormHitDist(guideDistance, viewZ, float3(3, 0.1f, 20), roughness);
    NoisyRadiance[storage] = REBLUR_FrontEnd_PackRadianceAndNormHitDist(radiance, normalizedDistance, true);
#else
    NoisyRadiance[storage] = float4(radiance, hitDistance);
#endif
}

[numthreads(8, 8, 1)] void main(uint3 id : SV_DispatchThreadID)
{
    TraceReflectionPixel(id);
}

#if REFLECTION_SER
// DXR パイプライン版の入口（lib_6_9 以上でコンパイル）。ディスパッチの大きさはコンピュート版のスレッド数と同じ。
// ヒットグループ・ミスシェーダーは使わない（トレースは RayQuery、並べ替えだけを SER で行う）。
[shader("raygeneration")] void ReflectionRayGen()
{
    TraceReflectionPixel(uint3(DispatchRaysIndex().xy, 0));
}
#endif

#if USE_NRD
groupshared float4 ReflectionMissTile[8][8];
groupshared float ReflectionMissLuma[8][8];

// A moving object can leave a mirror without changing the receiver's motion.
// Require a near-mirror quad with consistent depth, sky misses and a shorter
// filtered distance. Never read another lane's UAV while composing.
float3 ResolveReflectionMiss(uint2 pixel, float4 raw, float4 filtered, bool traced, float surfaceZ)
{
    bool miss = raw.w == 0 && (!traced || any(raw.rgb > 0));
    bool priorHit = filtered.w > 0 && filtered.w < .9f;
    // The compute quad layout isn't guaranteed until SM 6.6.
    float4 sample = float4(raw.rgb, miss && priorHit ? surfaceZ : 0);
    uint2 p = pixel & 7u;
    float3 luma = float3(.25f, .5f, .25f);
    float history = dot(filtered.rgb, luma);
    ReflectionMissTile[p.y][p.x] = sample;
    ReflectionMissLuma[p.y][p.x] = history;
    GroupMemoryBarrierWithGroupSync();
    float4 dx = ReflectionMissTile[p.y][p.x ^ 1u];
    float4 dy = ReflectionMissTile[p.y ^ 1u][p.x];
    float4 diag = ReflectionMissTile[p.y ^ 1u][p.x ^ 1u];
    float nearest = min(min(sample.w, dx.w), min(dy.w, diag.w));
    float farthest = max(max(sample.w, dx.w), max(dy.w, diag.w));
    if (nearest <= 0 || farthest > nearest * 1.02f)
    {
        return filtered.rgb;
    }

    // Reject thin diagonal features which may be entirely unsampled on this phase.
    float axisA = history + ReflectionMissLuma[p.y ^ 1u][p.x ^ 1u];
    float axisB = ReflectionMissLuma[p.y][p.x ^ 1u] + ReflectionMissLuma[p.y ^ 1u][p.x];
    if (abs(axisA - axisB) > .18f * max(max(axisA, axisB), .01f))
    {
        return filtered.rgb;
    }

    // Opposite corners have the same parity. Untraced pixels get two real
    // neighboring misses, never the old contents of a checkerboard hole.
    float3 a = traced ? raw.rgb : dx.rgb;
    float3 b = traced ? diag.rgb : dy.rgb;
    float3 sky = traced ? a : (a + b) * .5f;
    float3 delta = abs(a - b);
    float current = dot(sky, luma);
    float contrast = abs(current - history) / max(max(current, history), .01f);
    float error = max(max(delta.r, delta.g), delta.b) / max(current, .01f);
    float weight = ReflectionStability.z * (1 - smoothstep(.05f, .15f, error));
    weight *= (1 - smoothstep(.45f, .9f, filtered.w)) * smoothstep(.35f, .75f, contrast);
    return lerp(filtered.rgb, sky, weight);
}

[numthreads(8, 8, 1)] void Compose(uint3 id : SV_DispatchThreadID) {
    // Even a partial tile must reach the shared-memory barrier as a group.
    bool inside = all(id.xy < ReflectionExtent.xy);
    bool traced = (ReSTIRState.w & 0x10000u) == 0u || (id.x & 1u) == ReflectionColumnParity(id.y);
    float4 raw = inside && traced ? ReflectionRadiance[id.xy] : 0;
    float depth = inside ? ReflectionDepth.Load(int3(id.xy, 0)) : 0;
    float2 uv = (id.xy + 0.5f) / ReflectionExtent.xy;
    float4 world = mul(float4(uv.x * 2 - 1, 1 - uv.y * 2, depth, 1), ReflectionInvViewProjection);
    float viewZ = abs(mul(float4(world.xyz / world.w, 1), ReflectionView).z);
    bool valid = inside && depth > 0.0f && viewZ < ReflectionCamera.w;
    float4 filtered = valid ? REBLUR_BackEnd_UnpackRadianceAndNormHitDist(FilteredRadiance.Load(int3(id.xy, 0))) : raw;
    [branch] if (ReflectionStability.z > 0)
    {
        float roughness = valid ? ReflectionMaterial.Load(int3(id.xy, 0)).y : 1;
        filtered.rgb = ResolveReflectionMiss(id.xy, raw, filtered, traced, valid && roughness <= .06f ? viewZ : 0);
    }
    if (inside && (valid || !traced))
    {
        ReflectionRadiance[id.xy] = float4(filtered.rgb, raw.w);
    }
}
#endif

// 1 つの発光メッシュから三角形を 1 つ一様にサンプリングする。面積と逆二乗減衰で、
// 設定された放射輝度を入射放射照度へ変換する。可視性レイで壁越しの光漏れを防ぐ。
float3 SampleEmissiveIrradiance(float3 position, float3 normal, uint seed, uint2 pixel, bool checkerboard)
{
    uint emitterCount = uint(GiParameters.w);
    if (emitterCount == 0)
    {
        return 0;
    }
    uint sequence = PixelSampleIndex(ReflectionExtent.z, checkerboard);
    SamplePair selection = SampleSequence(pixel.x, pixel.y, sequence, 1u);
    uint emitterIndex = ReflectionStability.x > .5 ? min(uint(selection.x * emitterCount), emitterCount - 1)
                                                   : ReflectionHash(seed) % emitterCount;
    uint instance = EmissiveMeshes[emitterIndex];
    ReflectionGeometry mesh = ReflectionMeshes[instance];
    uint triangleCount = mesh.Surface.x;
    if (triangleCount == 0)
    {
        return 0;
    }
    uint primitive = ReflectionStability.x > .5 ? min(uint(selection.y * triangleCount), triangleCount - 1)
                                                : ReflectionHash(seed + 1) % triangleCount;
    uint random = ReflectionHash(seed + 2);
    float2 sample = float2((random & 65535) + 0.5f, (random >> 16) + 0.5f) / 65536;
    if (ReflectionStability.x > .5)
    {
        SamplePair sequenceSample = SampleSequence(pixel.x, pixel.y, sequence, 2u);
        sample = float2(sequenceSample.x, sequenceSample.y);
    }
    float root = sqrt(sample.x);
    float3 weights = float3(1 - root, root * (1 - sample.y), root * sample.y);
    float3 vertices[3];
    float2 uv = 0;
    [unroll] for (uint corner = 0; corner < 3; ++corner)
    {
        uint index = LoadReflectionIndex(instance, primitive * 3 + corner, mesh);
        uint offset = mesh.Layout.z + index * mesh.Layout.x;
        vertices[corner] =
            mul(float4(asfloat(SceneVertices[NonUniformResourceIndex(instance)].Load3(offset)), 1), mesh.World).xyz;
        uv += asfloat(SceneVertices[NonUniformResourceIndex(instance)].Load2(offset + 24)) * weights[corner];
    }
    float3 areaVector = cross(vertices[1] - vertices[0], vertices[2] - vertices[0]);
    float twiceArea = length(areaVector);
    if (twiceArea < 0.000001f)
    {
        return 0;
    }
    float3 lightPosition = vertices[0] * weights.x + vertices[1] * weights.y + vertices[2] * weights.z;
    float3 offset = lightPosition - position;
    float distanceSquared = dot(offset, offset);
    float distance = sqrt(distanceSquared);
    if (distance < 2 * SceneRayParameters.y || distance > GiParameters.x)
    {
        return 0;
    }
    float3 direction = offset / distance;
    float cosine = saturate(dot(normal, direction));
    // 発光マテリアルは両面から放射し、既存の両面レイシーンと一致させる。
    float emitterCosine = abs(dot(areaVector / twiceArea, -direction));
    if (cosine * emitterCosine <= 0)
    {
        return 0;
    }
    RayDesc ray;
    ray.Origin = position + normal * SceneRayParameters.y;
    float3 biasedOffset = lightPosition - ray.Origin;
    ray.Direction = normalize(biasedOffset);
    ray.TMin = SceneRayParameters.y * 0.25f;
    ray.TMax = max(length(biasedOffset) - SceneRayParameters.y, ray.TMin);
    RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> query;
    CountTelemetryRay(RAY_TELEMETRY_RADIANCE_SHADOW);
    query.TraceRayInline(LightingScene, RAY_FLAG_NONE, 0x03, ray);
    while (query.Proceed())
    {
    }
    if (query.CommittedStatus() != COMMITTED_NOTHING)
    {
        return 0;
    }
    // 選んだ発光メッシュの立体角の推定値（三角形選択の面積 PDF）。
    // メッシュが半球（2 pi sr）を超えて覆うことはない。推定値を制限して、受光点のすぐ近くの
    // サンプルで発生する 1/d^2 の特異点を除く。これにより発光物体の周りで
    // フレームごとに現れる孤立した輝点ノイズを抑える。それ以外では不偏性を保つ。
    float solidAngle = emitterCosine * 0.5f * twiceArea * triangleCount / max(distanceSquared, 0.0001f);
    solidAngle = min(solidAngle, 6.2831853f);
    return SampleEmission(instance, uv) * (cosine * solidAngle * emitterCount);
}

// 拡散 GI トレースの本体。コンピュート版（TraceDiffuse）と DXR パイプライン版（GiRayGen、SER）で共有する。
void TraceDiffusePixel(uint3 id)
{
    // NRD のチェッカーボード入力は詰めた配置を使い、横並びの各組の追跡ピクセルを
    // (x >> 1, y)、つまりテクスチャの左半分へ格納する。全解像度の位置へ書くと、
    // NRD が画面を横に引き伸ばした像と過去フレームの古いテクセルを読み取り、
    // デノイズしたノイズに物体が焼き付いたように見えていた。
    uint2 storage = id.xy;
    uint2 pixel = id.xy;
    bool checkerboard = GiParameters.z > 0.5f;
    if (checkerboard)
    {
        // NRD と同じ偶奇：((x ^ y ^ frameIndex) & 1) == 0 の場合にデータを持つ（CheckerboardMode::BLACK）。
        pixel.x = 2 * pixel.x + ((pixel.y + ReflectionExtent.z) & 1u);
        if (storage.y >= ReflectionExtent.y || storage.x >= (ReflectionExtent.x + 1) / 2)
        {
            return;
        }
        if (pixel.x >= ReflectionExtent.x)
        {
            // 幅が奇数の場合も末尾の詰めたテクセルを定義する。NRD はそこをデータとして読まない。
            NoisyRadiance[storage] = 0;
            InvalidateReSTIRReservoir(storage);
            return;
        }
    }
    else if (any(pixel >= ReflectionExtent.xy))
    {
        return;
    }
    float depth = ReflectionDepth.Load(int3(pixel, 0));
    NoisyRadiance[storage] = 0;
    if (depth <= 0.0f)
    {
        InvalidateReSTIRReservoir(storage);
        return;
    }
    float2 uv = (pixel + 0.5f) / ReflectionExtent.xy;
    float4 world = mul(float4(uv.x * 2 - 1, 1 - uv.y * 2, depth, 1), ReflectionInvViewProjection);
    float3 position = world.xyz / world.w;
    float4 normalSample = ReflectionNormal.Load(int3(pixel, 0));
    float3 normal = normalize(normalSample.xyz * 2 - 1);
#if !RTXGI_SHARC
    float3 lumenIrradiance;
    float lumenDistance;
    if (LumenGatherIrradiance(position, normal, pixel, lumenIrradiance, lumenDistance))
    {
#if USE_NRD
        float viewZ = abs(mul(float4(position, 1), ReflectionView).z);
        float normalized = REBLUR_FrontEnd_GetNormHitDist(lumenDistance, viewZ, float3(3, 0.1f, 20), 1);
        NoisyRadiance[storage] = REBLUR_FrontEnd_PackRadianceAndNormHitDist(lumenIrradiance, normalized, true);
#else
        NoisyRadiance[storage] = float4(lumenIrradiance, lumenDistance);
#endif
        return;
    }
#endif
    uint period = max(1u, (uint)AdaptiveSampling.w);
    if (period > 1 && ((ReflectionHash(pixel.x + pixel.y * ReflectionExtent.x) + ReflectionExtent.z) % period) != 0)
    {
        float2 motion = GiVelocity.Load(int3(pixel, 0)).zw;
        float3 cached;
        float cachedDistance;
        bool stable = all(isfinite(motion)) && length(motion * ReflectionExtent.xy) < .25;
        if (stable)
        {
            float depthTolerance = max(2e-5f, abs(depth) * .005f);
            static const int2 neighborOffsets[4] = {int2(1, 0), int2(-1, 0), int2(0, 1), int2(0, -1)};
            [unroll] for (uint i = 0; i < 4; ++i)
            {
                int2 p = clamp(int2(pixel) + neighborOffsets[i], 0, int2(ReflectionExtent.xy) - 1);
                if (abs(ReflectionDepth.Load(int3(p, 0)) - depth) >= depthTolerance ||
                    dot(normalize(ReflectionNormal.Load(int3(p, 0)).xyz * 2 - 1), normal) <= .995f)
                {
                    stable = false;
                    break;
                }
            }
        }
        if (stable && CacheLookupSignal(position, normal, cached, cachedDistance))
        {
#if USE_NRD
            float viewZ = abs(mul(float4(position, 1), ReflectionView).z);
            float normalized = REBLUR_FrontEnd_GetNormHitDist(cachedDistance, viewZ, float3(3, .1, 20), 1);
            NoisyRadiance[storage] = REBLUR_FrontEnd_PackRadianceAndNormHitDist(cached, normalized, true);
#else
            NoisyRadiance[storage] = float4(cached, cachedDistance);
#endif
            return;
        }
    }
    uint seed = ReflectionHash(pixel.x + pixel.y * ReflectionExtent.x + ReflectionExtent.z * 104729u);
    float2 random = float2((seed & 65535) + 0.5f, (seed >> 16) + 0.5f) / 65536;
    if (ReflectionStability.x > .5)
    {
        SamplePair sequenceSample =
            SampleSequence(pixel.x, pixel.y, PixelSampleIndex(ReflectionExtent.z, checkerboard), 0u);
        sequenceSample = StbnSequence(pixel, PixelSampleIndex(ReflectionExtent.z, checkerboard), 0u, sequenceSample, 0u, true);
        random = float2(sequenceSample.x, sequenceSample.y);
    }
    float radius = sqrt(random.x);
    float angle = 6.2831853f * random.y;
    float3 tangent = normalize(cross(abs(normal.y) < 0.95f ? float3(0, 1, 0) : float3(1, 0, 0), normal));
    float3 direction =
        tangent * (radius * cos(angle)) + cross(normal, tangent) * (radius * sin(angle)) + normal * sqrt(1 - random.x);
    float3 meshPosition = ReflectionMeshPositionFromNormalAlpha(position, normal, normalSample.a);
    RayDesc ray;
    ray.Origin = meshPosition + normal * SceneRayParameters.y;
    ray.Direction = direction;
    ray.TMin = SceneRayParameters.y * 0.25f;
    ray.TMax = GiParameters.x;
    RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> query;
    CountTelemetryRay(RAY_TELEMETRY_GI);
    query.TraceRayInline(LightingScene, RAY_FLAG_NONE, 0x03, ray);
    while (query.Proceed())
    {
    }
    float hitDistance = ray.TMax;
    float3 incoming = 0;
    float3 secondaryNormal = -direction;
    // シェーディングに必要なヒット情報を先に取り出す（SER の並べ替えで RayQuery を持ち越さない）。
    const bool giHit = query.CommittedStatus() != COMMITTED_NOTHING;
    uint giInstance = 0;
    uint giPrimitive = 0;
    float2 giBarycentrics = 0;
#if defined(USE_SM610_RT_POSITIONS) && (USE_SM610_RT_POSITIONS != 0)
    BuiltInTrianglePositions giPositions;
    giPositions.p0 = 0.0f;
    giPositions.p1 = 0.0f;
    giPositions.p2 = 0.0f;
#endif
    if (giHit)
    {
        hitDistance = query.CommittedRayT();
        giInstance = query.CommittedInstanceID();
        giPrimitive = REFLECTION_COMMITTED_PRIMITIVE(query);
        giBarycentrics = query.CommittedTriangleBarycentrics();
#if defined(USE_SM610_RT_POSITIONS) && (USE_SM610_RT_POSITIONS != 0)
        giPositions = query.CommittedTriangleObjectPositions();
#endif
    }
#if REFLECTION_SER
    {
        // 拡散バウンスはヒット先がウェーブ内でばらばらになりやすい。インスタンスごとに並べ替えてからシェーディングする
        dx::HitObject hitObject = dx::HitObject::FromRayQuery(query);
        const uint coherenceHint = giHit ? 1u + (giInstance % ((1u << REFLECTION_SER_HINT_BITS) - 1u)) : 0u;
        dx::MaybeReorderThread(hitObject, coherenceHint, REFLECTION_SER_HINT_BITS);
    }
#endif
    if (giHit)
    {
        // 二重加算を避けるため、発光は面積サンプリングで別に推定する。
        float3 hitPosition = ray.Origin + direction * hitDistance;
        float3 hitDiffuse, hitNormal;
#if defined(USE_SM610_RT_POSITIONS) && (USE_SM610_RT_POSITIONS != 0)
        incoming = ShadeReflectionHit(giInstance, giPrimitive, giBarycentrics, hitPosition, direction, true, seed,
                                      giPositions, hitDiffuse, hitNormal);
#else
        incoming = ShadeReflectionHit(giInstance, giPrimitive, giBarycentrics, hitPosition, direction, true, seed,
                                      hitDiffuse, hitNormal);
#endif
        secondaryNormal = hitNormal;
        // 追加の反射：ヒット面でキャッシュした間接放射照度（radiance = albedo/pi * E）。
        float3 cachedIrradiance;
        if (CacheLookup(hitPosition, hitNormal, cachedIrradiance))
        {
            incoming += hitDiffuse * cachedIrradiance;
        }
    }
    else
    {
        // 太陽と月の円盤は除く。直接光ですでに扱っている（SkyAtmosphere.hlsli を参照）。
        incoming = EvaluatePhysicalSkyFast(direction, 0.01f, false);
    }
    float3 emissiveIrradiance = 0;
    if (GiParameters.w > 0.5f)
    {
        emissiveIrradiance = SampleEmissiveIrradiance(meshPosition, normal, seed + 17, pixel, checkerboard);
    }
    float3 irradiance = incoming * 3.14159265f + emissiveIrradiance;
    irradiance = min(max(irradiance, 0), 65504);
    CacheInsert(position, normal, irradiance, hitDistance);
    if (ReSTIRParameters.x > 0.5f)
    {
        // 初期候補：元の PDF = cos / pi、目標値 = importance(L) * cos。
        GiReservoir reservoir;
        bool hit = giHit;
        reservoir.Position = hit ? ray.Origin + direction * hitDistance : position + direction * 10000.0f;
        reservoir.Normal = secondaryNormal; // 空間再利用のヤコビアンに必要
        reservoir.Radiance = min(max(incoming, 0.0f), 65504.0f);
        float nDotD = saturate(dot(normal, direction));
        float target = ReSTIRImportance(reservoir.Radiance) * nDotD;
        reservoir.M = 1.0f;
        reservoir.W = target > 0.0f ? 3.14159265f / max(nDotD, 0.0001f) : 0.0f;
        reservoir.VisibleDepth = abs(mul(float4(position, 1), ReflectionView).z);
        reservoir.VisibleNormal = normal;
        StoreReservoir(ReservoirCurrent, storage.y * ReSTIRState.y + storage.x, reservoir);
        // Keep the fresh cosine-sampled first bounce independent of the resampled irradiance.
        // Normalize before the FP16 UAV store, just like the non-resampled path below.
#if USE_NRD
        float guideDistance = REBLUR_FrontEnd_GetNormHitDist(hitDistance, reservoir.VisibleDepth, float3(3, 0.1f, 20), 1);
#else
        float guideDistance = hitDistance;
#endif
        NoisyRadiance[storage] = float4(min(emissiveIrradiance, 65504.0f), guideDistance);
        return;
    }
#if USE_NRD
    float viewZ = abs(mul(float4(position, 1), ReflectionView).z);
    float normalizedDistance = REBLUR_FrontEnd_GetNormHitDist(hitDistance, viewZ, float3(3, 0.1f, 20), 1);
    NoisyRadiance[storage] = REBLUR_FrontEnd_PackRadianceAndNormHitDist(irradiance, normalizedDistance, true);
#else
    NoisyRadiance[storage] = float4(irradiance, hitDistance);
#endif
}

[numthreads(8, 8, 1)] void TraceDiffuse(uint3 id : SV_DispatchThreadID)
{
    TraceDiffusePixel(id);
}

#if REFLECTION_SER
// GI の DXR パイプライン版の入口（ReflectionRayGen と同じライブラリ）。ディスパッチはトレースする幅 × 高さ。
[shader("raygeneration")] void GiRayGen()
{
    TraceDiffusePixel(uint3(DispatchRaysIndex().xy, 0));
}
#endif

// 8x8 スレッドグループで近傍 5x5 / 3x3 を共有メモリへキャッシュし、
// GBuffer と放射輝度テクスチャの重複読み取りを大幅に削減する。
groupshared float FilterTileDepth[12][12];
groupshared float3 FilterTileNormal[12][12];
groupshared float3 FilterTileIrradiance[12][12];

[numthreads(8, 8, 1)] void FilterDiffuse(uint3 id : SV_DispatchThreadID, uint3 groupId : SV_GroupID,
                                         uint3 groupThreadId : SV_GroupThreadID, uint groupIndex : SV_GroupIndex)
{
    int2 maxPixel = int2(ReflectionExtent.xy) - 1;
    int2 tileOrigin = int2(groupId.xy * 8u) - 2;
    bool checkerboard = GiParameters.z > 0.5f;
    for (uint flatIndex = groupIndex; flatIndex < 144u; flatIndex += 64u)
    {
        uint tx = flatIndex % 12u;
        uint ty = flatIndex / 12u;
        int2 samplePixel = clamp(tileOrigin + int2(tx, ty), 0, maxPixel);
        bool validSample = true;
        int2 storage = samplePixel;
        if (checkerboard)
        {
            if (((samplePixel.x + samplePixel.y + ReflectionExtent.z) & 1u) != 0u)
            {
                validSample = false;
            }
            else
            {
                storage.x >>= 1; // 詰めたチェッカーボード配置。TraceDiffuse を参照
            }
        }
        float depth = ReflectionDepth.Load(int3(samplePixel, 0));
        // 空（深度 0）も欠損として扱う。以前は空のセル（放射照度 0）が重みを持ち、
        // 空に接する輪郭の GI が暗くにじんでいた。欠損セルでは法線と放射照度の読み取りも省く。
        validSample = validSample && depth > 0.0f;
        float3 normal = 0;
        float3 sampleIrradiance = 0;
        if (validSample)
        {
            normal = normalize(ReflectionNormal.Load(int3(samplePixel, 0)).xyz * 2 - 1);
            float4 noisy = FilteredRadiance.Load(int3(storage, 0));
#if USE_NRD
            sampleIrradiance = REBLUR_BackEnd_UnpackRadianceAndNormHitDist(noisy).rgb;
#else
            sampleIrradiance = noisy.rgb;
#endif
        }
        // 欠損セル（チェッカーボードの空き・空）は負の深度で印を付ける。
        FilterTileDepth[ty][tx] = validSample ? depth : -1.0f;
        FilterTileNormal[ty][tx] = normal;
        FilterTileIrradiance[ty][tx] = sampleIrradiance;
    }
    GroupMemoryBarrierWithGroupSync();

    uint2 pixel = id.xy;
    if (any(pixel >= ReflectionExtent.xy))
    {
        return;
    }
    uint2 centerTile = groupThreadId.xy + 2u;
    float centerDepth = FilterTileDepth[centerTile.y][centerTile.x];
    float3 centerNormal = FilterTileNormal[centerTile.y][centerTile.x];
    if (checkerboard && centerDepth < 0.0f)
    {
        // チェッカーボードの欠損セルはタイルに法線を持たないので、中心だけ直接読む。
        centerDepth = ReflectionDepth.Load(int3(pixel, 0));
        if (centerDepth > 0.0f)
        {
            centerNormal = normalize(ReflectionNormal.Load(int3(pixel, 0)).xyz * 2 - 1);
        }
    }
    if (centerDepth <= 0.0f)
    {
        ReflectionRadiance[pixel] = 0;
        return;
    }
    // 深度差は中心深度に対する相対値で測る（逆 Z の深度は距離に反比例するため、
    // 絶対値の許容では近景で過剰に棄却し、遠景で物体をまたいでにじんでいた）。
    const float invDepthTolerance = rcp(max(centerDepth * 0.02f, 1e-7f));
    float3 sum = 0;
    float weightSum = 0;
    [unroll] for (int y = -2; y <= 2; ++y)
    {
        [unroll] for (int x = -2; x <= 2; ++x)
        {
            uint2 tileCoord = uint2(int2(centerTile) + int2(x, y));
            float depth = FilterTileDepth[tileCoord.y][tileCoord.x];
            if (depth < 0.0f)
            {
                continue;
            }
            float3 normal = FilterTileNormal[tileCoord.y][tileCoord.x];
            float weight = exp2(-abs(depth - centerDepth) * invDepthTolerance - float(x * x + y * y) * 0.25f) *
                           FastPow32(saturate(dot(normal, centerNormal)));
            sum += FilterTileIrradiance[tileCoord.y][tileCoord.x] * weight;
            weightSum += weight;
        }
    }
    ReflectionRadiance[pixel] = float4(sum / max(weightSum, 0.00001f) * GiParameters.y, 1);
}

#if USE_NRD
groupshared float ComposeTileDepth[10][10];
groupshared float3 ComposeTileNormal[10][10];
groupshared float3 ComposeTileIrradiance[10][10];

[numthreads(8, 8, 1)] void ComposeDiffuse(uint3 id : SV_DispatchThreadID, uint3 groupId : SV_GroupID,
                                          uint3 groupThreadId : SV_GroupThreadID, uint groupIndex : SV_GroupIndex)
{
    int2 maxPixel = int2(ReflectionExtent.xy) - 1;
    int2 tileOrigin = int2(groupId.xy * 8u) - 1;
    for (uint flatIndex = groupIndex; flatIndex < 100u; flatIndex += 64u)
    {
        uint tx = flatIndex % 10u;
        uint ty = flatIndex / 10u;
        int2 samplePixel = clamp(tileOrigin + int2(tx, ty), 0, maxPixel);
        float sampleDepth = ReflectionDepth.Load(int3(samplePixel, 0));
        ComposeTileDepth[ty][tx] = sampleDepth;
        if (sampleDepth > 0.0f)
        {
            ComposeTileNormal[ty][tx] = ReflectionNormal.Load(int3(samplePixel, 0)).xyz * 2 - 1;
            ComposeTileIrradiance[ty][tx] =
                REBLUR_BackEnd_UnpackRadianceAndNormHitDist(FilteredRadiance.Load(int3(samplePixel, 0))).rgb;
        }
        else
        {
            ComposeTileNormal[ty][tx] = 0;
            ComposeTileIrradiance[ty][tx] = 0;
        }
    }
    GroupMemoryBarrierWithGroupSync();

    if (any(id.xy >= ReflectionExtent.xy))
    {
        return;
    }
    uint2 centerTile = groupThreadId.xy + 1u;
    float depth = ComposeTileDepth[centerTile.y][centerTile.x];
    float3 irradiance = 0;
    if (depth > 0.0f)
    {
        float3 normal = ComposeTileNormal[centerTile.y][centerTile.x];
        float invDepthTolerance = rcp(max(0.00002f, depth * 0.02f));
        float weightSum = 0;
        // NRD に正しく詰めたチェッカーボードを渡すため、軽い 3x3 のエッジを考慮した
        // 平滑化だけを残す（以前は回避策で 5x5）。幾何形状の重みで隣接する壁と
        // 輪郭を分け、物体をまたいだにじみを防ぐ。
        float3 centerIrradiance = ComposeTileIrradiance[centerTile.y][centerTile.x];
        float centerLuma = dot(centerIrradiance, float3(0.2126f, 0.7152f, 0.0722f));
        float invLumaScale = rcp(max(0.25f + centerLuma * 0.35f, 0.0001f));
        [unroll] for (int y = -1; y <= 1; ++y)
        {
            [unroll] for (int x = -1; x <= 1; ++x)
            {
                uint2 tileCoord = uint2(int2(centerTile) + int2(x, y));
                float sampleDepth = ComposeTileDepth[tileCoord.y][tileCoord.x];
                if (sampleDepth <= 0.0f)
                {
                    continue;
                }
                float3 sampleNormal = ComposeTileNormal[tileCoord.y][tileCoord.x];
                float geometryWeight = saturate(1.0f - abs(sampleDepth - depth) * invDepthTolerance) *
                                       FastPow32(saturate(dot(normal, sampleNormal)));
                float spatialWeight = exp2(-float(x * x + y * y) * 0.35f);
                float3 sampleIrradiance = ComposeTileIrradiance[tileCoord.y][tileCoord.x];
                float sampleLuma = dot(sampleIrradiance, float3(0.2126f, 0.7152f, 0.0722f));
                float lumaWeight = rcp(1.0f + abs(sampleLuma - centerLuma) * invLumaScale);
                float weight = geometryWeight * spatialWeight * lumaWeight;
                irradiance += sampleIrradiance * weight;
                weightSum += weight;
            }
        }
        irradiance /= max(weightSum, 0.00001f);
    }
    ReflectionRadiance[id.xy] = float4(irradiance * GiParameters.y, 1);
}
#endif

// ---------------------------------------------------------------------------------------------
// 放射輝度キャッシュの保守（セルごとに 1 スレッド）。
// ---------------------------------------------------------------------------------------------
#if !RTXGI_SHARC
[numthreads(64, 1, 1)] void ResolveRadianceCache(uint3 id : SV_DispatchThreadID)
{
    uint slot = id.x;
    if (slot >= (uint)CacheParameters.z)
    {
        return;
    }
    uint key = CacheKeys.Load(slot * 4);
    if (key == 0u || key == kCacheTombstone)
    {
        return;
    }
    uint4 accumulated = CacheAccumulation.Load4(slot * 32);
    if (accumulated.w > 0u)
    {
        float3 average = float3(accumulated.xyz) / (kCacheScale * accumulated.w);
        float4 resolved = CacheResolved[slot].Signal;
        float history = min(resolved.w + 1.0f, max(CacheParameters.w, 1.0f));
        resolved.rgb = lerp(resolved.rgb, average, 1.0f / history);
        resolved.w = history;
        CacheResolved[slot].Signal = resolved;
        CacheResolved[slot].Distance = float4(asfloat(CacheAccumulation.Load(slot * 32 + 16)), 0, 0, 0);
        CacheAccumulation.Store4(slot * 32, uint4(0, 0, 0, 0));
        CacheAccumulation.Store4(slot * 32 + 16, uint4(0, 0, 0, 0));
        CacheAges.Store(slot * 4, 0u);
        return;
    }
    uint age = CacheAges.Load(slot * 4) + 1u;
    if (age > kCacheMaxAge)
    {
        CacheKeys.Store(slot * 4, kCacheTombstone);
        CacheResolved[slot] = (CacheValue)0;
        age = 0u;
    }
    CacheAges.Store(slot * 4, age);
}

[numthreads(64, 1, 1)] void ClearRadianceCache(uint3 id : SV_DispatchThreadID) {
    uint slot = id.x;
    if (slot >= (uint)CacheParameters.z)
    {
        return;
    }
    CacheKeys.Store(slot * 4, 0u);
    CacheAccumulation.Store4(slot * 32, uint4(0, 0, 0, 0));
    CacheAccumulation.Store4(slot * 32 + 16, uint4(0, 0, 0, 0));
    CacheResolved[slot] = (CacheValue)0;
    CacheAges.Store(slot * 4, 0u);
}

#endif
// ---------------------------------------------------------------------------------------------
// ReSTIR GI の各パス（追跡解像度でディスパッチする）。
// ---------------------------------------------------------------------------------------------
[numthreads(8, 8, 1)] void ReSTIRTemporal(uint3 id : SV_DispatchThreadID)
{
    // 履歴が無効なフレームではリザーバーの読み取りも可視点復元も不要。
    if (ReSTIRState.x == 0u)
    {
        return;
    }
    uint2 storage = id.xy;
    if (storage.x >= ReSTIRState.y || storage.y >= ReflectionExtent.y)
    {
        return;
    }
    uint2 pixel = ReSTIRStorageToPixel(storage);
    if (any(pixel >= ReflectionExtent.xy))
    {
        return;
    }
    // GBuffer のモーション（現在 uv - 前 uv）で再投影する。画面外なら早期終了する。
    float2 uv = (pixel + 0.5f) / ReflectionExtent.xy;
    float2 previousUv = uv - GiVelocity.Load(int3(pixel, 0)).zw;
    if (!all(isfinite(previousUv)) || any(previousUv < 0.0f) || any(previousUv >= 1.0f))
    {
        return;
    }
    float3 position, normal;
    float viewDepth;
    if (!ReSTIRVisiblePoint(pixel, position, normal, viewDepth))
    {
        return;
    }
    int2 previousPixel = int2(previousUv * ReflectionExtent.xy);
    uint2 previousStorage = uint2(GiParameters.z > 0.5f ? previousPixel.x >> 1 : previousPixel.x, previousPixel.y);
    previousStorage.x = min(previousStorage.x, ReSTIRState.y - 1);
    GiReservoir history = LoadReservoir(ReservoirHistory, previousStorage.y * ReSTIRState.y + previousStorage.x);
    if (history.M <= 0.0f || !ReSTIRSimilarSurface(viewDepth, normal, history.VisibleDepth, history.VisibleNormal))
    {
        return;
    }
    uint index = storage.y * ReSTIRState.y + storage.x;
    GiReservoir current = LoadReservoir(ReservoirCurrent, index);
    history.M = min(history.M, ReSTIRParameters.y);
    uint state = ReflectionHash(index * 7919u + ReflectionExtent.z * 104729u);
    // 統合式：w_i = p_hat_q(y_i) * W_i * M_i
    float targetCurrent = ReSTIRTarget(current, position, normal);
    float targetHistory = ReSTIRTarget(history, position, normal);
    float weightCurrent = targetCurrent * current.W * current.M;
    float weightHistory = targetHistory * history.W * history.M;
    float weightSum = weightCurrent + weightHistory;
    if (ReSTIRParameters.x > 1.5f)
    {
        RTXDI_GIReservoir combined = RTXDI_EmptyGIReservoir();
        RTXDI_CombineGIReservoirs(combined, ToRtxdiGi(current), 0.5f, targetCurrent);
        const bool historySelected = RTXDI_CombineGIReservoirs(combined, ToRtxdiGi(history), ReSTIRRandom(state), targetHistory);
        float selected = targetCurrent;
        if (historySelected)
        {
            selected = targetHistory;
        }
        RTXDI_FinalizeGIResampling(combined, 1.0f, float(combined.M) * selected);
        GiReservoir result = FromRtxdiGi(combined, current);
        result.VisibleDepth = viewDepth;
        result.VisibleNormal = normal;
        StoreReservoir(ReservoirCurrent, index, result);
        return;
    }
    GiReservoir result = current;
    float selectedTarget = targetCurrent;
    if (weightSum > 0.0f && ReSTIRRandom(state) * weightSum < weightHistory)
    {
        result = history;
        selectedTarget = targetHistory;
    }
    result.M = current.M + history.M;
    result.W = selectedTarget > 0.0f ? weightSum / (result.M * selectedTarget) : 0.0f;
    result.VisibleDepth = viewDepth;
    result.VisibleNormal = normal;
    StoreReservoir(ReservoirCurrent, index, result);
}

// 近傍のサンプル（可視点 xr）を xq で再利用するヤコビアン（ReSTIR GI、式 11）。
float ReSTIRJacobian(GiReservoir sample, float3 neighbourPosition, float3 position)
{
    float3 toNeighbour = neighbourPosition - sample.Position;
    float3 toCenter = position - sample.Position;
    float distanceNeighbour = dot(toNeighbour, toNeighbour);
    float distanceCenter = dot(toCenter, toCenter);
    if (distanceCenter < 1e-8f || distanceNeighbour < 1e-8f)
    {
        return 0.0f;
    }
    float cosineNeighbour = abs(dot(sample.Normal, toNeighbour * rsqrt(distanceNeighbour)));
    float cosineCenter = abs(dot(sample.Normal, toCenter * rsqrt(distanceCenter)));
    float jacobian = (cosineCenter / max(cosineNeighbour, 1e-4f)) * (distanceNeighbour / distanceCenter);
    return (isnan(jacobian) || isinf(jacobian)) ? 0.0f : clamp(jacobian, 0.0f, 10.0f);
}

[numthreads(8, 8, 1)] void ReSTIRSpatial(uint3 id : SV_DispatchThreadID) {
    uint2 storage = id.xy;
    if (storage.x >= ReSTIRState.y || storage.y >= ReflectionExtent.y)
    {
        return;
    }
    uint2 pixel = ReSTIRStorageToPixel(storage);
    float3 position, normal;
    float normalAlpha;
    float viewDepth;
    if (!ReSTIRVisiblePointWithAlpha(pixel, position, normal, normalAlpha, viewDepth))
    {
        return;
    }
    uint index = storage.y * ReSTIRState.y + storage.x;
    GiReservoir center = LoadReservoir(ReservoirCurrent, index);
    uint state = ReflectionHash(index * 31337u + ReflectionExtent.z * 7919u + 17u);
    float centerTarget = ReSTIRTarget(center, position, normal);
    GiReservoir result = center;
    float selectedTarget = centerTarget;
    bool selectedFromNeighbor = false;
    float weightSum = centerTarget * center.W * center.M;
    float totalM = center.M;
    RTXDI_GIReservoir sdkReservoir = RTXDI_EmptyGIReservoir();
    if (ReSTIRParameters.x > 1.5f)
    {
        RTXDI_CombineGIReservoirs(sdkReservoir, ToRtxdiGi(center), 0.5f, centerTarget);
    }
    uint samples = (uint)ReSTIRParameters.z;
    float radius = ReSTIRParameters.w;
    float columnScale = GiParameters.z > 0.5f ? 0.5f : 1.0f;
    [loop] for (uint sampleIndex = 0; sampleIndex < samples; ++sampleIndex)
    {
        float angle = ReSTIRRandom(state) * 6.2831853f;
        float distance = sqrt(ReSTIRRandom(state)) * radius;
        float sinAngle, cosAngle;
        sincos(angle, sinAngle, cosAngle);
        int2 offset = int2(round(float2(cosAngle * distance * columnScale, sinAngle * distance)));
        if (all(offset == 0))
        {
            continue;
        }
        int2 neighbourStorage = int2(storage) + offset;
        if (any(neighbourStorage < 0) || neighbourStorage.x >= (int)ReSTIRState.y ||
            neighbourStorage.y >= (int)ReflectionExtent.y)
        {
            continue;
        }
        uint neighbourIndex = neighbourStorage.y * ReSTIRState.y + neighbourStorage.x;
        GiReservoir neighbour = LoadReservoir(ReservoirCurrent, neighbourIndex);
        if (neighbour.M <= 0.0f ||
            !ReSTIRSimilarSurface(viewDepth, normal, neighbour.VisibleDepth, neighbour.VisibleNormal))
        {
            continue;
        }
        // ヤコビアンに必要なのは近傍のワールド位置だけなので、法線ロードとビュー深度変換を省く。
        float3 neighbourPosition;
        if (!ReSTIRVisiblePosition(ReSTIRStorageToPixel(uint2(neighbourStorage)), neighbourPosition))
        {
            continue;
        }
        float jacobian = ReSTIRJacobian(neighbour, neighbourPosition, position);
        if (jacobian <= 0.0f)
        {
            continue;
        }
        GiReuseWeights reuse =
            GiSpatialReuseWeights(ReSTIRTarget(neighbour, position, normal), neighbour.W, neighbour.M, jacobian);
        float target = reuse.Target;
        float weight = reuse.Selection;
        weightSum += weight;
        totalM += neighbour.M;
        bool selectNeighbor = false;
        if (weight > 0.0f)
        {
            const float random = ReSTIRRandom(state);
            if (ReSTIRParameters.x > 1.5f)
            {
                RTXDI_GIReservoir sdkNeighbor = ToRtxdiGi(neighbour);
                sdkNeighbor.weightSum *= jacobian;
                selectNeighbor = RTXDI_CombineGIReservoirs(sdkReservoir, sdkNeighbor, random, target);
            }
            else
            {
                selectNeighbor = random * weightSum < weight;
            }
        }
        else if (ReSTIRParameters.x > 1.5f)
        {
            sdkReservoir.M += uint(neighbour.M);
        }
        if (selectNeighbor)
        {
            result = neighbour;
            selectedTarget = target;
            selectedFromNeighbor = true;
        }
    }
    float W = selectedTarget > 0.0f ? weightSum / (totalM * selectedTarget) : 0.0f;
    if (ReSTIRParameters.x > 1.5f)
    {
        RTXDI_FinalizeGIResampling(sdkReservoir, 1.0f, float(sdkReservoir.M) * selectedTarget);
        result = FromRtxdiGi(sdkReservoir, center);
        W = sdkReservoir.weightSum;
    }
    float3 direction = result.Position - position;
    float sampleDistance = length(direction);
    direction /= max(sampleDistance, 0.0001f);
    float nDotL = saturate(dot(normal, direction));
    // このピクセルから再利用サンプルへの可視性（壁越しの光漏れを除く）。
    // 寄与が 0 の方向や、履歴なしで自ピクセルの今フレームサンプルをそのまま選んだ場合はレイを省く。
    if (ReSTIRState.z != 0u && W > 0.0f && nDotL > 0.0f && sampleDistance < 9000.0f &&
        (selectedFromNeighbor || ReSTIRState.x != 0u))
    {
        RayDesc ray;
        ray.Origin = ReflectionMeshPositionFromNormalAlpha(position, normal, normalAlpha) + normal * SceneRayParameters.y;
        ray.Direction = direction;
        ray.TMin = SceneRayParameters.y * 0.25f;
        ray.TMax = max(sampleDistance - SceneRayParameters.y * 2.0f, ray.TMin + 0.001f);
        RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> query;
        CountTelemetryRay(RAY_TELEMETRY_RESTIR_VISIBILITY);
        query.TraceRayInline(LightingScene, RAY_FLAG_NONE, 0x03, ray);
        while (query.Proceed())
        {
        }
        if (query.CommittedStatus() != COMMITTED_NOTHING)
        {
            W = 0.0f;
        }
    }
    float3 irradiance = result.Radiance * nDotL * W;
    float4 emissive = NoisyRadiance[storage]; // RGB: independent emissive estimate, A: fresh distance guide.
    irradiance = min(max(irradiance + emissive.rgb, 0.0f), 65504.0f);
#if USE_NRD
    // The selected reservoir may belong to a different frame or surface. Only reuse its light.
    NoisyRadiance[storage] = REBLUR_FrontEnd_PackRadianceAndNormHitDist(irradiance, emissive.w, true);
#else
    float guideAcceptance = GiGuideAcceptance(nDotL, W);
    uint guideState = ReflectionHash(index * 60013u + ReflectionExtent.z * 196613u);
    float hitDistance = ReSTIRRandom(guideState) < guideAcceptance ? min(sampleDistance, GiParameters.x)
                                                                   : clamp(emissive.w, 0.0f, GiParameters.x);
    NoisyRadiance[storage] = float4(irradiance, hitDistance);
#endif
}

#if !RTXGI_SHARC
#include "LumenPasses.hlsli"
#endif

