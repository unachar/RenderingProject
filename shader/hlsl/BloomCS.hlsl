#include "noise.hlsl"
#include "WeatherRenderRay.hlsli"
#include "WeatherRainShaft.hlsli"
#include "WeatherLightning.hlsli"

// =============================================================================================
// BloomCS.hlsl - 物理ベースのブルーム（二重フィルターのミップチェーン）、レンズフレア、画面空間の
// 雨と雪。AdvancedEffects 内でトーンマッピング前の線形 HDR シーンへ適用する。
// BloomDownsample：13 タップのフィルター（Jimenez 2014、CoD:AW）。レベル 0 ではソフトなしきい値と
// Karis 平均を加えて輝点ノイズを抑える。
// BloomUpsample：3x3 テント、up[i] = down[i] + tent(up[i+1]) * radius
// BloomCombine：エネルギー保存の合成 + レンズフレア（Chapman のゴーストとハロー）+ 天候。
// =============================================================================================
cbuffer BloomConstants : register(b0)
{
    uint2 DestinationSize;
    uint2 SourceSize;
    float Threshold;     // 0 = しきい値なし
    float Radius;        // アップサンプリングの散布量
    float Intensity;     // 最終的な合成量
    float Normalization; // Coarse fraction during upsample; final bloom scale during combine
    float FlareIntensity;
    float FlareHalo;
    float RainIntensity;
    float SnowIntensity;
    float Time;
    float WindX;
    uint FirstLevel;
    // bit0 = ブルーム、bit1 = フレア、bit2 = 雨、bit3 = 雪、bit4 = 太陽のレンズフレア、bit5 = ディフュージョン、
    // bit6 = 月のレンズフレア、bit7 = 雲の透過率（t4）、bit8 = 遠景雨柱、bit9 = 雷
    // bit10: source SRVs are private, finite FP16 mip outputs (down/up passes only).
    uint Flags;
    float DiffusionAmount;
    float DiffusionRadius; // 出力解像度のピクセル
    float2 DiffusionPad;
};

// 太陽・月のレンズフレア（AdvancedEffects::FlareSourceConstants と同じ並び）
struct FlareSource
{
    float2 Uv;        // 光源の画面 UV（画面外のこともある）
    float Visible;    // 画面内 / 高度によるフェード
    float Aspect;     // 幅 / 高さ
    float3 Color;     // 光源の色 × 強度（線形 HDR。露出前のシーンと同じ単位なので、露出も同じだけ掛かる）
    float Intensity;
    float Glare;
    float Starburst;
    float Ghosts;
    float Halo;
    float Anamorphic;
    float Blades;     // 絞り羽根の枚数
    float Rotation;   // 絞り多角形の頂点の向き（センサー固定）
    float DiscRadius; // 円盤の半径（画面の高さ基準の UV）
};

cbuffer SunFlareConstants : register(b1)
{
    FlareSource Sun;
};

cbuffer MoonFlareConstants : register(b2)
{
    FlareSource Moon;
};

cbuffer WeatherWorldConstants : register(b3)
{
    float4x4 WeatherInvRelativeViewProjection;
    float4 WeatherRaySettings;
    float4 WeatherBandA, WeatherBandB;
    uint2 WeatherBandId;
    float WeatherFallDriftM, WeatherPixelCone;
    float4 WeatherRainRadiance;
    float4 WeatherObserverDeltaM;
    WeatherLightningGpu WeatherStrike;
};

Texture2D<float4> Source0 : register(t0);
Texture2D<float4> Source1 : register(t1);
Texture2D<float4> Source2 : register(t2);
Texture2D<float> SceneDepth : register(t3);
Texture2D<float4> CloudScatteringTransmittance : register(t4); // RGB = 雲の散乱、A = 視線方向の透過率
Texture2D<float4> FrameFlareVisibility : register(t5);
RWTexture2D<float4> Destination : register(u0);
SamplerState LinearClamp : register(s0);


// HDR render targets may contain a saturated highlight or an invalid upstream
// sample. Do not let it contaminate the whole mip chain or diffusion image.
// bit10 is set only for validated FP16 surfaces that this chain wrote earlier.
// Keep the defensive paths for arbitrary scene SRVs and standalone callers.
static const uint kBloomBoundedMipInput = 1u << 10u;
static const float kBloomHalfLimit = 65504.0f;
float BloomFiniteChannel(float value)
{
    return (asuint(value) & 0x7fffffffu) >= 0x7f800000u ? 0.0f
                                                        : clamp(value, -kBloomHalfLimit, kBloomHalfLimit);
}
float3 BloomFiniteHdr(float3 color)
{
    return float3(BloomFiniteChannel(color.r), BloomFiniteChannel(color.g), BloomFiniteChannel(color.b));
}

