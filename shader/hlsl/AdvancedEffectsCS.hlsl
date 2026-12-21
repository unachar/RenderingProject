#define SHADER_FROXEL_SHADOW
#include "common.hlsl"
#undef SHADER_FROXEL_SHADOW
// =============================================================================================
// 高度な画面効果（AdvancedEffectsCS.hlsl）
// フロクセルのボリュームフォグ（注入・積分・合成）、ヒストグラムによる自動露出、
// モーションブラーと被写界深度。ブルームとトーンマッピングの前に線形 HDR シーンへ適用する。
// advancedeffects.h が実行時にコンパイルする（cs_6_5、DXC）。
// =============================================================================================

#define CLOUD_MEDIUM_NO_SCENE_LIGHTS
#define CLOUD_SUN_VOLUME_REGISTER t33
#include "CloudMedium.hlsli"
Texture2D<float4> ResolvedCloud : register(t34);
Texture2D<float2> ResolvedCloudDepth : register(t35);

cbuffer AdvancedConstants : register(b0)
{
    float4x4 InvViewProjection;  // 現在フレーム、ジッター適用済み（GBuffer と一致）
    float4x4 PrevViewProjection; // 前フレーム、フロクセルの再投影用
    float4 CameraPosition;       // xyz、w = フレーム時間（秒）
    float4 PrevCameraPosition;   // xyz、w = 履歴の有効フラグ（0/1）
    uint4 Extent;                // シーンの幅、高さ、フレーム番号、ライト数
    uint4 FroxelExtent;          // フロクセルの x、y、z、ローカルフォグ数
    float4 FogDepth;             // 近距離、遠距離、log2(far / near)、履歴の重み
    float4 FogMedium0;           // 全体の密度、高度による減衰、消散、距離スケール
    float4 FogMedium1;           // レイリー散乱の強度、ミー散乱の強度、ミー散乱の g、散乱強度
    float4 FogRayleighColor;     // rgb、w = 環境光の強度
    float4 FogMieColor;          // rgb、w = TLAS による影が利用可能なら 1
    float4 FogAmbientColor;      // rgb = 空の環境光（多重散乱の近似）、w = 露出のリセット
    float4 ExposureParams;       // 輝度の最小 log2 値、log2 範囲、露出補正 EV、順応速度
    float4 ExposureLimits;       // 最小露出、最大露出、下位パーセンタイル、上位パーセンタイル
    float4 MotionBlurParams;     // シャッタースケール、最大長（px）、サンプル数、有効フラグ
    float4 DofParams;            // 焦点距離、合焦範囲、最大半径（px）、手前のボケ強度
    uint4 Features;              // フォグ、自動露出、モーションブラー、被写界深度
    float4 LocalFogData0[16];    // 位置、半径
    float4 LocalFogData1[16];    // 高度による減衰、密度、形状（1 = 球）、有効フラグ
    float4 LocalFogColor[16];
    uint4 MegaLightsFog; // x: MegaLights のグリッドを使う, y: フロクセルあたりのサンプル数
    float4 GasVolumeMin; // NaturalScience の気体場：xyz = 範囲の最小（ワールド）、w = 有効フラグ
    float4 GasVolumeMax; // xyz = 範囲の最大（ワールド）、w = 凝縮物の非対称因子 g
    // 高さフォグ（大気パスと同じ値。source/rendering/heightfogconstants.h）。フロクセルの範囲は
    // ここで積分し、その先を大気パス（AtmosphereGBufferPS）が受け持つ。
    float4 HeightFogParams0;
    float4 HeightFogParams1;
    float4 HeightFogParams2;
    float4 HeightFogParams3;
    float4 HeightFogParams4;
    float4 HeightFogSky; // xyz = 大気 LUT の太陽方向、w = 空の明るさ（SkyParameters.z）
    float4 LocalExposureParams; // タイル数 xy、局所露出の強度（0 で無効）、予約
    float4 FroxelHistoryGrid;   // セル中心0、中心1、間隔の逆数、log2距離あたりのセル数
};

struct FogLight
{
    float4 PositionType;   // xyz = 位置、w = 種類（0 = 平行光源、1 = 点光源、2 = スポット、3 = ボリューム）
    float4 DirectionRange; // xyz = 方向（平行光源は光源方向、スポットは前方）、w = 範囲
    float4 Color;          // rgb * 強度、w = ボリューム密度
    float4 Extras;         // 内側の cos、外側の cos、影の有効フラグ、選択された太陽
    float4 IesProfile; // xy = IES、z = 平行光源の LightParams 添字 + 1（マップなしは 0）
};

Texture2D<float4> IesProfileTextures[512] : register(t0, space5);
#define IES_TEXTURE_HEAP IesProfileTextures
#include "IesProfileSampling.hlsli"

Texture2D<float4> SceneColor : register(t0);
Texture2D<float> SceneDepth : register(t1);
Texture2D<float4> SceneVelocity : register(t2);
Texture3D<float4> FroxelHistory : register(t3);
Texture3D<float4> FroxelCurrent : register(t4);
Texture3D<float4> FroxelIntegrated : register(t5);
Texture2D<float4> PostA : register(t6);
Texture2D<float4> PostB : register(t7);
// 気体場の凝縮物（水滴・氷晶）の消散係数 σ_ext [1/m]。gasvolumetexture.cpp がセルごとに書く。
Texture3D<float> GasExtinction : register(t8);
Texture2DArray<float> FogShadowMap : register(t9);
SamplerComparisonState FogShadowSampler : register(s2);
#ifndef FOG_NO_RAY_QUERY
RaytracingAccelerationStructure ShadowScene : register(t10);
#endif
StructuredBuffer<FogLight> FogLights : register(t11);

RWTexture3D<float4> FroxelOut : register(u0);
RWTexture3D<float4> IntegratedOut : register(u1);
RWTexture2D<float4> PostAOut : register(u2);
RWTexture2D<float4> PostBOut : register(u3);
RWStructuredBuffer<uint> Histogram : register(u4);
RWStructuredBuffer<float> ExposureState : register(u5); // 露出、平均輝度、初期化済み、基準 EV、局所露出タイル

// ---- MegaLights M6：フロクセルのローカルライト（グリッドのセルから確率的に選ぶ）
#define MEGALIGHTS_CB_REGISTER b1
#include "MegaLightsCommon.hlsli"
StructuredBuffer<MegaLightData> FogMegaLights : register(t12);
StructuredBuffer<uint2> FogMegaLightCells : register(t13);
StructuredBuffer<uint> FogMegaLightIndices : register(t14);

SamplerState LinearClamp : register(s0);
SamplerState PointClamp : register(s1);

#include "HeightFog.hlsli"
#include "AtmosphereLutCommon.hlsli"
// 大気 LUT の空の表示（AtmosphereLut::WriteSrvs）。高さフォグの空の光に使う。無効なら null 記述子（a = 0）。
Texture2D<float4> HeightFogSkyViewLut : register(t0, space12);

