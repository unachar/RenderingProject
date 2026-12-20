#ifndef HEIGHT_FOG_HLSLI
#define HEIGHT_FOG_HLSLI
// =============================================================================================
// 高さフォグの媒質（HeightFogParams0..4。CPU 側は source/rendering/heightfogconstants.h）
//   消散係数 σt(y) = σ0 · exp(-max(y - 基準高度, 0) / スケールハイト)。霧粒は波長より十分大きいので
//   消散は灰色（波長に依存しない）。大気パス（AtmosphereGBufferPS）、地表の照明（SurfaceLighting）、
//   雲の合成（CloudCompositePS）、フロクセルフォグ（AdvancedEffectsCS）が共有する。
//   定数はインクルード側で同じ名前の HeightFogParams0..4 として宣言しておく。
// =============================================================================================

bool HeightFogEnabled()
{
    return HeightFogParams0.x > 0.5f && HeightFogParams0.y > 0.0f;
}

float HeightFogExtinctionAt(float worldHeight)
{
    return HeightFogParams0.y * exp(-max(worldHeight - HeightFogParams0.z, 0.0f) / HeightFogParams0.w);
}

// 直線区間の光学的厚さ。端点の高さは基準高度からの相対値。基準高度より下は密度一定。
float HeightFogOpticalDepth(float relativeHeight0, float relativeHeight1, float pathLength)
{
    float scaleHeight = HeightFogParams0.w;
    float low = min(relativeHeight0, relativeHeight1);
    float high = max(relativeHeight0, relativeHeight1);
    if (high <= 0.0f)
    {
        return HeightFogParams0.y * pathLength;
    }

    float belowLength = 0.0f;
    if (low < 0.0f)
    {
        belowLength = pathLength * (-low) / (high - low);
        low = 0.0f;
    }
    float aboveLength = pathLength - belowLength;
    float heightChange = high - low;
    // ∫ exp(-h(t) / H) dt を閉じた式で求める。ほぼ水平なら中点の密度で近似する。
    float aboveDepth = heightChange < 0.001f * scaleHeight
                           ? exp(-0.5f * (low + high) / scaleHeight) * aboveLength
                           : aboveLength * scaleHeight * (exp(-low / scaleHeight) - exp(-high / scaleHeight)) /
                                 heightChange;
    return HeightFogParams0.y * (belowLength + aboveDepth);
}

// ---------------------------------------------------------------------------------------------
// 不均一な霧：密度の平均を 1 に保つ 3D バリューノイズ（3 オクターブ）。風で流す。
//   格子は 256 周期で繰り返し、CPU は風によるオフセットを同じ周期で畳む（精度の劣化を防ぐ）。
// ---------------------------------------------------------------------------------------------
float HeightFogHashCell(int3 cell)
{
    uint3 wrapped = (uint3)(cell & 255);
    uint hash = wrapped.x * 73856093u ^ wrapped.y * 19349663u ^ wrapped.z * 83492791u;
    hash = (hash ^ 61u) ^ (hash >> 16);
    hash *= 9u;
    hash ^= hash >> 4;
    hash *= 0x27d4eb2du;
    hash ^= hash >> 15;
    return (float)(hash & 0x00ffffffu) / 16777215.0f;
}

float HeightFogValueNoise(float3 position)
{
    int3 cell = (int3)floor(position);
    float3 f = frac(position);
    // 5 次エルミート補間で格子境界の C2 連続性を保ち、霧の層に格子縞が出ないようにする。
    float3 w = f * f * f * (f * (f * 6.0f - 15.0f) + 10.0f);
    float c000 = HeightFogHashCell(cell);
    float c100 = HeightFogHashCell(cell + int3(1, 0, 0));
    float c010 = HeightFogHashCell(cell + int3(0, 1, 0));
    float c110 = HeightFogHashCell(cell + int3(1, 1, 0));
    float c001 = HeightFogHashCell(cell + int3(0, 0, 1));
    float c101 = HeightFogHashCell(cell + int3(1, 0, 1));
    float c011 = HeightFogHashCell(cell + int3(0, 1, 1));
    float c111 = HeightFogHashCell(cell + int3(1, 1, 1));
    float bottom = lerp(lerp(c000, c100, w.x), lerp(c010, c110, w.x), w.y);
    float top = lerp(lerp(c001, c101, w.x), lerp(c011, c111, w.x), w.y);
    return lerp(bottom, top, w.z);
}

// 密度に掛ける倍率（平均 1、0 以上）。むらが 0 なら 1 を返す。
// 2 オクターブの 5 次補間ノイズで自然な層状の霧の揺らぎを保ちつつ、ステップあたりの計算量を 33% 削減する。
float HeightFogDensityVariation(float3 worldPosition)
{
    float amount = saturate(HeightFogParams3.x);
    [branch] if (amount <= 0.0f)
    {
        return 1.0f;
    }
    // 水平方向に長く、鉛直方向に薄い塊にする（谷霧・層雲状に広がる）。
    float3 cellPosition = worldPosition * HeightFogParams3.y * float3(1.0f, 2.4f, 1.0f);
    cellPosition.xz += HeightFogParams3.zw;
    float fbm = 0.6667f * HeightFogValueNoise(cellPosition) +
                0.3333f * HeightFogValueNoise(cellPosition * 2.11f + float3(17.1f, 9.3f, 31.7f));
    return max(1.0f + amount * (2.0f * fbm - 1.0f) * 1.5f, 0.0f);
}

float HeightFogLocalExtinction(float3 worldPosition)
{
    return HeightFogExtinctionAt(worldPosition.y) * HeightFogDensityVariation(worldPosition);
}