static const float3 kLuma = float3(0.2126f, 0.7152f, 0.0722f);

// Keep the filter arithmetic in FP32. The mip surfaces remain FP16.
float KarisWeight(float3 color)
{
    return 1.0f / (1.0f + max(dot(color, kLuma), 0.0f));
}

float3 SoftThreshold(float3 color)
{
    if (Threshold <= 0.0f)
    {
        return color;
    }
    // しきい値の計算はスカラー 1 回なので float で行い、係数だけ 16bit に戻す。
    float brightness = max(color.r, max(color.g, color.b));
    float knee = Threshold * 0.5f;
    float soft = clamp(brightness - Threshold + knee, 0.0f, 2.0f * knee);
    soft = soft * soft / (4.0f * knee + 0.00001f);
    float contribution = max(soft, brightness - Threshold) / max(brightness, 0.00001f);
    return color * contribution;
}

float3 SampleSource0(float2 uv, bool boundedMip)
{
    float3 sampleValue = Source0.SampleLevel(LinearClamp, uv, 0).rgb;
    return boundedMip ? sampleValue : BloomFiniteHdr(sampleValue);
}

float3 SampleSource1(float2 uv, bool boundedMip)
{
    float3 sampleValue = Source1.SampleLevel(LinearClamp, uv, 0).rgb;
    return boundedMip ? sampleValue : BloomFiniteHdr(sampleValue);
}

// 4 値の平均（逐次加算でオーバーフローしない）
float3 Average4(float3 a, float3 b, float3 c, float3 d)
{
    const float quarter = 0.25f;
    return a * quarter + b * quarter + c * quarter + d * quarter;
}

float4 FilterBloomDownsample(uint3 id, bool boundedMip)
{
    float2 uv = (id.xy + 0.5f) / DestinationSize;
    float2 t = 1.0f / SourceSize;
    float3 a = SampleSource0(uv + t * float2(-2, -2), boundedMip);
    float3 b = SampleSource0(uv + t * float2(0, -2), boundedMip);
    float3 c = SampleSource0(uv + t * float2(2, -2), boundedMip);
    float3 d = SampleSource0(uv + t * float2(-2, 0), boundedMip);
    float3 e = SampleSource0(uv, boundedMip);
    float3 f = SampleSource0(uv + t * float2(2, 0), boundedMip);
    float3 g = SampleSource0(uv + t * float2(-2, 2), boundedMip);
    float3 h = SampleSource0(uv + t * float2(0, 2), boundedMip);
    float3 i = SampleSource0(uv + t * float2(2, 2), boundedMip);
    float3 j = SampleSource0(uv + t * float2(-1, -1), boundedMip);
    float3 k = SampleSource0(uv + t * float2(1, -1), boundedMip);
    float3 l = SampleSource0(uv + t * float2(-1, 1), boundedMip);
    float3 m = SampleSource0(uv + t * float2(1, 1), boundedMip);
    float3 result;
    // The only producer of the bounded-input flag is a non-first downsample,
    // so the fast branch never needs the threshold/anti-firefly prefilter.
    if (!boundedMip && FirstLevel != 0)
    {
        // 2x2 グループごとの Karis 平均で、チェーン全体から単独ピクセルの輝点ノイズを除く。
        float3 g0 = Average4(j, k, l, m);
        float3 g1 = Average4(a, b, d, e);
        float3 g2 = Average4(b, c, e, f);
        float3 g3 = Average4(d, e, g, h);
        float3 g4 = Average4(e, f, h, i);
        float w0 = KarisWeight(g0) * 0.5f;
        float w1 = KarisWeight(g1) * 0.125f;
        float w2 = KarisWeight(g2) * 0.125f;
        float w3 = KarisWeight(g3) * 0.125f;
        float w4 = KarisWeight(g4) * 0.125f;
        float3 weighted = g0 * w0 + g1 * w1 + g2 * w2 + g3 * w3 + g4 * w4;
        // All sanitized inputs are representable in FP16, so the sum
        // of these positive weights is at least 1 / (1 + 65504).
        result = weighted / (w0 + w1 + w2 + w3 + w4);
        result = SoftThreshold(result);
    }
    else
    {
        // 重みの総和は 1。逐次加算で中間値が最大値を超えない。
        const float corner = 0.03125f, edge = 0.0625f, inner = 0.125f;
        result = e * inner;
        result += a * corner + c * corner + g * corner + i * corner;
        result += b * edge + d * edge + f * edge + h * edge;
        result += j * inner + k * inner + l * inner + m * inner;
    }
    return float4(BloomFiniteHdr(max(result, 0.0f)), 1.0f);
}