// 高さフォグが受ける空と地表の光（HeightFogSky.hlsli の HeightFogAmbientRadiance と同じ方向性ブレンド）。
// 5 方向の空 LUT 参照は全フロクセルで同一のため、ウェーブ内のアクティブレーンで分担して参照回数を削減する。
float3 HeightFogFroxelAmbient(float3 rayDirection, float3 sunIrradiance)
{
    float viewHeight = kLutGroundRadius + max(CameraPosition.y, 2.0f);
    float3 upper = 0;
    uint validCount = 0u;
    const uint activeLanes = max(WaveActiveCountBits(true), 1u);
    [loop] for (uint sampleIndex = WavePrefixCountBits(true); sampleIndex < kHeightFogSkySampleCount;
                sampleIndex += activeLanes)
    {
        float2 uv = SkyViewLutUv(kHeightFogSkyDirections[sampleIndex], HeightFogSky.xyz, viewHeight);
        float4 sky = HeightFogSkyViewLut.SampleLevel(LinearClamp, uv, 0);
        upper += sky.rgb;
        validCount += sky.a > 0.5f ? 1u : 0u;
    }
    upper = WaveActiveSum(upper);
    bool valid = WaveActiveSum(validCount) == kHeightFogSkySampleCount;
    float skyScale = max(HeightFogSky.w, 0.0f) * max(HeightFogParams2.w, 0.0f);
    upper *= skyScale / (float)kHeightFogSkySampleCount;
    if (valid)
    {
        float3 horizonDir = normalize(float3(rayDirection.x, max(rayDirection.y, 0.05f), rayDirection.z));
        float2 horizonUv = SkyViewLutUv(horizonDir, HeightFogSky.xyz, viewHeight);
        float4 horizonSky = HeightFogSkyViewLut.SampleLevel(LinearClamp, horizonUv, 0);
        if (horizonSky.a > 0.5f)
        {
            upper = lerp(upper, horizonSky.rgb * skyScale, 0.55f);
        }
    }
    else
    {
        upper = FogAmbientColor.rgb * max(HeightFogParams2.w, 0.0f); // LUT が無いときの粗い代用
    }
    return HeightFogAmbientFromSky(upper, HeightFogSky.xyz, sunIrradiance);
}

static const uint kHistogramBins = 64;

// ---------------------------------------------------------------------------------------------
// 補助関数
// ---------------------------------------------------------------------------------------------
float Hash(uint value)
{
    value ^= value >> 16;
    value *= 0x7feb352du;
    value ^= value >> 15;
    value *= 0x846ca68bu;
    value ^= value >> 16;
    return (value >> 8) / 16777216.0f;
}

float3 ViewRay(float2 uv)
{
    return CameraRayDirection(uv, InvViewProjection);
}

float3 WorldFromDepth(float2 uv, float depth)
{
    float4 world = mul(float4(uv.x * 2 - 1, 1 - uv.y * 2, depth, 1), InvViewProjection);
    return world.xyz / world.w;
}

float SliceToDistance(float slice)
{
    return FogDepth.x * exp2(slice / FroxelExtent.z * FogDepth.z);
}

float DistanceToSliceCoordinate(float dist)
{
    return saturate(log2(max(dist, FogDepth.x) / FogDepth.x) / FogDepth.z);
}

// 光の進行方向は -toLight。正の g のピークはカメラから光源を見たとき。
float FogScatteringCosine(float3 toLight, float3 viewToCamera)
{
    return clamp(dot(-toLight, viewToCamera), -1.0f, 1.0f);
}

struct FogHG
{
    float Base;
    float Slope;
    float Scale;
    bool Backward;
};

FogHG PrepareFogHG(float g)
{
    // 1 + g² - 2g cosθ をピーク付近でも桁落ちしない形にする。cosine は [-1,1]。
    float a = abs(clamp(g, -0.95f, 0.95f));
    float delta = 1.0f - a;
    FogHG hg;
    hg.Base = delta * delta;
    hg.Slope = 2.0f * a;
    hg.Scale = 0.0795774715f * delta * (1.0f + a);
    hg.Backward = g < 0.0f;
    return hg;
}

float HenyeyGreenstein(float cosine, FogHG hg)
{
    float aligned = hg.Backward ? -cosine : cosine;
    float inv = rsqrt(hg.Base + hg.Slope * (1.0f - aligned));
    return hg.Scale * inv * inv * inv;
}

// ライトごとに変わらない媒質の係数はフロクセルごとに一度だけ計算する。
struct FogLightPhase
{
    FogHG HG;
    float3 Rayleigh;
    float3 Mie;
    bool AnisotropicShafts;
};

FogLightPhase PrepareFogLightPhase(float globalDensity)
{
    float density = globalDensity * FogMedium0.w;
    FogLightPhase phase;
    phase.HG = PrepareFogHG(FogMedium1.z);
    phase.Rayleigh = FogRayleighColor.rgb * FogMedium1.x * (0.0596831f * density);
    phase.Mie = FogMieColor.rgb * FogMedium1.y * density;
    phase.AnisotropicShafts = (Features.x & 16u) != 0u;
    return phase;
}

// 通常ライト、MegaLights の候補評価と選択後の積分で同一の位相と重みを使う。
// ライト固有の光芒だけ等方から HG に切り替える。大気の散乱には重ねて掛けない。
float3 FogLightResponse(float cosine, FogLightPhase phase, float shaftDensity)
{
    float mie = HenyeyGreenstein(cosine, phase.HG);
    float shaftPhase = phase.AnisotropicShafts ? mie : 0.0795775f;
    return phase.Rayleigh * (1.0f + cosine * cosine) + phase.Mie * mie + shaftDensity * shaftPhase;
}

// 強い前方散乱でも RGBA16F への書き出しだけで制限し、積分中の放射輝度や透過率は変えない。
float3 FogStorageRadiance(float3 radiance)
{
    return clamp(radiance, -65504.0f, 65504.0f);
}

// FogIntegrate が積算する各区間のジッター位置で遮蔽を評価する。画面上の終点の影は使わない。
// 霧は時間・空間方向に再構成されるので、1 レベルにつき線形 PCF を 1 回、境界でも最大 2 回。
float FroxelDirectionalVisibility(float3 position, uint slot)
{
    if (slot == 0 || slot > MAX_SHADER_LIGHTS || slot > (uint)LightCount.x)
    {
        return 1;
    }
    uint index = slot - 1;
    float4 shadow = LightShadowData[index];
    if (shadow.x < 0)
    {
        return 1;
    }

    bool multi = shadow.w < 0;
    bool virtualMap = multi && VirtualShadowGlobal.x < 1.5f;
    int levels = multi ? min((int)VirtualShadowGlobal.y, 4) : 1;
    float fine = 1;
    float weight = 0;
    bool hasFine = false;
    [loop] for (int level = 0; level < levels; ++level)
    {
        float4 clip = multi ? mul(float4(position, 1), VirtualShadowViewProjections[level])
                            : mul(float4(position, 1), LightViewProjections[index]);
        if (clip.w <= 1e-6f || any(abs(clip.xy) > clip.w) || clip.z < 0 || clip.z > clip.w)
        {
            continue;
        }
        float3 ndc = clip.xyz / clip.w;
        float2 uv = ndc.xy * float2(0.5f, -0.5f) + 0.5f;
        float2 mapUv = uv;
        float4 params = multi ? VirtualShadowParams[level] : shadow;
        float bias = max(params.z, params.w);
        if (virtualMap)
        {
            bool resident;
            int2 page;
            mapUv = VirtualShadowMapUvCommon(level, uv, resident, page);
            if (!resident)
            {
                continue; // 粗いレベルへ。未割当ページや隣の物理タイルを読まない。
            }
            bias *= 1.0f + level * 0.45f;
        }
        float visibility = FogShadowMap.SampleCmpLevelZero(FogShadowSampler, float3(mapUv, params.x), ndc.z - bias);
        if (hasFine)
        {
            return lerp(visibility, fine, weight);
        }
        if (level == levels - 1)
        {
            return visibility;
        }
        weight = virtualMap ? VirtualShadowLevelInteriorCommon(level, uv, position)
                            : CascadedShadowLevelInteriorCommon(level, uv, position);
        if (weight >= 0.999f)
        {
            return visibility;
        }
        fine = visibility;
        hasFine = true;
    }
    return fine;
}