// ---------------------------------------------------------------------------------------------
// 位相関数と多重散乱
//   Cornette-Shanks（AtmosphereLutCommon の CornetteShanksMiePhase と同じ式）。
//   多重散乱は Wrenninge et al. 2013 の近似：オクターブ i ごとに、散乱 b^i、消散 a^i、異方性 g·c^i で
//   単一散乱を足し合わせる（a = c = 0.5、b = 0.5 × 強さ。b ≤ a でエネルギーが増えない）。
//   高次の散乱ほど遮蔽物の影の中へ回り込むので、シーンの影の効きを弱める。
// ---------------------------------------------------------------------------------------------
float HeightFogPhase(float cosine, float g)
{
    float gClamped = clamp(g, -0.95f, 0.95f);
    float g2 = gClamped * gClamped;
    float numerator = 3.0f * (1.0f - g2) * (1.0f + cosine * cosine);
    float denomBase = max(1.0f + g2 - 2.0f * gClamped * cosine, 0.0001f);
    float denominator = 8.0f * 3.14159265f * (2.0f + g2) * denomBase * sqrt(denomBase);
    return numerator / denominator;
}

static const int kHeightFogScatteringOctaves = 3;

// オクターブごとの（散乱の重み × 位相関数）。レイ上で角度は一定なので、レイごとに一度だけ求める。
float3 HeightFogSunPhases(float cosine)
{
    float g = HeightFogParams1.w;
    float scatterWeight = 0.45f * saturate(HeightFogParams4.x);
    return float3(HeightFogPhase(cosine, g), scatterWeight * HeightFogPhase(cosine, g * 0.48f),
                  scatterWeight * scatterWeight * HeightFogPhase(cosine, g * 0.18f));
}

// 太陽光の応答：Σ 位相 × 霧の自己遮蔽 × 影。sunOpticalDepth は太陽側の霧の光学的厚さ、
// sceneVisibility はシーンと雲の影（0..1）。
// 1 次散乱は正確な指数減衰で鋭い光芒と影を描き、高次散乱は深い霧層の中でも
// 日中の拡散光が完全に黒く潰れないよう減衰を緩和する。
float HeightFogSunResponse(float3 phases, float sunOpticalDepth, float sceneVisibility)
{
    float directTransmission = exp(-sunOpticalDepth);
    float secondTransmission = exp(-0.35f * min(sunOpticalDepth, 6.0f));
    float multiTransmission = exp(-0.12f * min(sunOpticalDepth, 8.0f));
    float response = phases.x * directTransmission * sceneVisibility;
    response += phases.y * secondTransmission * lerp(sceneVisibility, 1.0f, 0.30f);
    response += phases.z * multiTransmission * lerp(sceneVisibility, 1.0f, 0.55f);
    return response;
}

// ---------------------------------------------------------------------------------------------
// 空と地表からの光（等方位相で受ける平均放射輝度 ∫L·(1/4π) dω）
//   上半球は天頂と仰角 25 度の 4 方位の空の放射輝度の平均で近似し、下半球は地表
//   （アルベド 0.15 のランバート面）が太陽と空の光を照り返すとする。空の引き方はシェーダーごとに異なる。
// ---------------------------------------------------------------------------------------------
static const int kHeightFogSkySampleCount = 5;
static const float3 kHeightFogSkyDirections[kHeightFogSkySampleCount] = {
    float3(0.0f, 1.0f, 0.0f), float3(0.9063078f, 0.4226183f, 0.0f), float3(-0.9063078f, 0.4226183f, 0.0f),
    float3(0.0f, 0.4226183f, 0.9063078f), float3(0.0f, 0.4226183f, -0.9063078f)};

// upperRadiance：上の方向の空の放射輝度の平均（空の明るさと HeightFogParams2.w を掛けた後）。
float3 HeightFogAmbientFromSky(float3 upperRadiance, float3 towardSun, float3 sunIrradiance)
{
    const float groundAlbedo = 0.12f;
    const float pi = 3.14159265f;
    float3 groundIrradiance = sunIrradiance * saturate(towardSun.y) + pi * upperRadiance;
    float3 lower = groundAlbedo / pi * groundIrradiance;
    return 0.58f * upperRadiance + 0.42f * lower;
}

// 点から光源方向へ、霧を抜けるまでの光学的厚さ（平均密度。むらは光の経路では平均化して扱う）。
// 密度が e^-20 以下になる高さまでを積分する。水平に近い光は 100 km で打ち切る。
float HeightFogLightOpticalDepth(float3 worldPosition, float3 towardLight)
{
    if (!HeightFogEnabled())
    {
        return 0.0f;
    }
    float relativeHeight = worldPosition.y - HeightFogParams0.z;
    float topHeight = max(relativeHeight, 0.0f) + 20.0f * HeightFogParams0.w;
    const float maxLength = 100000.0f;
    float pathLength = towardLight.y > 0.0f ? min((topHeight - relativeHeight) / towardLight.y, maxLength) : maxLength;
    float endHeight = relativeHeight + towardLight.y * pathLength;
    return HeightFogOpticalDepth(relativeHeight, endHeight, pathLength);
}

// 点から光源方向へ、霧を抜けるまでの透過率（霧の層が太陽光を遮る＝霧の自己遮蔽、霧の下の地表の減光）。
float HeightFogLightTransmittance(float3 worldPosition, float3 towardLight)
{
    return exp(-HeightFogLightOpticalDepth(worldPosition, towardLight));
}
#endif