[numthreads(8, 8, 1)] void BloomDownsample(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= DestinationSize))
    {
        return;
    }
    // One uniform branch per invocation instead of a branch at each texture tap.
    [branch] if ((Flags & kBloomBoundedMipInput) != 0)
        Destination[id.xy] = FilterBloomDownsample(id, true);
    else
        Destination[id.xy] = FilterBloomDownsample(id, false);
}

float4 FilterBloomUpsample(uint3 id, bool boundedMip)
{
    float2 uv = (id.xy + 0.5f) / DestinationSize;
    float2 t = 1.0f / SourceSize; // 下位の粗いレベルのサイズ
    // 3x3 テント（重み 4/16, 2/16, 1/16）。重みを先に掛けて加算する。
    const float centerWeight = 0.25f, edgeWeight = 0.125f, cornerWeight = 0.0625f;
    float3 tent = SampleSource1(uv, boundedMip) * centerWeight;
    tent += SampleSource1(uv + t * float2(-1, 0), boundedMip) * edgeWeight + SampleSource1(uv + t * float2(1, 0), boundedMip) * edgeWeight +
                SampleSource1(uv + t * float2(0, -1), boundedMip) * edgeWeight + SampleSource1(uv + t * float2(0, 1), boundedMip) * edgeWeight;
    tent += SampleSource1(uv + t * float2(-1, -1), boundedMip) * cornerWeight +
            SampleSource1(uv + t * float2(1, -1), boundedMip) * cornerWeight +
                SampleSource1(uv + t * float2(-1, 1), boundedMip) * cornerWeight + SampleSource1(uv + t * float2(1, 1), boundedMip) * cornerWeight;
    const float3 current = SampleSource0(uv, boundedMip);
    // A normalized mip is a weighted average, never a sum stored into FP16.
    // Older executables pass zero here; keep their legacy scaling bounded.
    const float3 result = Normalization > 0.0f ? lerp(current, tent, Normalization) : current + tent * Radius;
    return float4(BloomFiniteHdr(result), 1.0f);
}

[numthreads(8, 8, 1)] void BloomUpsample(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= DestinationSize))
    {
        return;
    }
    // One uniform branch per invocation instead of a branch at each texture tap.
    [branch] if ((Flags & kBloomBoundedMipInput) != 0)
        Destination[id.xy] = FilterBloomUpsample(id, true);
    else
        Destination[id.xy] = FilterBloomUpsample(id, false);
}

float3 LensFlare(float2 uv)
{
    float2 flipped = 1.0f - uv;
    float2 ghostVector = (0.5f - flipped) * 0.37f;
    float3 result = 0.0f;
    [unroll] for (int ghost = 0; ghost < 5; ++ghost)
    {
        float2 offset = frac(flipped + ghostVector * ghost);
        float weight = pow(saturate(1.0f - length(0.5f - offset) / 0.7071f), 8.0f);
        // 色収差：各チャンネルをゴーストの軸に沿って少しずらす。
        float2 shift = normalize(ghostVector + 0.00001f) * 0.006f;
        float3 sample =
            float3(Source2.SampleLevel(LinearClamp, offset + shift, 0).r, Source2.SampleLevel(LinearClamp, offset, 0).g,
                   Source2.SampleLevel(LinearClamp, offset - shift, 0).b);
        result += max(sample - 1.0f, 0.0f) * weight * (ghost == 0 ? 0.5f : 1.0f);
    }
    float2 haloVector = normalize(ghostVector + 0.00001f) * 0.42f;
    float2 haloUv = frac(flipped + haloVector);
    float haloWeight = pow(saturate(1.0f - length(0.5f - haloUv) / 0.7071f), 5.0f);
    result += max(Source2.SampleLevel(LinearClamp, haloUv, 0).rgb - 1.0f, 0.0f) * haloWeight * FlareHalo * 4.0f;
    // コーティングされた光学系に似た分光的な色調（中心は暖色、端は寒色）。
    float radial = length(uv - 0.5f) * 1.4f;
    return result * lerp(float3(1.0f, 0.85f, 0.7f), float3(0.6f, 0.75f, 1.0f), saturate(radial));
}