float TraceVisibility(float3 origin, float3 direction, float dist, uint directionalSlot = 0)
{
#ifndef FOG_NO_RAY_QUERY
    [branch] if (FogMieColor.w >= 0.5f)
    {
        RayDesc ray;
        ray.Origin = origin;
        ray.Direction = direction;
        ray.TMin = 0.02f;
        ray.TMax = max(dist, 0.03f);
        RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> query;
        query.TraceRayInline(ShadowScene, RAY_FLAG_NONE, 0x01, ray);
        while (query.Proceed())
        {
        }
        return query.CommittedStatus() == COMMITTED_NOTHING ? 1 : 0;
    }
#endif
    [branch] if (directionalSlot != 0)
    {
        return FroxelDirectionalVisibility(origin, directionalSlot);
    }
    return 1;
}

// ワールド位置の媒質：rgb = ローカルフォグの入射散乱による発光、a = 消散（1/m）。
void EvaluateMedium(float3 position, out float globalDensity, out float3 localEmission, out float extinction)
{
    globalDensity = FogMedium0.x * exp(-max(position.y, 0) * FogMedium0.y);
    extinction = FogMedium0.z * globalDensity * FogMedium0.w;
    localEmission = 0;
    [loop] for (uint index = 0; index < FroxelExtent.w; ++index)
    {
        float4 data0 = LocalFogData0[index];
        float4 data1 = LocalFogData1[index];
        if (data1.w < 0.5f || data1.y <= 0.00001f)
        {
            continue;
        }
        float3 delta = position - data0.xyz;
        float radius = max(data0.w, 0.01f);
        float weight = data1.z >= 0.5f
                           ? saturate(1 - length(delta) / radius)
                           : saturate(1 - length(delta.xz) / radius) * exp(-abs(delta.y) * max(data1.x, 0.0001f));
        // 以前のレイマーチ式ローカルフォグと同じ光学的厚さのスケール（0.08）。
        float sigma = weight * data1.y * 0.08f;
        extinction += sigma;
        localEmission += LocalFogColor[index].rgb * sigma;
    }
}

// ---------------------------------------------------------------------------------------------
// NaturalScience の気体場。気体そのものは透明として扱い、浮遊する凝縮物だけが光を散乱・吸収する。
// 水滴と氷晶の可視域の単一散乱アルベドはほぼ 1 なので、散乱係数 = 消散係数とする。
// ---------------------------------------------------------------------------------------------
bool GasFieldEnabled()
{
    return GasVolumeMin.w > 0.5f;
}

float GasExtinctionAt(float3 position)
{
    float3 uvw = (position - GasVolumeMin.xyz) / max(GasVolumeMax.xyz - GasVolumeMin.xyz, 0.0001f);
    if (!GasFieldEnabled() || any(uvw < 0) || any(uvw > 1))
    {
        return 0;
    }
    return max(GasExtinction.SampleLevel(LinearClamp, uvw, 0), 0);
}

// 光源へ向かう光が気体場を抜けるまでの透過率（Beer–Lambert、8 区間の中点則）。
float GasTransmittance(float3 position, float3 direction)
{
    float3 safeDirection = select(abs(direction) < 0.000001f, 0.000001f, direction);
    float3 near = (GasVolumeMin.xyz - position) / safeDirection;
    float3 far = (GasVolumeMax.xyz - position) / safeDirection;
    float3 exitAxes = max(near, far);
    float exitDistance = min(exitAxes.x, min(exitAxes.y, exitAxes.z));
    if (exitDistance <= 0)
    {
        return 1;
    }
    const uint kSteps = 8;
    float stepLength = exitDistance / kSteps;
    float opticalDepth = 0;
    [loop] for (uint step = 0; step < kSteps; ++step)
    {
        opticalDepth += GasExtinctionAt(position + direction * ((step + 0.5f) * stepLength));
    }
    return exp(-opticalDepth * stepLength);
}

// ---------------------------------------------------------------------------------------------
// MegaLights M6：フロクセルのローカルライト
//   セル（16px タイル × スライス）のライトから、影なしの寄与（輝度）に比例して N 個選び、
//   影を落とすライトだけ影レイを飛ばして 1/p で重み付けする（不偏）。ノイズはフロクセルの時間方向の履歴で減る。
//   従来の FogLights（上限 32）にはグリッドに載っていないライト（太陽・シャドウマップ持ち・Volume など）だけが入る。
// ---------------------------------------------------------------------------------------------
float3 MegaLightFogContribution(MegaLightData light, float3 position, float3 viewToCamera, FogLightPhase phase,
                                out float3 toLight, out float lightDistance)
{
    float3 offset = light.PositionType.xyz - position;
    lightDistance = length(offset);
    toLight = offset / max(lightDistance, 0.0001f);
    float attenuation = StageRangeAttenuation(lightDistance, light.DirectionRange.w, light.Extra.z);
    if ((int)round(light.PositionType.w) == 2)
    {
        float spotCosine = dot(-toLight, normalize(light.DirectionRange.xyz));
        attenuation *= smoothstep(light.Extra.y, light.Extra.x, spotCosine);
    }
    if (attenuation <= 0.00001f)
    {
        return 0;
    }
    float cosine = FogScatteringCosine(toLight, viewToCamera);
    float3 response = FogLightResponse(cosine, phase, 0.16f * StageVolumeDensity(light.Extra.z));
    float ies = SampleIesProfile(light.IesProfile, light.DirectionRange.xyz, position - light.PositionType.xyz);
    return response * max(light.Color.rgb, 0.0f) * max(light.Flags.w, 0.0f) * attenuation * ies;
}

float3 MegaLightsFogScattering(uint3 id, float3 position, float3 viewToCamera, FogLightPhase phase)
{
    if (MegaLightsFog.x == 0u || !MLGridActive())
    {
        return 0;
    }
    float3 view = mul(float4(position, 1.0f), MLWorldToView).xyz;
    if (view.z <= MLDepth.z)
    {
        return 0;
    }
    float2 pixel = MLViewToPixel(view);
    if (any(pixel < 0.0f) || any(pixel >= float2(MLScreen.xy)))
    {
        return 0;
    }
    uint2 tile = min(uint2(pixel) / ML_TILE_SIZE, MLGrid.xy - 1u);
    uint2 cell = FogMegaLightCells[MLCellIndex(tile, MLSliceFromViewZ(view.z))];
    if (cell.y == 0u)
    {
        return 0;
    }

    const uint sampleCount = clamp(MegaLightsFog.y, 1u, 4u);
    const uint seed = MLSeed(id.xy + uint2(0u, id.z * 4099u), Extent.z, 0x464f47u);
    uint picks[4] = {0xffffffffu, 0xffffffffu, 0xffffffffu, 0xffffffffu};
    float pickWeights[4] = {0, 0, 0, 0};
    float weightSum = 0;
    [loop] for (uint i = 0u; i < cell.y; ++i)
    {
        const uint lightIndex = FogMegaLightIndices[cell.x + i];
        float3 toLight;
        float lightDistance;
        const float w = dot(MegaLightFogContribution(FogMegaLights[lightIndex], position, viewToCamera, phase,
                                                     toLight, lightDistance),
                            float3(0.2126f, 0.7152f, 0.0722f));
        if (w <= 0.0f)
        {
            continue;
        }
        weightSum += w;
        [unroll] for (uint k = 0u; k < 4u; ++k)
        {
            if (k >= sampleCount)
            {
                break;
            }
            if (MLRandom(seed + k * 0x9e3779b9u + i * 0x85ebca6bu) * weightSum < w)
            {
                picks[k] = lightIndex;
                pickWeights[k] = w;
            }
        }
    }
    if (weightSum <= 0.0f)
    {
        return 0;
    }
    float3 result = 0;
    [unroll] for (uint k = 0u; k < 4u; ++k)
    {
        if (k >= sampleCount || picks[k] == 0xffffffffu)
        {
            continue;
        }
        const MegaLightData light = FogMegaLights[picks[k]];
        float3 toLight;
        float lightDistance;
        float3 contribution = MegaLightFogContribution(light, position, viewToCamera, phase, toLight, lightDistance);
        float visibility = MLLightCastsShadow(light) ? TraceVisibility(position, toLight, lightDistance - 0.05f) : 1.0f;
        // p = w / Σw（寄与が 0 のライトは選ばれないが、そもそも寄与 0 なので不偏）
        result += contribution * visibility * (weightSum / pickWeights[k]);
    }
    return result / (float)sampleCount;
}