// 視差の異なる 3 層の落下する筋。シーンが照らされている場所ほど明るい。
// Cumulative area (in units of the total integral) of a squared triangular streak.
// Filtering the area, instead of clamping to a minimum width, preserves its energy.
float RainStreakCdf(float x)
{
    float tail = saturate(1.0f - abs(x));
    tail = 0.5f * tail * tail * tail;
    return x < 0.0f ? tail : 1.0f - tail;
}
float RainStreakCoverage(float x, float radius, float pixelWidth)
{
    if (pixelWidth < 0.01f * radius)
    {
        float value = saturate(1.0f - abs(x) / radius);
        return value * value;
    }
    float2 edges = (x + float2(-0.5f, 0.5f) * pixelWidth) / radius;
    float area = RainStreakCdf(edges.y) - RainStreakCdf(edges.x);
    return saturate(area * ((2.0f / 3.0f) * radius / pixelWidth));
}

float RainLayer(float2 uv, float scale, float speed, float slant, float seed)
{
    float2 p = float2((uv.x - (uv.y - 0.5f) * slant) * scale, uv.y * scale * 0.12f - Time * speed);
    float2 cell = floor(p);
    float2 local = frac(p);
    float random = Hash21(cell + seed);
    if (random > 0.35f)
    {
        return 0.0f;
    }
    float x = local.x - (0.2f + random * 1.6f);
    // Project one square pixel onto the streak normal (variance-matched box).
    float width = (scale / DestinationSize.y) * sqrt(1.0f + slant * slant);
    float streak = RainStreakCoverage(x, 1.0f / (scale * 0.9f), width);
    // Each tip stays inside its own hashed cell; it now fades on both sides of a row change.
    float y = local.y - random * 0.5f;
    float lengthMask = smoothstep(0.0f, 0.15f, y) * (1.0f - smoothstep(0.35f, 0.75f, y));
    return streak * lengthMask;
}

float SnowLayer(float2 uv, float scale, float speed, float seed, float aspect)
{
    float2 p = float2(uv.x * aspect, uv.y) * scale;
    p.y -= Time * speed;
    // A change in wind bends the paths about view centre. It must not translate
    // every flake by the new wind multiplied by the entire scene uptime.
    p.x += sin(Time * 0.7f + p.y * 0.8f + seed) * 0.35f - (uv.y - 0.5f) * scale * WindX * 0.35f;
    float2 cell = floor(p);
    float2 local = frac(p) - 0.5f;
    float random = Hash21(cell + seed);
    if (random > 0.45f)
    {
        return 0.0f;
    }
    float2 center = (float2(Hash21(cell + 3.1f + seed), Hash21(cell + 7.7f + seed)) - 0.5f) * 0.6f;
    float radius = 0.06f + random * 0.08f;
    // Broaden subpixel flakes and reduce amplitude by the matching area ratio.
    float pixelWidth = scale / DestinationSize.y;
    float radiusSq = radius * radius;
    float filteredSq = radiusSq + 0.60f * pixelWidth * pixelWidth;
    float distanceRatio = length(local - center) * rsqrt(filteredSq);
    return (1.0f - smoothstep(0.4f, 1.0f, distanceRatio)) * (radiusSq / filteredSq);
}

// =============================================================================================
// 太陽・月のレンズフレア（物理ベース。参照：実写の逆光）
//  ・可視度     : 円盤上の 64 点（面積が均等な黄金角らせん）で「深度で空か × 雲の透過率」を平均する。
//                 建物・木の裏や厚い雲では 0、薄い雲では透過率に応じて弱まり、円盤の一部だけの遮蔽も表せる。
//                 フレアの明るさは絞りに入る直達光の量に比例するので、全成分に可視度を掛ける
//  ・グレア     : 光学系の散乱によるにじみ（グレア拡散関数 ∝ 1/θ²）
//  ・光芒       : 多角形の絞りの各辺によるフラウンホーファー回折。辺に垂直な方向へ伸び、強度は距離の
//                 二乗に反比例する。羽根が偶数枚なら向かい合う辺が平行で N 本、奇数枚なら 2N 本。
//                 回折像の大きさは波長に比例するので、赤い成分ほど長く伸びる
//  ・ゴースト   : 2 枚のレンズ面の間の二重反射。光軸（画面中心）を通る直線上で、光源と反対側（倍率が負）
//                 または同じ側に、絞りの形の像として並ぶ。明るさ = 2 面の反射率の積 / 像の面積（光量保存）。
//                 反射率は単層 AR コートの薄膜干渉から波長ごとに求めるので、コートの色が付く
//  ・ハロー     : 光源を囲む淡い虹色のリング（任意）
//  ・ストリーク : アナモルフィックレンズ風の横長の光（任意）
//  強度はすべて「光源の色 × 強度 × 可視度」に比例する。露出前の線形 HDR に足すので、露出も光源と同じだけ掛かる
// =============================================================================================
groupshared float2 gs_SourceVisibility[64]; // x = 太陽、y = 月

static const float kPi = 3.14159265f;
static const float3 kWavelengths = float3(650.0f, 550.0f, 450.0f); // RGB の代表波長（nm）

// 正 N 角形（中心からの距離を多角形の外接円で正規化。頂点で 1）。頂点は角度 rotation + k * 2π / N
float PolygonDistance(float2 p, float blades, float rotation)
{
    const float sector = 2.0f * kPi / blades;
    const float angle = atan2(p.y, p.x) - rotation;
    const float local = angle - sector * floor(angle / sector) - sector * 0.5f; // 辺の中点で 0、頂点で ±sector / 2
    return length(p) * cos(local) / cos(sector * 0.5f);
}

// 光源の円盤上の 1 点が見えている割合（0～1）
float SourceVisibilityTap(FlareSource source, uint index)
{
    const float t = (index + 0.5f) / 64.0f;
    const float angle = index * 2.39996323f;
    const float radius = sqrt(t) * source.DiscRadius;
    const float2 uv = source.Uv + float2(cos(angle) / max(source.Aspect, 0.01f), sin(angle)) * radius;
    // 幾何遮蔽（逆 Z：空は深度 0）。バイリニア補間による稜線での深度漏れを防ぐため整数座標で直接読む。
    float geometry = 1.0f;
    if (all(uv >= 0.0f) && all(uv <= 1.0f))
    {
        uint depthWidth = 1u;
        uint depthHeight = 1u;
        SceneDepth.GetDimensions(depthWidth, depthHeight);
        int2 depthPixel = clamp((int2)floor(uv * float2(depthWidth, depthHeight)), int2(0, 0),
                                int2((int)depthWidth - 1, (int)depthHeight - 1));
        geometry = SceneDepth.Load(int3(depthPixel, 0)) <= 0.0f ? 1.0f : 0.0f;
    }
    // 雲の遮蔽：その方向の視線の透過率が、光源から届く直達光の割合そのもの。
    // 雲のレイマーチは透過率 1% で打ち切るため、そこを 0 とする。画面外は画面端の値で近似する
    float cloud = 1.0f;
    if ((Flags & 128u) != 0)
    {
        const float transmittance = CloudScatteringTransmittance.SampleLevel(LinearClamp, saturate(uv), 0).a;
        cloud = saturate((transmittance - 0.01f) / 0.99f);
    }
    return geometry * cloud;
}

// 多角形の絞りの回折スパイク
float3 DiffractionSpikes(float2 toSource, float blades, float rotation)
{
    const uint bladeCount = (uint)blades;
    const float sector = 2.0f * kPi / blades;
    // 偶数枚は向かい合う辺が平行なので、光条の向きは N / 2 通り（N 本）。奇数枚は N 通り（2N 本）
    const uint directions = (bladeCount & 1u) != 0 ? bladeCount : bladeCount / 2u;
    const float3 wavelengthScale = kWavelengths / 550.0f;
    const float3 width = 0.0012f * wavelengthScale; // 光条の幅（辺の長さに反比例、波長に比例）
    const float3 reach = 0.03f * wavelengthScale;   // 1/ρ² の裾が始まる距離（波長に比例）
    float3 result = 0.0f;
    [loop] for (uint edge = 0; edge < directions; ++edge)
    {
        // 辺の法線は隣り合う頂点の中間の向き
        const float normalAngle = rotation + (edge + 0.5f) * sector;
        const float2 normal = float2(cos(normalAngle), sin(normalAngle));
        const float along = abs(dot(toSource, normal)); // 光条に沿った距離（± の 2 本をまとめて扱う）
        const float across = dot(toSource, float2(-normal.y, normal.x));
        const float3 profile = exp(-(across * across) / (width * width));
        const float3 ratio = along / reach;
        result += profile / (1.0f + ratio * ratio);
    }
    return result;
}