// ---------------------------------------------------------------------------------------------
// 1. フロクセルへの注入：媒質と照明をフロクセルごとに計算し、時間方向へ再投影する。
// ---------------------------------------------------------------------------------------------
// 透過率は非線形なので、フロクセルの中心にある雲影を奥行き全体に引き伸ばさず、
// 格子端をまたいでも積分区間とサンプル位置は変えない。格子の信頼度は各光線で判定する。
float FroxelCloudVisibility(uint3 id, float3 position, float3 ray, float distance, float3 sun, float jitter,
                            float extinction)
{
    if (sun.y <= 0)
        return 0;
    float nearZ = id.z == 0 ? 0 : SliceToDistance(id.z);
    float farZ = SliceToDistance(id.z + 1);
    uint count = clamp((uint)ceil(CloudSunSampling.z / FroxelExtent.z), 1u, 12u);
    CloudShaftPath path = PrepareCloudShaftPath(position + ray * (nearZ - distance),
                                               position + ray * (farZ - distance), sun, count);
    // FogIntegrate integrates this slice as a homogeneous medium. A far opening
    // contributes less than a near one. Jitter by the inverse Beer CDF within each
    // stratum, then weight the strata by energy without adding shadow traces.
    float tau = max(extinction, 0.0f) * (farZ - nearZ) / count;
    float stratumT = exp(-tau);
    float offset = tau < 0.001f ? jitter - 0.5f * tau * jitter * (1.0f - jitter)
                                : -log(max(lerp(1.0f, stratumT, jitter), 1e-30f)) / max(tau, 1e-8f);
    float transmission = 0;
    float weight = 1;
    float weightSum = 0;
    [loop] for (uint i = 0; i < count; ++i)
    {
        float u = (i + saturate(offset)) / count;
        float t = lerp(nearZ, farZ, u);
        transmission += weight * CloudShaftTraceVisibility(path, position + ray * (t - distance), u);
        weightSum += weight;
        weight *= stratumT;
    }
    return transmission / weightSum;
}

// Higher-order height fog and ground bounce can survive complete geometry shadow.
bool2 FroxelSunShadowQueries(bool selectedSun, bool heightFogSun, bool gasLit, float sceneVisibility)
{
    bool cloudSun = selectedSun && CloudTrace.z > 0.5f;
    return bool2(cloudSun && CloudTemporal.w > 0.0f && (sceneVisibility > 0 || heightFogSun),
                 cloudSun && CloudTrace.w > 0.5f && gasLit && sceneVisibility > 0);
}

// 履歴はセル全体の平均なので、照明用のジッター位置ではなく同じセルの中心を投影する。
// 最初のセルだけは開始距離が 0。それ以降の中心間隔は対数スケールで等間隔になる。
bool TryFroxelHistory(float3 centerWorld, out float3 uvw)
{
    uvw = 0;
    float4 clip = mul(float4(centerWorld, 1), PrevViewProjection);
    if (clip.w <= 1e-4f)
        return false;
    float2 uv = float2(clip.x, -clip.y) / clip.w * 0.5f + 0.5f;
    if (any(uv <= 0) || any(uv >= 1))
        return false;

    float3 offset = centerWorld - PrevCameraPosition.xyz;
    float3 columnW = float3(PrevViewProjection[0][3], PrevViewProjection[1][3], PrevViewProjection[2][3]);
    float d;
    if (dot(columnW, columnW) < 1e-12f)
    {
        // Reverse-Z 正投影では射影行列の Z 列が視線と逆向き。背後は履歴の範囲外。
        float3 columnZ = float3(PrevViewProjection[0][2], PrevViewProjection[1][2], PrevViewProjection[2][2]);
        d = -dot(offset, normalize(columnZ));
    }
    else
        d = length(offset);
    if (!(d >= 0 && d <= FogDepth.y))
        return false;

    float index = d <= FroxelHistoryGrid.y
        ? saturate((d - FroxelHistoryGrid.x) * FroxelHistoryGrid.z)
        : 1.0f + log2(d / FroxelHistoryGrid.y) * FroxelHistoryGrid.w;
    uvw = float3(uv, (index + 0.5f) / FroxelExtent.z);
    return true;
}