// 単層 AR コート（MgF2、n = 1.38。設計波長 designWavelength で 1/4 波長厚）を付けたガラス面（n = 1.52）の反射率。
// 薄膜干渉：δ = π λ0 cosθt / λ、R = (r01² + r12² + 2 r01 r12 cos δ) / (1 + r01² r12² + 2 r01 r12 cos δ)
float3 CoatingReflectance(float designWavelength, float sinIncidence)
{
    const float filmIndex = 1.38f;
    const float r01 = (1.0f - filmIndex) / (1.0f + filmIndex);
    const float r12 = (filmIndex - 1.52f) / (filmIndex + 1.52f);
    const float sinFilm = sinIncidence / filmIndex;
    const float cosFilm = sqrt(saturate(1.0f - sinFilm * sinFilm));
    const float3 cosDelta = cos(kPi * designWavelength * cosFilm / kWavelengths);
    const float cross = 2.0f * r01 * r12;
    return (r01 * r01 + r12 * r12 + cross * cosDelta) / (1.0f + r01 * r01 * r12 * r12 + cross * cosDelta);
}

// 1 つのゴースト（絞りの形の像）。R/G/B で半径を少し変えて、縁に色収差を出す
float3 GhostShape(float2 p, float2 center, float radius, float blades, float rotation)
{
    float3 result;
    [unroll] for (int channel = 0; channel < 3; ++channel)
    {
        const float r = radius * (1.0f + (channel - 1) * 0.03f);
        const float d = PolygonDistance(p - center, blades, rotation) / r;
        const float body = smoothstep(1.0f, 0.85f, d);           // 内側はほぼ一様、縁はやわらかく
        const float rim = exp(-pow((d - 0.95f) * 14.0f, 2.0f)); // 縁で光が集まる（コースティクス）
        result[channel] = body * 0.85f + rim * 0.3f;
    }
    return result;
}

float3 SourceLensFlare(float2 uv, FlareSource source, float visibility)
{
    // アスペクト補正した、画面中心（光軸）基準の座標
    const float2 aspect = float2(source.Aspect, 1.0f);
    const float2 p = (uv - 0.5f) * aspect;
    const float2 light = (source.Uv - 0.5f) * aspect;
    const float2 toSource = p - light;
    const float distance = length(toSource);
    float3 result = 0.0f;

    // ---- グレア：芯の明るい点 + 広いにじみ（距離の逆二乗で減衰）
    const float core = 1.0f / (1.0f + pow(distance * 90.0f, 2.0f));
    const float veil = 1.0f / (1.0f + pow(distance * 9.0f, 2.0f));
    result += (core * 2.0f + veil * 0.12f) * source.Glare;

    // ---- 光芒：絞りの辺による回折
    if (source.Starburst > 0.0f)
    {
        result += DiffractionSpikes(toSource, source.Blades, source.Rotation) * 1.2f * source.Starburst;
    }

    // ---- ゴースト：光軸を通る直線上に、2 面間の反射像を並べる
    if (source.Ghosts > 0.0f)
    {
        // 光軸から離れるほど入射角が大きく（コートの色がずれる）、鏡筒の口径食でゴーストが欠ける
        const float offAxis = length(light);
        const float sinIncidence = saturate(offAxis * 0.6f);
        const float vignetting = saturate(1.0f - offAxis * 0.65f) * 0.65f + 0.35f;
        // x = 像の位置の倍率（光源の位置 × 倍率。負は光軸の反対側）、y = 像の半径、
        // z / w = 反射する 2 面の AR コートの設計波長（nm）
        static const float4 kGhostSurfaces[8] = {
            float4(-0.18f, 0.030f, 510.0f, 580.0f), float4(-0.42f, 0.055f, 600.0f, 470.0f),
            float4(-0.70f, 0.090f, 540.0f, 620.0f), float4(-1.05f, 0.045f, 460.0f, 560.0f),
            float4(-1.45f, 0.160f, 580.0f, 500.0f), float4(0.30f, 0.022f, 640.0f, 520.0f),
            float4(0.62f, 0.040f, 480.0f, 600.0f), float4(-2.00f, 0.240f, 530.0f, 450.0f)};
        // 光源の明るさ（色 × 強度）からセンサー上の光量への換算。全ゴーストで共通なので、相対的な明るさは
        // 反射率と像の面積だけで決まる
        const float kGhostFlux = 0.15f;
        float3 ghosts = 0.0f;
        [unroll] for (int ghost = 0; ghost < 8; ++ghost)
        {
            const float4 surface = kGhostSurfaces[ghost];
            const float2 center = light * surface.x;
            const float3 reflectance = CoatingReflectance(surface.z, sinIncidence) *
                                       CoatingReflectance(surface.w, sinIncidence);
            const float area = kPi * surface.y * surface.y;
            ghosts += GhostShape(p, center, surface.y, source.Blades, source.Rotation) * reflectance / area;
        }
        result += ghosts * kGhostFlux * vignetting * source.Ghosts;
    }

    // ---- ハロー：光源を囲む虹色のリング（波長ごとに半径を変える）
    if (source.Halo > 0.0f)
    {
        float3 halo;
        [unroll] for (int channel = 0; channel < 3; ++channel)
        {
            const float radius = 0.30f + channel * 0.012f;
            halo[channel] = exp(-pow((distance - radius) * 38.0f, 2.0f));
        }
        result += halo * 0.012f * source.Halo;
    }

    // ---- アナモルフィック・ストリーク
    if (source.Anamorphic > 0.0f)
    {
        const float streak = exp(-abs(toSource.y) * 260.0f) * exp(-abs(toSource.x) * 1.6f);
        result += streak * float3(0.55f, 0.75f, 1.0f) * 0.08f * source.Anamorphic;
    }
    return result * source.Color * (source.Intensity * visibility);
}

float2 ReduceFlareVisibility(uint groupIndex) {
    // 太陽・月の可視度（グループ全体で円盤上の 64 点を分担）。早期 return より前に行う（バリアを全スレッドで通過させる）
    float2 sourceVisibility = 0.0f;
    if ((Flags & (16u | 64u)) != 0)
    {
        gs_SourceVisibility[groupIndex] =
            float2((Flags & 16u) != 0 ? SourceVisibilityTap(Sun, groupIndex) : 0.0f,
                   (Flags & 64u) != 0 ? SourceVisibilityTap(Moon, groupIndex) : 0.0f);
        GroupMemoryBarrierWithGroupSync();
        [unroll] for (uint stride = 32; stride > 0; stride >>= 1)
        {
            if (groupIndex < stride)
            {
                gs_SourceVisibility[groupIndex] += gs_SourceVisibility[groupIndex + stride];
            }
            GroupMemoryBarrierWithGroupSync();
        }
        sourceVisibility = (gs_SourceVisibility[0] / 64.0f) * float2(Sun.Visible, Moon.Visible);
    }
    return sourceVisibility;
}

void CombineBloomPixel(uint3 id, float2 sourceVisibility) {
    if (any(id.xy >= DestinationSize))
    {
        return;
    }
    float2 uv = (id.xy + 0.5f) / DestinationSize;
    float3 color = BloomFiniteHdr(Source0[id.xy].rgb);
    if ((Flags & 32u) != 0)
    {
        // ディフュージョン（ソフトフォーカス）：黄金角スパイラル 16 タップでにじませ、「比較（明）」で重ねる。
        // 暗部は持ち上げず、明るい部分の周りだけがふわっと広がる（肌・衣装をやわらかく見せる撮影用フィルター風）。
        const float2 texel = 1.0f / (float2)DestinationSize;
        float weightSum = 1.0f / (1.0f + max(dot(color, kLuma), 0.0f));
        float3 blurred = color * weightSum;
        [unroll] for (uint tap = 1u; tap < 16u; ++tap)
        {
            float radius = sqrt((float)tap / 15.0f) * DiffusionRadius;
            float angle = (float)tap * 2.39996323f;
            float2 offset = float2(cos(angle), sin(angle)) * radius * texel;
            float3 sampleColor = BloomFiniteHdr(Source0.SampleLevel(LinearClamp, uv + offset, 0).rgb);
            // 輝点 1 つで全体が白むのを抑える（Karis 平均と同じ考え方）
            float weight = 1.0f / (1.0f + max(dot(sampleColor, kLuma), 0.0f));
            blurred += sampleColor * weight;
            weightSum += weight;
        }
        blurred /= weightSum;
        color = lerp(color, max(color, blurred), DiffusionAmount);
    }
    float3 bloom = 0.0f;
    if ((Flags & 1u) != 0)
    {
        bloom = BloomFiniteHdr(Source1.SampleLevel(LinearClamp, uv, 0).rgb) * Normalization;
        // エネルギー保存：ブルームは光を追加せず、再分配する。
        color = lerp(color, bloom, Intensity);
    }
    if ((Flags & 2u) != 0)
    {
        color += LensFlare(uv) * FlareIntensity * 0.05f;
    }
    if ((Flags & 16u) != 0 && sourceVisibility.x > 0.0001f)
    {
        color += SourceLensFlare(uv, Sun, sourceVisibility.x);
    }
    if ((Flags & 64u) != 0 && sourceVisibility.y > 0.0001f)
    {
        color += SourceLensFlare(uv, Moon, sourceVisibility.y);
    }
    // Weather in world space must still be active when the observer is in a dry gap or under a roof.
    [branch] if ((Flags & (256u | 512u)) != 0)
    {
        uint dw, dh;
        SceneDepth.GetDimensions(dw, dh);
        const uint2 dp = min(uint2(uv * float2(dw, dh)), uint2(dw - 1, dh - 1));
        const float depth = SceneDepth.Load(int3(dp, 0));
        float3 rayOrigin, rayDir; float rayDistance;
        if (WeatherBuildRay(uv, depth, WeatherInvRelativeViewProjection, WeatherRaySettings.y > 0.5f,
                            WeatherRaySettings.x, rayOrigin, rayDir, rayDistance))
        {
            rayOrigin += WeatherObserverDeltaM.xyz;
            const float3 original = color;
            [branch] if ((Flags & 256u) != 0)
                color = WeatherRainShaft(color, rayOrigin, rayDir, rayDistance, WeatherBandA, WeatherBandB,
                                         WeatherBandId, WeatherRaySettings.zw, WeatherRainRadiance.rgb, WeatherFallDriftM);
            [branch] if ((Flags & 512u) != 0)
                color += WeatherLightningRadiance(rayOrigin, rayDir, rayDistance, WeatherPixelCone, WeatherStrike);
            // Viewed from above the cloud base, the cloud can lie in front of the rain/strike.
            if ((Flags & 128u) != 0 && rayOrigin.y > WeatherRaySettings.w)
                color = lerp(original, color, saturate(CloudScatteringTransmittance.SampleLevel(LinearClamp, uv, 0).a));
        }
    }
    float ambient = dot(bloom, kLuma) + 0.02f;
    if ((Flags & 4u) != 0)
    {
        float aspect = DestinationSize.x / (float)DestinationSize.y;
        float2 rainUv = float2(uv.x * aspect, uv.y);
        float rain = RainLayer(rainUv, 70.0f, 2.6f, WindX * 0.25f, 1.0f) * 0.5f +
                     RainLayer(rainUv, 45.0f, 2.0f, WindX * 0.22f, 2.0f) * 0.35f +
                     RainLayer(rainUv, 28.0f, 1.5f, WindX * 0.2f, 3.0f) * 0.25f;
        color += rain * RainIntensity * (0.03f + ambient * 0.6f);
    }
    if ((Flags & 8u) != 0)
    {
        float aspect = DestinationSize.x / (float)DestinationSize.y;
        float snow = SnowLayer(uv, 26.0f, 0.10f, 1.0f, aspect) * 0.6f + SnowLayer(uv, 14.0f, 0.06f, 5.0f, aspect) +
                     SnowLayer(uv, 8.0f, 0.04f, 9.0f, aspect) * 1.2f;
        color = lerp(color, max(color, (0.35f + ambient * 2.0f).xxx), saturate(snow * SnowIntensity));
    }
    Destination[id.xy] = float4(BloomFiniteHdr(color), 1.0f);
}



// The disc visibility is shared by the entire view, not just an 8x8 tile.
// The fallback keeps the same reduction and image math without needing a scratch texture.
[numthreads(8, 8, 1)]
void BloomCombine(uint3 id : SV_DispatchThreadID, uint groupIndex : SV_GroupIndex)
{
    CombineBloomPixel(id, ReduceFlareVisibility(groupIndex));
}

[numthreads(8, 8, 1)]
void BloomVisibility(uint groupIndex : SV_GroupIndex)
{
    float2 visibility = ReduceFlareVisibility(groupIndex);
    if (groupIndex == 0) Destination[uint2(0, 0)] = float4(visibility, 0, 0);
}

[numthreads(8, 8, 1)]
void BloomCombineCached(uint3 id : SV_DispatchThreadID)
{
    if (all(id.xy < DestinationSize))
        CombineBloomPixel(id, FrameFlareVisibility.Load(int3(0, 0, 0)).xy);
}