[numthreads(8, 8, 1)] void FogInject(uint3 id : SV_DispatchThreadID) {
    if (any(id >= FroxelExtent.xyz))
    {
        return;
    }
    uint frame = Extent.z;
    // 空間方向を 4x4 Bayer + 奥行きスライス黄金比で層化し、時間方向は R1 準乱数で進める。
    // ホワイトノイズの塊を避け、三線形補間と時間蓄積でカメラ移動時も滑らかに平均化されるようにする。
    const float bayer4x4[16] = {
        0.03125f, 0.53125f, 0.15625f, 0.65625f,
        0.78125f, 0.28125f, 0.90625f, 0.40625f,
        0.21875f, 0.71875f, 0.09375f, 0.59375f,
        0.96875f, 0.46875f, 0.84375f, 0.34375f
    };
    uint2 bayerCell = id.xy & 3u;
    float spatial = frac(bayer4x4[bayerCell.y * 4u + bayerCell.x] + (float)id.z * 0.38196601f);
    float jitter = 0.5f;
    if (FogDepth.w > 0.0f)
    {
        jitter = frac((float)frame * 0.61803399f + spatial);
    }
    float2 uv = (id.xy + 0.5f) / FroxelExtent.xy;
    float3 rayDirection = ViewRay(uv);
    float sliceStart = id.z == 0 ? 0.0f : SliceToDistance(id.z);
    float sliceEnd = SliceToDistance(id.z + 1);
    float dist = lerp(sliceStart, sliceEnd, jitter);
    float3 origin = CameraRayOrigin(uv, CameraPosition.xyz, InvViewProjection);
    float3 position = origin + rayDirection * dist;

    float globalDensity;
    float3 localEmission;
    float extinction;
    EvaluateMedium(position, globalDensity, localEmission, extinction);
    // ビット8：気体場だけを描く。大気とローカルフォグは UploadConstants で 0 にしてあり、ライトの光芒もここで外す。
    bool gasOnly = (Features.x & 8u) != 0;
    float gas = GasExtinctionAt(position);
    extinction += gas;
    float3 gasScattering = 0;
    // 高さフォグ：密度のむら込みの消散。散乱は太陽（影・自己遮蔽・多重散乱）と空の光で照らす。
    float heightFogExtinction = HeightFogEnabled() ? HeightFogLocalExtinction(position) : 0.0f;
    extinction += heightFogExtinction;
    float3 heightFogAlbedo = saturate(HeightFogParams1.rgb);
    float3 heightFogScattering = 0;
    float3 heightFogSunIrradiance = 0;

    float3 scattering = localEmission;
    float3 viewToCamera = -rayDirection;
    FogLightPhase phase = PrepareFogLightPhase(globalDensity);
    FogHG gasPhase = PrepareFogHG(GasVolumeMax.w);
    uint shadowedLocal = 0;
    // Empty condensate-only cells still need the common history and storage path below.
    // A zero artistic strength does not disable the height fog sun or physical gas lights.
    bool artisticLighting = !gasOnly && FogMedium1.w > 0.0f;
    uint lightCount = artisticLighting || gas > 0.0f || heightFogExtinction > 0.0f ? Extent.w : 0u;
    [loop] for (uint lightIndex = 0; lightIndex < lightCount; ++lightIndex)
    {
        FogLight light = FogLights[lightIndex];
        int type = (int)round(light.PositionType.w);
        float3 toLight;
        float attenuation = 1;
        float lightDistance = 200.0f;
        if (type == 0)
        {
            toLight = normalize(light.DirectionRange.xyz);
        }
        else
        {
            float3 offset = light.PositionType.xyz - position;
            lightDistance = length(offset);
            toLight = offset / max(lightDistance, 0.0001f);
            attenuation = StageRangeAttenuation(lightDistance, light.DirectionRange.w, light.Color.w);
            if (type == 2 || type == 3)
            {
                float spotCosine = dot(-toLight, normalize(light.DirectionRange.xyz));
                attenuation *= smoothstep(light.Extras.y, light.Extras.x, spotCosine);
            }
        }
        if (attenuation <= 0.00001f)
        {
            continue;
        }
        float cosine = FogScatteringCosine(toLight, viewToCamera);
        float3 response = 0;
        [branch] if (artisticLighting)
        {
            float shaftDensity = (type == 0 ? 0.025f : 0.16f) * StageVolumeDensity(light.Color.w);
            response = FogLightResponse(cosine, phase, shaftDensity);
        }
        float gasResponse = 0.0f;
        [branch] if (gas > 0.0f)
        {
            gasResponse = gas * HenyeyGreenstein(cosine, gasPhase);
        }
        float3 incident =
            light.Color.rgb * attenuation *
            SampleIesProfile(light.IesProfile, light.DirectionRange.xyz, position - light.PositionType.xyz);
        // 空と同じ太陽（選択された平行光源）だけが高さフォグを照らす（大気パスと同じ）。
        bool heightFogSun = type == 0 && light.Extras.w > 0.5f && heightFogExtinction > 0.0f;
        if (gasResponse <= 0 && !heightFogSun && (FogMedium1.w <= 0 || all(response * incident < 0.0000001f)))
        {
            continue;
        }
        float visibility = 1.0f;
        bool castShadow = light.Extras.z > 0.5f;
        if (castShadow && (type == 0 || shadowedLocal < 4))
        {
            if (type == 0)
            {
                uint directionalSlot = (uint)light.IesProfile.z;
                if (PrevCameraPosition.w > 0.5f && FogDepth.w > 0.0f)
                {
                    // 時間蓄積が有効な間は 1 サンプルのジッター付きレイを複数フレームで平均し、
                    // フロクセル全体の DXR 太陽影レイ数を半減する。
                    visibility = TraceVisibility(position, toLight, 200.0f, directionalSlot);
                }
                else
                {
                    // 時間蓄積無効時・初回フレームはスライス内を前後 2 層に分割して層化サンプルを平均する。
                    float u0 = 0.5f * jitter;
                    float u1 = 0.5f + 0.5f * jitter;
                    float3 pos0 = origin + rayDirection * lerp(sliceStart, sliceEnd, u0);
                    float3 pos1 = origin + rayDirection * lerp(sliceStart, sliceEnd, u1);
                    float v0 = TraceVisibility(pos0, toLight, 200.0f, directionalSlot);
                    float v1 = TraceVisibility(pos1, toLight, 200.0f, directionalSlot);
                    visibility = 0.5f * (v0 + v1);
                }
            }
            else
            {
                visibility = TraceVisibility(position, toLight, lightDistance - 0.05f, 0u);
                shadowedLocal += 1;
            }
        }
        // シーンの影と雲の透過率を分け、霧の多重散乱にも遮光済みの入射光を渡す。
        float gasVisibility = visibility;
        float cloudVisibility = 1;
        bool2 query = FroxelSunShadowQueries(light.Extras.w > 0.5f, heightFogSun, gasResponse > 0, visibility);
        if (query.x && (artisticLighting || heightFogSun))
        {
            float offset = FogDepth.w > 0 ? jitter : lerp(0.5, spatial, 0.7 * CloudLighting.w);
            cloudVisibility = FroxelCloudVisibility(id, position, rayDirection, dist, toLight, offset, extinction);
        }
        if (query.y)
        {
            gasVisibility *= toLight.y > 0 ? CloudLightTransmittance(position, toLight, 2 * CloudSolarRadius) : 0;
        }
        scattering += response * incident * visibility * cloudVisibility * FogMedium1.w;
        if (heightFogSun)
        {
            // 霧は物理量なので、演出用の光芒の強さ（FogMedium1.w）を掛けない。
            heightFogSunIrradiance = incident * cloudVisibility;
            float sunResponse = HeightFogSunResponse(HeightFogSunPhases(cosine),
                                                     HeightFogLightOpticalDepth(position, toLight), visibility);
            heightFogScattering += heightFogExtinction * heightFogAlbedo * heightFogSunIrradiance * sunResponse;
        }
        [branch] if (gasResponse > 0 && gasVisibility > 0)
        {
            // 気体場の凝縮物は物理量なので、演出用の光芒の強さ（FogMedium1.w）を掛けない。
            gasScattering += gasResponse * incident * gasVisibility * GasTransmittance(position, toLight);
        }
    }
    [branch] if (artisticLighting)
        scattering += MegaLightsFogScattering(id, position, viewToCamera, phase) * FogMedium1.w;
    // 低コストの多重散乱と空の環境光で、影の中のフォグが真っ黒になるのを防ぐ。
    scattering += FogAmbientColor.rgb * FogRayleighColor.w * globalDensity * FogMedium0.w;
    // 凝縮物の多重散乱と空からの光の近似：空の環境光を一様な入射光として等方的に散乱させる。
    gasScattering += FogAmbientColor.rgb * gas;
    scattering += gasScattering;
    if (heightFogExtinction > 0.0f)
    {
        heightFogScattering +=
            heightFogExtinction * heightFogAlbedo * HeightFogFroxelAmbient(rayDirection, heightFogSunIrradiance);
    }
    scattering += heightFogScattering;

    float4 current = float4(scattering, extinction);
    [branch] if (PrevCameraPosition.w > 0.5f && FogDepth.w > 0.0f)
    {
        float3 historyUv;
        float3 centerWorld = origin + rayDirection * (0.5f * (sliceStart + sliceEnd));
        if (TryFroxelHistory(centerWorld, historyUv))
        {
            float4 history = FroxelHistory.SampleLevel(LinearClamp, historyUv, 0);
            // 画面端 1 セル幅で履歴の重みを滑らかに落とし、カメラ回転時の端ポップを防ぐ。
            // 1 サンプルの現在値で履歴を強制クランプすると影境界で点滅するため、通常の時間平均を使う。
            float2 edgeDistance = min(historyUv.xy, 1.0f - historyUv.xy) * float2(FroxelExtent.xy);
            float edgeFade = saturate(min(edgeDistance.x, edgeDistance.y));
            float historyWeight = FogDepth.w * edgeFade;
            current = lerp(current, history, historyWeight);
        }
    }
    FroxelOut[id] = float4(FogStorageRadiance(current.rgb), current.a);
}

    // ---------------------------------------------------------------------------------------------
    // 2. 手前から奥へ積分する（エネルギー保存、Hillaire 2015）。
    // ---------------------------------------------------------------------------------------------
    [numthreads(8, 8, 1)] void FogIntegrate(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= FroxelExtent.xy))
    {
        return;
    }
    float3 accumulated = 0;
    float transmittance = 1;
    float previousDistance = 0;
    [loop] for (uint slice = 0; slice < FroxelExtent.z; ++slice)
    {
        float dist = SliceToDistance(slice + 1);
        float thickness = dist - previousDistance;
        previousDistance = dist;
        float4 medium = FroxelCurrent[uint3(id.xy, slice)];
        float extinction = max(medium.a, 0.0000001f);
        float sliceTransmittance = exp(-extinction * thickness);
        float tau = extinction * thickness;
        float integral = tau < 0.001 ? thickness * (1 - 0.5 * tau) : (1 - sliceTransmittance) / extinction;
        accumulated += transmittance * medium.rgb * integral;
        transmittance *= sliceTransmittance;
        IntegratedOut[uint3(id.xy, slice)] = float4(FogStorageRadiance(accumulated), transmittance);
    }
}

float4 SampleIntegratedFog(float2 uv, float dist)
{
    float coordinate = DistanceToSliceCoordinate(dist) * FroxelExtent.z; // スライス単位
    // スライス z は奥の境界（z + 1）までの積分値を格納する。
    float4 fog =
        FroxelIntegrated.SampleLevel(LinearClamp, float3(uv, saturate((coordinate - 0.5f) / FroxelExtent.z)), 0);
    if (coordinate < 1)
    {
        fog = lerp(float4(0, 0, 0, 1), fog, saturate(dist / SliceToDistance(1)));
    }
    return fog;
}

// ---------------------------------------------------------------------------------------------
// 3. 合成：シーン → PostA（フォグ）。背景にはボリュームの最遠端を使う。
// ---------------------------------------------------------------------------------------------
[numthreads(8, 8, 1)] void Composite(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= Extent.xy))
    {
        return;
    }
    float4 color = SceneColor[id.xy];
    float depth = SceneDepth[id.xy];
    bool physicalSkyPixel = depth <= 0.0f && (Features.x & 2u) != 0 && (Features.x & 4u) == 0;
    if ((Features.x & 1u) != 0 && !physicalSkyPixel)
    {
        float2 uv = (id.xy + 0.5f) / Extent.xy;
        float dist = depth <= 0.0f ? FogDepth.y
                                   : length(WorldFromDepth(uv, depth) - CameraRayOrigin(uv, CameraPosition.xyz, InvViewProjection));
        // 時間固定の 4x4 Bayer 2D ディザーで、カメラ移動時のフレーム間ちらつきを出さずに
        // フロクセル三線形補間の境界を目立たなくする。
        const float bayer4x4[16] = {
            0.03125f, 0.53125f, 0.15625f, 0.65625f,
            0.78125f, 0.28125f, 0.90625f, 0.40625f,
            0.21875f, 0.71875f, 0.09375f, 0.59375f,
            0.96875f, 0.46875f, 0.84375f, 0.34375f
        };
        uint2 cellX = id.xy & 3u;
        uint2 cellY = (id.xy + uint2(2u, 1u)) & 3u;
        float2 ditherOffset = float2(bayer4x4[cellX.y * 4u + cellX.x] - 0.5f,
                                     bayer4x4[cellY.y * 4u + cellY.x] - 0.5f) /
                              float2(Extent.xy);
        float4 fog = SampleIntegratedFog(uv + ditherOffset, dist);
        // 雲より遠い霧の散乱光は雲を通過した分だけ見える。雲の裏側の明るい
        // フロクセルをそのまま手前に合成すると、厚い雲の下まで光が届いてしまう。
        [branch] if ((Features.x & 4u) != 0 && CloudQuality.z == 0)
        {
            float2 distances = ResolvedCloudDepth.SampleLevel(LinearClamp, uv, 0);
            if (distances.y > 0 && distances.y < dist)
            {
                float4 cloud = ResolvedCloud.SampleLevel(LinearClamp, uv, 0);
                float4 front = SampleIntegratedFog(uv + ditherOffset, distances.y);
                fog.rgb = lerp(front.rgb, fog.rgb, saturate(cloud.a));
                // 雲自体の散乱光には手前の霧の減衰だけを適用する。
                fog.rgb += max(front.a - fog.a, 0) * cloud.rgb;
            }
        }
        // 個別に収まるシーン色とフォグも、足すと PostA の FP16 範囲を超えうる。
        color.rgb = FogStorageRadiance(color.rgb * fog.a + fog.rgb);
    }
    PostAOut[id.xy] = color;
}

// ---------------------------------------------------------------------------------------------
// 4. 自動露出：対数輝度ヒストグラム → パーセンタイル平均 → 時間方向の順応。
// ---------------------------------------------------------------------------------------------
groupshared uint SharedHistogram[kHistogramBins];
#include "LocalExposure.hlsli"

[numthreads(64, 1, 1)] void HistogramClear(uint3 id : SV_DispatchThreadID) {
    if (id.x < kHistogramBins)
    {
        Histogram[id.x] = 0;
    }
}

// ビン数は64。範囲外を黒のビン0と区別し、奇数サイズの端でも標本数を変えない。
uint ExposureMeterBin(uint2 pixel)
{
    if (any(pixel >= Extent.xy))
        return kHistogramBins;
    float luminance = dot(PostA[pixel].rgb, float3(0.2126f, 0.7152f, 0.0722f));
    uint bin = 0;
    if (luminance > 0.000001f)
    {
        float normalized = saturate((log2(luminance) - ExposureParams.x) / ExposureParams.y);
        bin = 1u + (uint)(normalized * (kHistogramBins - 2));
    }
    return bin;
}

void AddExposureSamples(uint bin, uint count)
{
    if (bin < kHistogramBins)
        InterlockedAdd(SharedHistogram[bin], count);
}

[numthreads(8, 8, 1)]
void HistogramBuild(uint3 id : SV_DispatchThreadID, uint index : SV_GroupIndex, uint3 group : SV_GroupID)
{
    SharedHistogram[index] = 0;
    GroupMemoryBarrierWithGroupSync();

    // 同じ32×32領域の偶数座標を4点ずつ担当し、4点が同じビンなら一度に加算する。
    uint2 origin = id.xy * 4u;
    uint4 bins = uint4(ExposureMeterBin(origin), ExposureMeterBin(origin + uint2(2, 0)),
                       ExposureMeterBin(origin + uint2(0, 2)), ExposureMeterBin(origin + uint2(2, 2)));
    [branch] if (all(bins == bins.x))
        AddExposureSamples(bins.x, 4u);
    else
    {
        [unroll] for (uint i = 0; i < 4; ++i)
            AddExposureSamples(bins[i], 1u);
    }

    GroupMemoryBarrierWithGroupSync();
    uint count = SharedHistogram[index];
    if (count != 0)
        InterlockedAdd(Histogram[index], count);
    if (index == 0 && LocalExposureParams.z > 0.0f)
        StoreLocalExposureTile(group.xy);
}

[numthreads(64, 1, 1)] void ExposureAdapt(uint3 id : SV_DispatchThreadID, uint index : SV_GroupIndex) {
    SharedHistogram[index] = Histogram[index];
    GroupMemoryBarrierWithGroupSync();
    if (index != 0)
    {
        return;
    }
    // 黒いピクセル（ビン 0）を除き、下位と上位のパーセンタイル間で平均する。
    uint total = 0;
    [loop] for (uint bin = 1; bin < kHistogramBins; ++bin)
    {
        total += SharedHistogram[bin];
    }
    float low = total * ExposureLimits.z;
    float high = total * ExposureLimits.w;
    float sum = 0;
    float weight = 0;
    float cumulative = 0;
    [loop] for (uint bucket = 1; bucket < kHistogramBins; ++bucket)
    {
        float count = SharedHistogram[bucket];
        float begin = cumulative;
        cumulative += count;
        float used = max(min(cumulative, high) - max(begin, low), 0);
        float log2Luminance = ExposureParams.x + (bucket - 0.5f) / (kHistogramBins - 2) * ExposureParams.y;
        sum += log2Luminance * used;
        weight += used;
    }
    float averageLuminance = weight > 0 ? exp2(sum / weight) : 0.18f;
    float target = 0.18f * exp2(ExposureParams.z) / max(averageLuminance, 0.0001f);
    target = clamp(target, ExposureLimits.x, ExposureLimits.y);
    float previous = ExposureState[0];
    bool initialized =
        FogAmbientColor.w < 0.5f && ExposureState[2] > 0.5f && previous > 0 && !isnan(previous) && !isinf(previous);
    // 対数空間で順応させる。目と同様、明るくなる速度は暗くなる速度より遅い。
    float speed = ExposureParams.w * (target > previous ? 0.6f : 1.0f);
    float blend = 1 - exp(-CameraPosition.w * speed);
    float exposure = initialized ? exp2(lerp(log2(previous), log2(target), blend)) : target;
    ExposureState[0] = exposure;
    ExposureState[1] = averageLuminance;
    ExposureState[2] = 1;
    if (LocalExposureParams.z > 0.0f)
    {
        // Use adapted EV near equilibrium, but keep the pivot close to the
        // measured value for camera cuts, extreme exposure limits and flat fields.
        float measured = log2(averageLuminance);
        float adapted = log2(0.18f) + ExposureParams.z - log2(exposure);
        ExposureState[3] = clamp(adapted, measured - 0.25f, measured + 0.25f);
    }
}

float CurrentExposure(uint2 pixel, float3 color)
{
    float global = Features.y != 0 ? max(ExposureState[0], 0.000001f) : 1;
    return global * LocalExposureGain(pixel, color);
}

// ---------------------------------------------------------------------------------------------
// 5. 解決：モーションブラーと露出、PostA → PostB。
// ---------------------------------------------------------------------------------------------
struct MotionTap
{
    float3 color;
    float reach;
    bool behind;
};
MotionTap ReadMotionTap(int2 pixel, float centerDepth)
{
    MotionTap result;
    result.color = PostA[pixel].rgb;
    result.behind = SceneDepth[pixel] <= centerDepth + 0.00002f;
    result.reach = 0;
    [branch] if (!result.behind)
    {
        float2 sampleVelocity = SceneVelocity[pixel].zw * Extent.xy * MotionBlurParams.x;
        result.reach = sqrt(dot(sampleVelocity, sampleVelocity)) * 0.5f;
    }
    return result;
}
// 同じテクセルを共有しても、前景の重みは元の距離 t ごとに計算する。
void AccumulateMotionTap(MotionTap tap, float t, float velocityLength, inout float3 sum, inout float weightSum)
{
    float weight = tap.behind ? 1 : saturate(tap.reach - abs(t) * velocityLength + 1);
    sum += tap.color * weight;
    weightSum += weight;
}

float4 ResolvePixel(uint3 id)
{
    if (any(id.xy >= Extent.xy))
    {
        return 0;
    }
    float4 center = PostA[id.xy];
    float3 color = center.rgb;
    if (Features.z != 0)
    {
        float2 velocity = SceneVelocity[id.xy].zw * Extent.xy * MotionBlurParams.x; // ピクセル単位
        float velocityLength = sqrt(dot(velocity, velocity));
        if (velocityLength > 0.5f)
        {
            velocity *= min(velocityLength, MotionBlurParams.y) / velocityLength;
            float centerDepth = SceneDepth[id.xy];
            uint samples = (uint)MotionBlurParams.z;
            float offset = Hash(id.x * 3u + id.y * 7919u + Extent.z) - 0.5f;
            float3 sum = color;
            float weightSum = 1;
            // 既定の8タップでは低速時に同じテクセルを何度も読む。隣接ペアの読み取りだけを
            // 共有し、連続距離による重みと加算順は変えない。
            [branch] if (samples == 8u)
            {
                [unroll] for (uint index = 0; index < 8u; index += 2u)
                {
                    float t0 = ((index + 0.5f + offset) / 8.0f) - 0.5f;
                    float t1 = ((index + 1u + 0.5f + offset) / 8.0f) - 0.5f;
                    int2 p0 = clamp(int2(id.xy + velocity * t0), 0, int2(Extent.xy) - 1);
                    int2 p1 = clamp(int2(id.xy + velocity * t1), 0, int2(Extent.xy) - 1);
                    MotionTap tap = ReadMotionTap(p0, centerDepth);
                    AccumulateMotionTap(tap, t0, velocityLength, sum, weightSum);
                    [branch] if (any(p1 != p0))
                        tap = ReadMotionTap(p1, centerDepth);
                    AccumulateMotionTap(tap, t1, velocityLength, sum, weightSum);
                }
            }
            else
            {
                [loop] for (uint index = 0; index < samples; ++index)
                {
                    float t = ((index + 0.5f + offset) / samples) - 0.5f;
                    int2 samplePixel = clamp(int2(id.xy + velocity * t), 0, int2(Extent.xy) - 1);
                    AccumulateMotionTap(ReadMotionTap(samplePixel, centerDepth), t, velocityLength, sum, weightSum);
                }
            }
            color = sum / weightSum;
        }
    }
    return float4(color * CurrentExposure(id.xy, color), center.a);
}

// ---------------------------------------------------------------------------------------------
// 6. 被写界深度（散布を収集で近似、黄金角の円盤）、PostB → PostA。
// ---------------------------------------------------------------------------------------------
float CircleOfConfusion(float2 uv, float depth)
{
    float dist = depth <= 0.0f ? 100000.0f
                               : length(WorldFromDepth(uv, depth) - CameraRayOrigin(uv, CameraPosition.xyz, InvViewProjection));
    float focus = max(DofParams.x, 0.05f);
    float blur = saturate((abs(dist - focus) - DofParams.y * 0.5f) / focus);
    return blur * DofParams.z * (dist < focus ? DofParams.w : 1.0f);
}

Texture2D<float4> HalfResolveInput : register(t0, space11);
Texture2D<float4> HalfDofInput : register(t1, space11);
RWTexture2D<float4> HalfResolveOutput : register(u0, space11);
RWTexture2D<float4> HalfDofOutput : register(u1, space11);

cbuffer HalfLensConstants : register(b2)
{
    uint HalfWidth, HalfHeight, HalfHasDof, HalfPadding;
};

static bool UseHalfDofSource = false;

float4 DofSource(int2 pixel)
{
    if (UseHalfDofSource)
    {
        return HalfResolveInput.Load(int3(clamp(pixel / 2, 0, int2(HalfWidth, HalfHeight) - 1), 0));
    }
    return PostB.Load(int3(pixel, 0));
}

// 16x16 output tile + a 4px or 12px halo. Only DepthOfFieldTiled uses LDS;
// the legacy full- and half-resolution entry points keep the direct reads.
groupshared float2 DofTileGeometry[40 * 40];
static bool UseDofTile = false;
static int2 DofTileOrigin;

float2 SceneDofGeometry(int2 p)
{
    float depth = SceneDepth[p];
    return float2(depth, CircleOfConfusion((p + 0.5f) / Extent.xy, depth));
}

float2 LoadDofGeometry(int2 p)
{
    if (UseDofTile)
    {
        uint2 local = uint2(p - DofTileOrigin);
        return DofTileGeometry[local.y * 40u + local.x];
    }
    return SceneDofGeometry(p);
}

float4 DepthOfFieldPixel(uint3 id)
{
    if (any(id.xy >= Extent.xy))
    {
        return 0;
    }
    float2 centerGeometry = LoadDofGeometry(int2(id.xy));
    float centerDepth = centerGeometry.x;
    float centerCoc = centerGeometry.y;
    float4 center = DofSource(int2(id.xy));
    float searchRadius = DofParams.z;
    float centerWeight = 1 / max(centerCoc * centerCoc, 1);
    float3 sum = center.rgb * centerWeight;
    float weightSum = centerWeight;
    const uint kSamples = 32;
    float rotation = Hash(id.x + id.y * 7919u) * 6.2831853f;
    [loop] for (uint index = 0; index < kSamples; ++index)
    {
        float radius = sqrt((index + 0.5f) / kSamples) * searchRadius;
        float angle = index * 2.39996323f + rotation;
        float2 offset = float2(cos(angle), sin(angle)) * radius;
        int2 samplePixel = clamp(int2(id.xy + offset), 0, int2(Extent.xy) - 1);
        float2 sampleGeometry = LoadDofGeometry(samplePixel);
        float sampleDepth = sampleGeometry.x;
        float sampleCoc = sampleGeometry.y;
        // サンプル自身のぼけ円盤がこのピクセルを覆う場合に寄与する。中心より奥のサンプルは
        // 中心のぼけ量で制限し、合焦した前景の鮮明さを保つ。
        float coverage = sampleDepth < centerDepth ? min(sampleCoc, centerCoc) : sampleCoc;
        float weight = saturate(coverage - radius + 1) / max(coverage * coverage, 1);
        sum += DofSource(samplePixel).rgb * weight;
        weightSum += weight;
    }
    return float4(sum / weightSum, center.a);
}

[numthreads(8, 8, 1)] void Resolve(uint3 id : SV_DispatchThreadID) {
    if (all(id.xy < uint2(Extent.xy)))
    {
        PostBOut[id.xy] = ResolvePixel(id);
    }
}

[numthreads(8, 8, 1)] void DepthOfField(uint3 id : SV_DispatchThreadID)
{
    if (all(id.xy < uint2(Extent.xy)))
    {
        PostAOut[id.xy] = DepthOfFieldPixel(id);
    }
}

// All lanes contribute, including the edge of a partial 16x16 view tile.
[numthreads(16, 16, 1)]
void DepthOfFieldTiled(uint3 id : SV_DispatchThreadID, uint3 group : SV_GroupID, uint lane : SV_GroupIndex)
{
    const int2 last = int2(Extent.xy) - 1;
    // Uniform, constant-pitch loops avoid a varying integer division in the 32 taps.
    if (DofParams.z <= 4.0f)
    {
        DofTileOrigin = int2(group.xy * 16u) - 4;
        for (uint i = lane; i < 24u * 24u; i += 256u)
        {
            uint2 t = uint2(i % 24u, i / 24u);
            DofTileGeometry[t.y * 40u + t.x] = SceneDofGeometry(clamp(DofTileOrigin + int2(t), 0, last));
        }
    }
    else
    {
        DofTileOrigin = int2(group.xy * 16u) - 12;
        for (uint i = lane; i < 40u * 40u; i += 256u)
        {
            uint2 t = uint2(i % 40u, i / 40u);
            DofTileGeometry[i] = SceneDofGeometry(clamp(DofTileOrigin + int2(t), 0, last));
        }
    }
    GroupMemoryBarrierWithGroupSync();
    UseDofTile = true;
    if (all(id.xy < uint2(Extent.xy)))
    {
        PostAOut[id.xy] = DepthOfFieldPixel(id);
    }
}

[numthreads(8, 8, 1)] void ResolveHalf(uint3 id : SV_DispatchThreadID) {
    if (id.x >= HalfWidth || id.y >= HalfHeight)
    {
        return;
    }
    HalfResolveOutput[id.xy] = ResolvePixel(uint3(min(id.xy * 2 + 1, uint2(Extent.xy) - 1), 0));
}[numthreads(8, 8, 1)] void DofHalf(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= HalfWidth || id.y >= HalfHeight)
    {
        return;
    }
    UseHalfDofSource = true;
    HalfDofOutput[id.xy] = DepthOfFieldPixel(uint3(min(id.xy * 2 + 1, uint2(Extent.xy) - 1), 0));
}
[numthreads(8, 8, 1)] void UpsampleLens(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= uint2(Extent.xy)))
    {
        return;
    }
    float depth = SceneDepth[id.xy];
    float2 position = (float2(id.xy) - 1) * .5;
    int2 base = int2(floor(position));
    float2 fraction = frac(position);
    float4 sum = 0;
    float weights = 0;
    [unroll] for (uint y = 0; y < 2; ++y)
    {
        [unroll] for (uint x = 0; x < 2; ++x)
        {
            int2 low = clamp(base + int2(x, y), 0, int2(HalfWidth, HalfHeight) - 1);
            uint2 full = min(uint2(low) * 2 + 1, uint2(Extent.xy) - 1);
            float geometry = exp2(-abs(SceneDepth[full] - depth) / max(2e-5, abs(depth) * .02));
            float2 spatial = lerp(1 - fraction, fraction, float2(x, y));
            float weight = spatial.x * spatial.y * geometry;
            float4 color = HalfHasDof != 0 ? HalfDofInput.Load(int3(low, 0)) : HalfResolveInput.Load(int3(low, 0));
            sum += color * weight;
            weights += weight;
        }
    }
    float4 full = PostA.Load(int3(id.xy, 0));
    full.rgb *= CurrentExposure(id.xy, full.rgb);
    float motion = Features.z != 0 ? length(SceneVelocity[id.xy].zw * Extent.xy * MotionBlurParams.x) : 0;
    float coc = HalfHasDof != 0 ? CircleOfConfusion((id.xy + .5) / Extent.xy, depth) : 0;
    float blend = saturate(max(motion, coc) - .5);
    PostBOut[id.xy] = weights > 1e-5 ? lerp(full, sum / weights, blend) : full;
}
