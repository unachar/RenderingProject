#ifndef CLOUD_MEDIUM
#define CLOUD_MEDIUM
Texture3D<float> CloudBaseNoise : register(t31);
Texture3D<float> CloudDetailNoise : register(t32);
SamplerState CloudWrap : register(s3);
#ifdef CLOUD_SUN_VOLUME_REGISTER
Texture3D<float> CloudSunVolume : register(CLOUD_SUN_VOLUME_REGISTER);
#endif

struct CloudLayerParameters
{
    float4 Layer;
    float4 Shape;
    float4 Wind;
};

// 明示的な float4/uint4 の組で CloudRenderer::Constants と 16 バイトのパッキングに合わせる。
cbuffer CloudParameters : register(b9)
{
    float4 CloudLayer;    // 下端、上端、被覆率、密度の倍率
    float4 CloudShape;    // 基本スケール、詳細スケール、浸食、消散
    float4 CloudLighting; // 位相関数の g、環境光の強度、パウダー効果、ジッター
    float4 CloudWind;     // ラップ済みの基本 UV オフセット（xy）、詳細 UV オフセット（zw）
    uint4 CloudQuality;   // 視線のステップ数、光のステップ数、デバッグモード、レイヤー数
    float4 CloudExtent;   // 全体の幅と高さ、雲の幅と高さ
    float4 CloudTrace;    // 最大距離、ノイズスライス、有効フラグ、影の有効フラグ
    CloudLayerParameters CloudAdditionalLayers[3];
    float4 CloudOptics;             // 雲解像モデル：Mie 係数 g_HG、g_D、α、w_D。ノイズ雲：地表 Y、m / ワールド単位、0、0
    float4 CloudSimulation;         // 雲解像モデル：領域原点 X, Z、1 / 領域幅、モード（0 無効、1 敷き詰め、2 単一領域）
    float4 CloudSimulationVertical; // 領域の下端 Y、1 / 領域の高さ、輪郭のぼけ幅、空の光の遮りの強さ
    float4 CloudSimulationSampling; // 敷き詰めのずらし振幅（領域幅比）、1 / ずらし周期（領域幅単位）、補間（0 線形、1 3 次）、輪郭の消散係数
    float4 CloudEvolution;          // 風に伴う形状変化：x = ベース対流位相、yz = 正規化風向き、w = 細部対流位相
    float4x4 CloudPreviousViewProjection; // 前フレームのビュー射影（転置済み。時間方向の蓄積の再投影用）
    float4 CloudTemporal;                 // x = フレーム番号、y = 履歴の混合率（0 で履歴なし）、z = 時間方向のジッター有効、w = 雲間の光芒のコントラスト
    float4 CloudSunGrid;     // xy = 雲底での格子中心 XZ、zw = 雲底と雲頂
    float4 CloudSunLight;    // xy = 太陽の XZ / Y、z = 格子の幅、w = 太陽光の光学的厚さの倍率
    float4 CloudSunSampling; // x = 格子の一辺、y = 高度分割数、z = 光芒のステップ数、w = 多重散乱の比
    float4 CloudGaussian;    // mode, clock modulo 128 s, patch width, seed; appended at byte 464
};

#include "CloudGaussianNoiseIntegral.hlsli"

bool CloudUsesGaussian()
{
    return CloudGaussian.x > 0.5 && CloudSimulation.w < 0.5;
}

bool CloudGaussianLayerEnabled()
{
    return CloudQuality.w > 0 && CloudLayer.y > CloudLayer.x && CloudLayer.z > 0 && CloudLayer.w > 0 &&
           CloudGaussian.z > 0;
}

// 1 ピクセルがサンプル位置で覆う幅（ワールド単位）。0 はフィルターなし（影や光マーチ以外の呼び出し元）。
// MarchCloud が視線のサンプルごとに設定し、ピクセルより細かい詳細ノイズを平均値へ寄せてエイリアスを防ぐ。
static float CloudSampleFootprint = 0;

// 周波数 frequency（1 / ワールド単位の周期）、1 周期 resolution テクセルのノイズが、今のピクセル幅で見えるかどうか（1 = 見える、0 = 細かすぎる）。
// フットプリントが 1 テクセル以下ならそのまま使い、3 テクセルで完全に平均値へ置き換える。
float CloudNoiseVisibility(float frequency, float resolution)
{
    float texelsPerPixel = CloudSampleFootprint * frequency * resolution;
    return saturate(1.5 - 0.5 * texelsPerPixel);
}

bool CloudUsesSimulation()
{
    return CloudSimulation.w > 0.5;
}

// 3 次 B スプラインによる 3D テクスチャの補間（Sigg & Hadwiger 2005, GPU Gems 2 Ch. 20）。
// 4×4×4 セルの重み付き和を、位置をずらした線形補間 8 回で求める。
float CloudSampleTricubic(Texture3D<float> volume, float3 uv)
{
    float3 size;
    volume.GetDimensions(size.x, size.y, size.z);
    float3 coordinate = uv * size - 0.5;
    float3 index = floor(coordinate);
    float3 fraction = coordinate - index;
    float3 inverse = 1 - fraction;
    float3 w0 = inverse * inverse * inverse / 6;
    float3 w1 = 2.0 / 3.0 - 0.5 * fraction * fraction * (2 - fraction);
    float3 w2 = 2.0 / 3.0 - 0.5 * inverse * inverse * (2 - inverse);
    float3 w3 = fraction * fraction * fraction / 6;
    float3 g0 = w0 + w1;
    float3 g1 = w2 + w3;
    // 2 セルずつの重みを 1 回の線形補間にまとめる位置（テクセル中心は +0.5）。
    float3 uv0 = (index - 1 + w1 / g0 + 0.5) / size;
    float3 uv1 = (index + 1 + w3 / g1 + 0.5) / size;
    float y0z0 = lerp(volume.SampleLevel(CloudWrap, float3(uv1.x, uv0.y, uv0.z), 0),
                      volume.SampleLevel(CloudWrap, float3(uv0.x, uv0.y, uv0.z), 0), g0.x);
    float y1z0 = lerp(volume.SampleLevel(CloudWrap, float3(uv1.x, uv1.y, uv0.z), 0),
                      volume.SampleLevel(CloudWrap, float3(uv0.x, uv1.y, uv0.z), 0), g0.x);
    float z0 = lerp(y1z0, y0z0, g0.y);
    float y0z1 = lerp(volume.SampleLevel(CloudWrap, float3(uv1.x, uv0.y, uv1.z), 0),
                      volume.SampleLevel(CloudWrap, float3(uv0.x, uv0.y, uv1.z), 0), g0.x);
    float y1z1 = lerp(volume.SampleLevel(CloudWrap, float3(uv1.x, uv1.y, uv1.z), 0),
                      volume.SampleLevel(CloudWrap, float3(uv0.x, uv1.y, uv1.z), 0), g0.x);
    float z1 = lerp(y1z1, y0z1, g0.y);
    return lerp(z1, z0, g0.z);
}

// 敷き詰めた計算領域の繰り返しを崩す水平のずらし（領域 UV 単位）。
// 周期のある詳細ノイズを領域より大きな周期で読み、高さによらず同じだけずらす（雲の柱がちぎれない）。
float2 CloudSimulationWarp(float2 horizontal)
{
    float strength = CloudSimulationSampling.x;
    if (strength <= 0)
    {
        return 0;
    }
    float2 position = horizontal * CloudSimulationSampling.y;
    float2 noise = float2(CloudDetailNoise.SampleLevel(CloudWrap, float3(position, 0.23), 0),
                          CloudDetailNoise.SampleLevel(CloudWrap, float3(position.yx + 0.5, 0.71), 0));
    return (noise * 2 - 1) * strength;
}

// 格子より細かい雲のこぶ（カリフラワー状の盛り上がり）。こぶの中心で 1、こぶの間で 0 に近い。
// Worley fBm（特徴点までの距離）を反転すると、特徴点の周りが丸く盛り上がった形になる。
// 大きなこぶの上に小さなこぶが乗るよう、周期をずらした 2 オクターブを重ねる。
float CloudSimulationBillows(float3 worldPosition, CloudLayerParameters layer)
{
    float3 uv = worldPosition * layer.Shape.y;
    uv.xz -= layer.Wind.zw;
    // A fully filtered octave contributes its mean, independent of its texel.
    float large = 0.5, small = 0.5;
    float largeVisibility = CloudNoiseVisibility(layer.Shape.y, 32.0);
    [branch] if (largeVisibility > 0)
    {
        large = lerp(0.5, CloudDetailNoise.SampleLevel(CloudWrap, uv, 0), largeVisibility);
        float smallVisibility = CloudNoiseVisibility(layer.Shape.y * 2.83, 32.0);
        [branch] if (smallVisibility > 0)
            small = lerp(0.5, CloudDetailNoise.SampleLevel(CloudWrap, uv * 2.83 + float3(0.31, 0.57, 0.13), 0), smallVisibility);
    }
    float distanceToFeature = large * 0.7 + small * 0.3;
    // 距離の分布は 0.1–0.7 程度に偏るので、0–1 へ広げてこぶの高低差をはっきりさせる。
    return saturate((0.75 - distanceToFeature) / 0.6);
}

// 格子より細かい雲の輪郭を作り直す。
// 実際の積雲の縁は数 m で晴天から雲の内部の濃さへ変わるが、格子（50–200 m）の補間では数百 m にわたる
// 薄い霞になり、のっぺり見える。そこで σ < σ_edge の範囲を「雲の縁の候補」とし、こぶの間を削って、
// 残った部分を σ_edge の濃さで埋める。
//   c = σ / σ_edge（0：晴天、1：格子で解像された雲の内部）
//   閾値 t = lerp(最小, 1 − ぼけ幅, 浸食 × (1 − こぶ))、 σ' = σ_edge × saturate((c − t) / ぼけ幅)
// c = 1 で σ' = σ_edge となり、内部の値と連続する。縁の範囲で平均した濃さはおおむね保たれる。
float CloudSimulationEdge(float extinction, float edgeExtinction, float billow, float erosion)
{
    const float minimumCoverage = 0.05; // これより薄い霞（σ < 0.05 σ_edge）は雲の縁とみなさない
    float softness = clamp(CloudSimulationVertical.z, 0.02, 1);
    float coverage = extinction / edgeExtinction;
    float threshold = lerp(minimumCoverage, max(1 - softness, minimumCoverage), erosion * (1 - billow));
    return edgeExtinction * saturate((coverage - threshold) / softness);
}

// 視線の粗探索と細かい積分で共用する判定値。粗探索の命中は浸食前の上限で決める。
static const float kCloudViewDensityThreshold = 0.00001;

// 雲解像モデルの体積消散係数 σ_ext [1/m]（CloudBaseNoise のスロットに束縛される）。
// CloudShape.w（m / ワールド単位）を掛けると、ワールド単位あたりの消散係数になる。
float2 CloudSimulationDensityPair(float3 worldPosition, CloudLayerParameters layer, bool detail, bool probe)
{
    if (worldPosition.y <= layer.Layer.x || worldPosition.y >= layer.Layer.y)
    {
        return 0;
    }
    // FillSimulationConstants の計算領域は XZ 原点が中心。レイ区間と同じワールド座標で判定する。
    if (CloudSimulation.w > 1.5 && (any(worldPosition.xz < CloudSimulation.xy) ||
                                  any(worldPosition.xz > -CloudSimulation.xy)))
    {
        return 0; // 単一領域モードでは、計算領域の外は晴れ
    }
    // 水平は周期境界なので、ラップ付きサンプラーで一般風による流れと敷き詰めをそのまま表せる。
    float2 horizontal = (worldPosition.xz - CloudSimulation.xy) * CloudSimulation.z;
    float2 warp = CloudSimulationWarp(horizontal);
    float3 uv = float3(horizontal.x - layer.Wind.x + warp.x,
                       (worldPosition.y - CloudSimulationVertical.x) * CloudSimulationVertical.y,
                       horizontal.y - layer.Wind.y + warp.y);
    // 補間方式は描画全体で共通。旧 HLSL の三項演算子で両方（8 + 1 回）を評価しないよう分岐する。
    float sampled;
    [branch] if (CloudSimulationSampling.z > 0.5)
    {
        sampled = CloudSampleTricubic(CloudBaseNoise, uv);
    }
    else
    {
        sampled = CloudBaseNoise.SampleLevel(CloudWrap, uv, 0);
    }
    float extinction = max(sampled, 0);
    float erosion = layer.Shape.z;
    float edgeExtinction = CloudSimulationSampling.w;
    // 格子で解像された雲の内部（σ ≥ σ_edge）はそのまま。浸食 0 なら従来どおり補間値のまま。
    if (extinction <= 0 || erosion <= 0 || extinction >= edgeExtinction)
    {
        return extinction;
    }
    // detail = false（空白の探索・遠い光のサンプル）は、こぶの中心（最も削らない）として扱う。
    // こうすると、詳細ありで雲になる場所は必ず詳細なしでも雲になり、空白の読み飛ばしで縁を取りこぼさない。
    float upper = CloudSimulationEdge(extinction, edgeExtinction, 1, erosion);
    [branch] if (!detail || (probe && upper < kCloudViewDensityThreshold))
        return upper;
    float billow = CloudSimulationBillows(worldPosition, layer);
    return float2(upper, CloudSimulationEdge(extinction, edgeExtinction, billow, erosion));
}

float CloudSimulationExtinction(float3 worldPosition, CloudLayerParameters layer, bool detail)
{
    return CloudSimulationDensityPair(worldPosition, layer, detail, false).y;
}

CloudLayerParameters GetCloudLayer(uint index)
{
    CloudLayerParameters layer;
    if (index == 0)
    {
        layer.Layer = CloudLayer;
        layer.Shape = CloudShape;
        layer.Wind = CloudWind;
    }
    else
    {
        layer = CloudAdditionalLayers[index - 1];
    }
    return layer;
}

float2 CloudHeightBounds()
{
    [branch] if (CloudQuality.w <= 1)
    {
        return CloudLayer.xy;
    }
    float2 bounds = float2(1e30, -1e30);
    [loop] for (uint index = 0; index < CloudQuality.w; ++index)
    {
        float4 layer = GetCloudLayer(index).Layer;
        if (layer.z > 0 && layer.w > 0)
        {
            bounds.x = min(bounds.x, layer.x);
            bounds.y = max(bounds.y, layer.y);
        }
    }
    return bounds;
}

void SortCloudIntervalPair(inout float2 nearInterval, inout float2 farInterval)
{
    if (nearInterval.x > farInterval.x)
    {
        float2 previousNear = nearInterval;
        nearInterval = farInterval;
        farInterval = previousNear;
    }
}

// 単一領域の面と平行なレイでは 0 で割らない。CloudSimulationExtinction と同じく
// 水平の端は領域内、雲底と雲頂の面は領域外として扱う。
float2 ClipCloudSimulationAxis(float2 span, float origin, float direction, float2 bounds, bool vertical)
{
    if (direction == 0)
    {
        bool inside = vertical ? (origin > bounds.x && origin < bounds.y)
                               : (origin >= bounds.x && origin <= bounds.y);
        return inside ? span : float2(0, 0);
    }
    float2 slab = (bounds - origin) / direction;
    return float2(max(span.x, min(slab.x, slab.y)), min(span.y, max(slab.x, slab.y)));
}

// View, shadow and fog all integrate the same clipped finite cloud field.
float2 CloudGaussianSpan(float3 origin, float3 ray, float limit)
{
    if (!(limit > 0) || !CloudGaussianLayerEnabled())
        return 0;
    float2 span = ClipCloudSimulationAxis(float2(0, limit), origin.y, ray.y, CloudLayer.xy, true);
    // CloudGaussianAt keeps every compact lobe strictly inside this box.
    const float2 box = CloudGaussian.z * float2(-0.5, 0.5);
    span = ClipCloudSimulationAxis(span, origin.x, ray.x, box, false);
    return ClipCloudSimulationAxis(span, origin.z, ray.z, box, false);
}

float2 CloudGaussianPath(float3 origin, float3 ray, float2 span)
{
    if (!(span.y > span.x)) return float2(0, span.y);
    float2 sum = 0;
    uint candidates = CloudGaussianCandidates(mad(ray.xz, span.x, origin.xz),
                                              mad(ray.xz, span.y, origin.xz), CloudGaussian);
    [loop] while (candidates != 0u)
    {
        uint i = firstbitlow(candidates);
        candidates &= candidates - 1u;
        const CloudGaussianLobe lobe = CloudGaussianAt(i, CloudLayer, CloudShape, CloudGaussian);
        const float2 hit = CloudGaussianNoiseLine(lobe, origin, ray, span, CloudShape, CloudGaussian);
        sum += float2(hit.x, hit.x * hit.y);
    }
    return float2(sum.x, sum.x > 0 ? clamp(sum.y / sum.x, span.x, span.y) : span.y);
}

// 占有区間をソートして結合し、空の隙間を飛ばして重複部分は一度だけ積分する。
uint CloudIntervals(float3 origin, float3 direction, float limit, out float2 intervals[4])
{
    uint count = 0;
    [unroll] for (uint clearIndex = 0; clearIndex < 4; ++clearIndex)
    {
        // 空の区間は、開始位置が limit より小さい全占有区間の後に並べる。
        intervals[clearIndex] = float2(limit, limit);
    }
    [branch] if (CloudUsesGaussian())
    {
        const float2 span = CloudGaussianSpan(origin, direction, limit);
        if (span.y <= span.x) return 0;
        intervals[0] = span;
        return 1;
    }
    // 敷き詰めない雲解像モデルは 1 層だけ。高度だけで区切ると、低い角度では
    // 有限の計算領域を丸ごと飛び越えたり、領域外の距離まで雲として積分してしまう。
    [branch] if (CloudSimulation.w > 1.5)
    {
        if (CloudQuality.w == 0 || CloudLayer.z <= 0 || CloudLayer.w <= 0 || CloudLayer.y <= CloudLayer.x ||
            CloudSimulation.z <= 0)
        {
            return 0;
        }
        // 原点中心の両端 ±幅/2 を直接使う。UV に変換してから 1 を引くと、ほぼ平行な
        // レイで端までのわずかな距離が丸められ、交点が大きくずれる。
        float2 lower = CloudSimulation.xy;
        float2 span = ClipCloudSimulationAxis(float2(0, limit), origin.y, direction.y, CloudLayer.xy, true);
        span = ClipCloudSimulationAxis(span, origin.x, direction.x, float2(lower.x, -lower.x), false);
        span = ClipCloudSimulationAxis(span, origin.z, direction.z, float2(lower.y, -lower.y), false);
        if (span.y > span.x)
        {
            intervals[0] = span;
            return 1;
        }
        return 0;
    }
    [loop] for (uint index = 0; index < CloudQuality.w; ++index)
    {
        float4 layer = GetCloudLayer(index).Layer;
        if (layer.z <= 0 || layer.w <= 0)
        {
            continue;
        }
        float start = 0;
        float end = limit;
        if (abs(direction.y) < 0.000001)
        {
            if (origin.y < layer.x || origin.y > layer.y)
            {
                continue;
            }
        }
        else
        {
            float2 slab = (layer.xy - origin.y) / direction.y;
            start = max(0, min(slab.x, slab.y));
            end = min(limit, max(slab.x, slab.y));
        }
        if (end > start)
        {
            intervals[index] = float2(start, end);
            ++count;
        }
    }
    [branch] if (CloudQuality.w <= 1)
    {
        return count;
    }
    // 固定の 4 入力ソートネットワークで、FXC の動的インデックス付き挿入ループを避ける。
    SortCloudIntervalPair(intervals[0], intervals[1]);
    SortCloudIntervalPair(intervals[2], intervals[3]);
    SortCloudIntervalPair(intervals[0], intervals[2]);
    SortCloudIntervalPair(intervals[1], intervals[3]);
    SortCloudIntervalPair(intervals[1], intervals[2]);
    uint mergedCount = 0;
    [loop] for (uint interval = 0; interval < count; ++interval)
    {
        float2 current = intervals[interval];
        if (mergedCount > 0)
        {
            if (current.x <= intervals[mergedCount - 1].y)
            {
                intervals[mergedCount - 1].y = max(intervals[mergedCount - 1].y, current.y);
                continue;
            }
        }
        intervals[mergedCount] = current;
        ++mergedCount;
    }
    return mergedCount;
}

// 風に追従する連続した 3D 座標で形状を作る。各軸を混ぜ、各帯域の格子をずらす。
// CloudWind の折り返しは水平 100、鉛直 1300 周期なので係数は 1/100 刻み。
float CloudSolidNoise(float3 p)
{
    const float3x3 coarse = float3x3(0.41, -0.22, 0.34,
                                   0.33,  0.46, -0.10,
                                  -0.23,  0.27, 0.45);
    const float3x3 medium = float3x3(0.77, 0.36, -0.47,
                                   -0.51, 0.81, -0.22,
                                    0.31, 0.42, 0.83);
    const float3x3 fine = float3x3(-0.56, 0.81, 1.01,
                                    1.24, 0.64, 0.17,
                                   -0.36, 0.96, -0.96);
    float a = CloudBaseNoise.SampleLevel(CloudWrap, mul(coarse, p), 0);
    float b = CloudBaseNoise.SampleLevel(CloudWrap, mul(medium, p) + float3(0.29, 0.71, 0.13), 0);
    float c = CloudBaseNoise.SampleLevel(CloudWrap, mul(fine, p) + float3(0.83, 0.17, 0.47), 0);
    // 二乗和をほぼ 1 に保ち、合成で密度のコントラストが落ちるのを防ぐ。
    return 0.49 + dot(float3(a, b, c) - 0.49, float3(0.60, 0.66, 0.45));
}

// detail = false は空白の探索に使う。浸食は輪郭を削るだけなので、基本形状は密度の上限になる。
// x: 基本形状（上限）、y: 要求精度の密度。単層の probe に限り、空なら詳細を読まずに返す。
float2 CloudRaymarchLayerDensityPair(float3 worldPosition, CloudLayerParameters layer, uint index, bool detail, bool probe)
{
    [branch] if (CloudUsesSimulation())
    {
        return index == 0 && layer.Layer.z > 0 ? CloudSimulationDensityPair(worldPosition, layer, detail, probe) : 0;
    }
    if (layer.Layer.z <= 0 || layer.Layer.w <= 0)
    {
        return 0;
    }
    float height = (worldPosition.y - layer.Layer.x) / max(layer.Layer.y - layer.Layer.x, 0.01);
    if (height <= 0 || height >= 1)
    {
        return 0;
    }
    // 現実の積雲に近い鉛直プロファイル：凝結高度の雲底は平らめに立ち上がり、上部は丸くすぼまる。
    float gradient = smoothstep(0.0, 0.11, height) * (1.0 - smoothstep(0.65, 1.0, height));
    // スロットごとの固定オフセットで、ノイズボリュームを増やさずレイヤー間の相関を除く。
    float3 noiseOffset = float3(0.173, 0.367, 0.619) * index;
    float basePhase = CloudEvolution.x;
    float detailPhase = CloudEvolution.w;
    float2 windDir = CloudEvolution.yz;

    // 高度に応じた風速シアー（上層ほど風下側へ傾く）と、ゆっくり上昇する対流位相を与える。
    float shearFactor = height * height * 0.085;
    float3 baseUv = worldPosition * layer.Shape.x + noiseOffset;
    baseUv.xz -= layer.Wind.xy + windDir * shearFactor;
    baseUv.y -= basePhase * 0.65;

    // 32^3 の詳細ノイズを低周波かつ別速度・別方向でサンプルし、3D ドメインワープと生成・消滅サイクルを作る。
    // キャッシュに常駐する小容量テクスチャ 2 参照で、雲が移動しながらちぎれ・合体・膨張する動きを表す。
    float3 warpUvA = baseUv * 0.58 + float3(basePhase * 0.31, -basePhase * 0.95, -basePhase * 0.23);
    float3 warpUvB = baseUv * 0.43 + float3(-basePhase * 0.27, -basePhase * 0.55, basePhase * 0.39) + float3(0.37, 0.71, 0.53);
    float warpA = CloudDetailNoise.SampleLevel(CloudWrap, warpUvA, 0);
    float warpB = CloudDetailNoise.SampleLevel(CloudWrap, warpUvB, 0);
    float3 warpVector = float3(warpA - 0.5, (warpA - warpB) * 0.65, warpB - 0.5);
    float warpStrength = lerp(0.035, 0.095, height);
    float3 broadUv = baseUv * 0.17 + baseUv.zxy * 0.07;
    float broad = CloudDetailNoise.SampleLevel(CloudWrap, broadUv, 0) - 0.5;
    float3 advectedBaseUv = baseUv + warpVector * warpStrength + broad * float3(0.31, -0.23, 0.37);

    float baseNoise = CloudSolidNoise(advectedBaseUv);
    baseNoise = saturate((baseNoise - 0.2) / 0.6);

    // 緩やかな凝結・蒸発による被覆率ゆらぎ（0 や 1 付近では破綻しないよう両端を減衰させる）。
    float lifecycleEdge = saturate(min(layer.Layer.z, 1.0 - layer.Layer.z) * 4.0);
    float lifecycleMod = ((warpA + warpB) * 0.5 - 0.5) * 0.22 * lifecycleEdge;
    float effectiveCoverage = saturate(layer.Layer.z + lifecycleMod);

    float shape = saturate((baseNoise - (1.0 - effectiveCoverage)) / max(effectiveCoverage, 0.00001));
    if (shape * gradient < 0.00001)
    {
        return 0;
    }
    // 上部ほど丸く（積雲のカリフラワー状）、下部ほど平らになる高さ依存の形状
    // 対流の強弱で雲頂の高さを変え、薄い縁ほど早く丸める。
    float crown = smoothstep(0.48, 0.96, height) * saturate(0.95 - warpA);
    float coverageShape = shape * gradient * (1.0 - crown * (1.0 - shape));
    float upper = saturate(coverageShape) * layer.Layer.w;
    [branch] if (!detail || layer.Shape.z == 0 || (probe && upper < kCloudViewDensityThreshold))
    {
        return upper;
    }
    // Sub-pixel detail is already replaced by a mean of 0.5. Its finer octave
    // cannot survive this cutoff either; leave the six broad-shape reads intact.
    float detailNoise = 0.5;
    float detailVisibility = CloudNoiseVisibility(layer.Shape.y, 32.0);
    [branch] if (detailVisibility > 0)
    {
        float3 detailUv = worldPosition * layer.Shape.y + noiseOffset;
        detailUv.xz -= layer.Wind.zw + windDir * (height * 0.18);
        detailUv.y -= detailPhase * 0.85;
        detailUv += warpVector * 0.14 + broad * float3(-0.37, 0.21, 0.53);
        detailNoise = CloudDetailNoise.SampleLevel(CloudWrap, detailUv, 0);
        float fineVisibility = CloudNoiseVisibility(layer.Shape.y * 2.0, 32.0);
        [branch] if (fineVisibility > 0 && layer.Shape.z > 0)
        {
            // 詳細座標は 1 周期で折り返すため、整数倍で連続性を保つ。
            float3 fineUv = detailUv.zxy * 2.0 + warpVector.yzx * 0.23;
            float fineNoise = CloudDetailNoise.SampleLevel(CloudWrap, fineUv, 0);
            detailNoise = saturate(detailNoise + (fineNoise - 0.5) * 0.42 * fineVisibility);
        }
        detailNoise = lerp(0.5, detailNoise, detailVisibility);
    }
    // 下側と上側で詳細ノイズを反転補間すると高度 0.14 付近で 0.5 固定の平坦帯（二層の境目）が生じる。
    // 同じ位相の浸食を保ちつつ、下側ほど柔らかく強めに削ることで滑らかな雲底と丸い雲頂を両立する。
    float detailModifier = 1.0 - detailNoise;
    float heightErosionScale = lerp(1.15, 0.90, smoothstep(0.0, 0.35, height));
    float density =
        saturate(coverageShape - detailModifier * layer.Shape.z * heightErosionScale * (1.0 - coverageShape)) *
        layer.Layer.w;
    return float2(upper, density);
}

float2 CloudLayerDensityPair(float3 worldPosition, CloudLayerParameters layer, uint index, bool detail, bool probe)
{
    [branch] if (CloudUsesGaussian())
    {
        if (index != 0 || !CloudGaussianLayerEnabled() ||
            worldPosition.y <= CloudLayer.x || worldPosition.y >= CloudLayer.y)
            return 0;
        float density = 0;
        uint candidates = CloudGaussianCandidates(worldPosition.xz, worldPosition.xz, CloudGaussian);
        [loop] while (candidates != 0u)
        {
            uint i = firstbitlow(candidates);
            candidates &= candidates - 1u;
            const CloudGaussianLobe lobe = CloudGaussianAt(i, CloudLayer, CloudShape, CloudGaussian);
            const float baseDensity = CloudGaussianDensity(lobe, worldPosition);
            if (baseDensity > 0)
                density += baseDensity * CloudGaussianNoiseFactor(lobe, worldPosition, CloudShape, CloudGaussian);
        }
        return density.xx;
    }
    return CloudRaymarchLayerDensityPair(worldPosition, layer, index, detail, probe);
}

float CloudLayerDensityLod(float3 worldPosition, CloudLayerParameters layer, uint index, bool detail)
{
    return CloudLayerDensityPair(worldPosition, layer, index, detail, false).y;
}

float CloudLayerDensity(float3 worldPosition, CloudLayerParameters layer, uint index)
{
    return CloudLayerDensityLod(worldPosition, layer, index, true);
}

// Both callers already excluded Gaussian mode: its camera/shaft rays use the
// analytic lobe integral and PrepareSunVolume never dispatches a Gaussian cache.
float CloudRaymarchLayerDensity(float3 worldPosition, CloudLayerParameters layer, uint index)
{
    return CloudRaymarchLayerDensityPair(worldPosition, layer, index, true, false).y;
}

float2 CloudDensityPair(float3 worldPosition, bool detail, bool probe)
{
    float2 density = CloudLayerDensityPair(worldPosition, GetCloudLayer(0), 0, detail, probe);
    [branch] if (CloudQuality.w <= 1)
    {
        return density;
    }
    [loop] for (uint index = 1; index < CloudQuality.w; ++index)
    {
        density += CloudLayerDensityPair(worldPosition, GetCloudLayer(index), index, detail, false);
    }
    return density;
}

float CloudDensityLod(float3 worldPosition, bool detail)
{
    return CloudDensityPair(worldPosition, detail, false).y;
}

float CloudDensity(float3 worldPosition)
{
    return CloudDensityLod(worldPosition, true);
}

// 月光、低い太陽、光学的厚さの格子外の直接積分。雲層の隙間にはステップを使わず、
// 空白を飛ばして積分区間を決める。重なった薄い層も各ビンの実際の占有長で積分する。
float CloudMarchOpticalDepth(float3 position, float3 towardLight, float nearDistance, float angularDiameter = 0)
{
    [branch] if (CloudUsesGaussian())
        return CloudGaussianPath(position, towardLight, CloudGaussianSpan(position, towardLight, CloudTrace.x)).x;
    const uint stepCount = clamp(CloudQuality.y, 1u, 32u);
    float2 intervals[4];
    uint count = CloudIntervals(position, towardLight, CloudTrace.x, intervals);
    float opticalDepth = 0;
    const float footprint = CloudSampleFootprint;
    const float grazing = 1 - smoothstep(0.04, 0.25, abs(towardLight.y));
    // Grow the last bin continuously instead of rephasing the entire light ray.
    const float bins = lerp(float(stepCount), max(float(stepCount), 24.0), grazing);
    const uint effectiveSteps = (uint)ceil(bins);
    const uint layerCount = CloudUsesSimulation() ? min(CloudQuality.w, 1u) : CloudQuality.w;
    [loop] for (uint interval = 0; interval < count; ++interval)
    {
        const float start = intervals[interval].x;
        const float lengthInCloud = intervals[interval].y - start;
        const float bias = 0.65 * saturate(1 - nearDistance / max(lengthInCloud, 1e-5));
        [loop] for (uint index = 0; index < layerCount; ++index)
        {
            const CloudLayerParameters layer = GetCloudLayer(index);
            float2 support = float2(0, lengthInCloud);
            [branch] if (layerCount > 1)
            {
                if (layer.Layer.z <= 0 || layer.Layer.w <= 0)
                    continue;
                // 雲の消散は層ごとに加算できる。雲頂・雲底をまたぐビンは、
                // SunDepth 格子と同様に実在する部分だけをその中点で積分する。
                support = ClipCloudSimulationAxis(intervals[interval], position.y, towardLight.y, layer.Layer.xy, true) - start;
                if (support.y <= support.x)
                    continue;
            }
            float previous = 0;
            [loop] for (uint i = 0; i < effectiveSteps; ++i)
            {
                const float t = min((float)(i + 1) / bins, 1.0);
                const float next = lengthInCloud * lerp(t, t * t, bias);
                const float lo = max(previous, support.x);
                const float hi = min(next, support.y);
                previous = next;
                if (hi <= lo)
                    continue;
                const float ds = hi - lo;
                const float distance = start + (lo + hi) * 0.5;
                CloudSampleFootprint = max(footprint, max(distance * angularDiameter, 0.25 * ds * grazing));
                opticalDepth += CloudRaymarchLayerDensity(position + towardLight * distance, layer, index) * ds;
                CloudSampleFootprint = footprint;
                // All layer contributions are nonnegative; keep the storage cap
                // independent of traversal order and sample overshoot.
                if (opticalDepth * CloudShape.w >= 256.0)
                    return 256.0 / CloudShape.w;
                if (next >= support.y)
                    break;
            }
        }
    }
    return opticalDepth;
}

static const float CloudSolarRadius = 0.00465;
static const float CloudInvFourPi = 0.079577471546;

// 正規化した Henyey-Greenstein。|g| < 1、cosine は視線と光源に向かう方向の内積。
// 分母を非負の二項に分ける。g と cosine の符号がどちらも負のときも桁落ちしない。
float CloudHGg(float cosine, float g)
{
    float difference = g - cosine;
    float inv = rsqrt(difference * difference + (1 - cosine) * (1 + cosine));
    return (1 - g * g) * CloudInvFourPi * inv * inv * inv;
}

float CloudBackLobeG(float g)
{
    return -0.25 * saturate(g / 0.85);
}

// 二重ローブ（前方の銀の縁 + 弱い後方散乱）。設定の g を前方ローブに使う
float CloudDualPhase(float cosine, float g)
{
    return lerp(CloudHGg(cosine, CloudBackLobeG(g)), CloudHGg(cosine, g), 0.75);
}

// The reduced scattering coefficient uses the first moment of the *whole* intrinsic
// phase. Finite-disc filtering belongs to the single-scatter source, not the medium.
float CloudTransportAsymmetry()
{
    [branch] if (!CloudUsesSimulation())
    {
        const float g = CloudLighting.x;
        return lerp(CloudBackLobeG(g), g, 0.75);
    }

    const float h = CloudOptics.y;
    const float h2 = h * h;
    const float alpha = CloudOptics.z;
    // Draine = HG * (1 + alpha*mu^2) / Z. For HG, <mu^2> = (1+2h^2)/3
    // and <mu^3> = (3h+2h^3)/5 by its Legendre moments.
    const float draineMean = h * (1 + alpha * (3 + 2 * h2) / 5) / (1 + alpha * (1 + 2 * h2) / 3);
    return lerp(CloudOptics.x, draineMean, CloudOptics.w);
}

// Draine (2003) の位相関数。α = 0 で HG、g = 0, α = 1 で Rayleigh になる。
float CloudDraine(float cosine, float g, float alpha)
{
    return CloudHGg(cosine, g) * (1 + alpha * cosine * cosine) / (1 + alpha * (1 + 2 * g * g) / 3);
}

// 水滴の鋭い前方ローブだけ、光源の円盤で HG を面積平均する。太陽と月は同じ角半径。
// 旧来の分母の下限 0.001 は 50 µm の水滴で散乱の約 45% を失う。一方、点光源のまま
// 下限を外すとピークが円盤より狭くなる。光源ごとにレイ上で一度だけ評価する。
float CloudDiscHG(float chordSquared, float g)
{
    float delta = 1 - g;
    float x = g * chordSquared;
    float a2 = g * CloudSolarRadius * CloudSolarRadius;
    float q = delta * delta + x;
    [branch] if (q >= 64 * a2)
    {
        // 円盤が小さく見える範囲：接平面上で平均 HG = HG + (a²/8) ΔHG + O((a²/q)²)。
        float inv = rsqrt(q);
        float invQ = inv * inv;
        float correction = 1 + a2 * invQ * (1.875 * x * invQ - 0.75);
        return delta * (1 + g) * CloudInvFourPi * inv * invQ * correction;
    }

    // 中心から約 2° 以内。面積積分を境界積分に変換する。
    // r を接平面上の位置、s² = δ² + |r|² とすると div(r / (s(s+δ))) = δ/s³。
    // 円周上の角度 [0, π] を Gauss-Legendre 8 点（余弦と重みを対で展開）で積分。
    const float4 nodes = float4(0.284167924, 0.734889939, 0.949425384, 0.998055214);
    const float4 weights = float4(0.181341892, 0.156853323, 0.111190517, 0.050614268);
    float4 t = nodes * (sqrt(chordSquared) / CloudSolarRadius);
    float4 nearS = sqrt(q + a2 - 2 * a2 * t);
    float4 farS = sqrt(q + a2 + 2 * a2 * t);
    float4 pair = (1 - t) / (nearS * (nearS + delta)) + (1 + t) / (farS * (farS + delta));
    return (1 + g) * (2 * CloudInvFourPi) * dot(weights, pair);
}

// 水滴による Mie 散乱の近似：HG の前方ピークと Draine の本体の混合（Jendersie & d'Eon 2023, Eq. 3）。
float CloudDiscPhase(float3 ray, float3 towardLight, float anisotropyScale = 1)
{
    float cosine = clamp(dot(ray, towardLight), -1, 1);
    [branch] if (CloudUsesSimulation())
    {
        // 単位方向間の弦長の二乗。光源のそばでは 2*(1-dot) の桁落ちを避ける。
        float3 separation = ray - towardLight;
        float peak = CloudDiscHG(dot(separation, separation), CloudOptics.x * anisotropyScale);
        float body = CloudDraine(cosine, CloudOptics.y * anisotropyScale, CloudOptics.z);
        return lerp(peak, body, CloudOptics.w);
    }
    return CloudDualPhase(cosine, CloudLighting.x * anisotropyScale);
}

// 余弦だけを渡す既存の検証シェーダー用。
float CloudPhase(float cosine, float anisotropyScale)
{
    float mu = clamp(cosine, -1, 1);
    return CloudDiscPhase(float3(sqrt((1 - mu) * (1 + mu)), 0, mu), float3(0, 0, 1), anisotropyScale);
}

float CloudSunDepthScale()
{
    return CloudSunLight.w > 0 ? CloudSunLight.w : 1.0;
}

#ifdef CLOUD_SUN_VOLUME_REGISTER
bool CloudSunGridMatches(float3 sun)
{
    float3 axis = normalize(float3(CloudSunLight.x, 1, CloudSunLight.y));
    return !CloudUsesGaussian() && CloudSunSampling.x > 0 && dot(sun, axis) > 0.999999;
}

// 格子は太陽光線に沿って傾けてあるので、同じ光線上では uv が一定。
// 透過率でなく光学的厚さを補間し、薄い隣接セルからの光漏れを抑える。
float3 CloudSunGridCoord(float3 p)
{
    float2 base = p.xz + (CloudSunGrid.z - p.y) * CloudSunLight.xy;
    // 中心ほど細かく、水平線に近づくほど粗くする。逆変換は CloudSunVolumeCS。
    float2 offset = base - CloudSunGrid.xy;
    return float3(offset / (CloudSunLight.z + 2 * abs(offset)) + 0.5,
                  (CloudSunGrid.w - p.y) / (CloudSunGrid.w - CloudSunGrid.z));
}

float CloudSunGridWeight(float2 uv)
{
    float2 edge = min(uv, 1.0 - uv);
    return smoothstep(0.5, 3.5, min(edge.x, edge.y) * CloudSunSampling.x);
}

float CloudReadSunDepth(float3 coord)
{
    uint w, h, d;
    CloudSunVolume.GetDimensions(w, h, d);
    float resolution = CloudSunSampling.x;
    float2 xy = clamp(coord.xy * resolution, 0.5, resolution - 0.5);
    float z = saturate(coord.z) * CloudSunSampling.y + 0.5;
    return CloudSunVolume.SampleLevel(CloudWrap, float3(xy, z) / float3(w, h, d), 0);
}
#endif

float CloudSunOpticalDepth(float3 position, float3 towardSun, float angularDiameter)
{
    float weight = 0;
    float tau = 0;
#ifdef CLOUD_SUN_VOLUME_REGISTER
    [branch] if (CloudSunGridMatches(towardSun))
    {
        if (position.y >= CloudSunGrid.w)
            return 0;
        float3 coord = CloudSunGridCoord(position);
        weight = CloudSunGridWeight(coord.xy);
        tau = CloudReadSunDepth(coord);
        [branch] if (weight >= 1)
            return tau;
    }
#endif
    float integral = CloudMarchOpticalDepth(position, towardSun, CloudTrace.x, angularDiameter);
    return lerp(integral * CloudShape.w, tau, weight);
}

// 太陽方向の光学的厚さ。手前の区間 [0, nearDistance] は詳細ノイズ込みで細かく積分し、その先だけ格子を読む。
// 格子は高度方向に粗く（1 分割が数百 m）、雲の表面で直接読むと分割ごとの折れ目が等高線状の縞になる。
// 表面の明るさは手前の数百 m でほぼ決まるので、そこを正確に求めれば格子の誤差は見えなくなる。
//   nearDepth：手前の区間だけの光学的厚さ（多重散乱が育つ深さの目安に使う）
// 手前の区間のステップ数。粗くてよい用途（反射用パノラマ）は include の前に定義し直して減らす。
#ifndef CLOUD_SUN_NEAR_STEPS
#define CLOUD_SUN_NEAR_STEPS CloudQuality.y
#endif
#ifndef CLOUD_SUN_NEAR_STEPS_MIN
#define CLOUD_SUN_NEAR_STEPS_MIN 6u
#endif
float CloudSunOpticalDepthSplit(float3 position, float3 towardSun, float nearDistance, float angularDiameter,
                                out float nearDepth)
{
    // 低仰角の太陽では近距離区間が長くなり、6 ステップだと自己遮蔽に等高線状の段差が出やすい。
    // 画面の雲では下限を 10 ステップに引き上げて手前区間の影を滑らかに積分し、パノラマなど粗い用途は
    // CLOUD_SUN_NEAR_STEPS_MIN で下限を指定できるようにする。
    const uint stepCount = clamp(max(CLOUD_SUN_NEAR_STEPS, CLOUD_SUN_NEAR_STEPS_MIN), CLOUD_SUN_NEAR_STEPS_MIN, 32u);
    const float footprint = CloudSampleFootprint;
    float2 intervals[4];
    uint count = CloudIntervals(position, towardSun, nearDistance, intervals);
    float densityIntegral = 0;
    // Clip each quadratic bin against the occupied near path. Otherwise one
    // tap can miss a thin cap entirely or give it the weight of the whole bin.
    // Disjoint spans intersect at most stepCount + count - 1 nonempty pieces.
    // Keep the bin cursor between sorted spans; don't rescan clear prefixes.
    uint i = 0;
    float previous = 0;
    [loop] for (uint span = 0; span < count; ++span)
    {
        float2 bounds = intervals[span];
        [loop] for (; i < stepCount; ++i)
        {
            float t = (float)(i + 1) / stepCount;
            float next = nearDistance * t * t;
            float lo = max(previous, bounds.x);
            float hi = min(next, bounds.y);
            if (hi > lo)
            {
                float distance = (lo + hi) * 0.5;
                CloudSampleFootprint = max(footprint, distance * angularDiameter);
                densityIntegral += CloudDensity(position + towardSun * distance) * (hi - lo);
            }
            if (next >= bounds.y)
                break;
            previous = next;
        }
    }
    CloudSampleFootprint = footprint;
    nearDepth = densityIntegral * CloudShape.w;
    // Direct sunlight vanishes at high depth, but the diffuse term still
    // depends on the entire column. Never discard the far part at a threshold.
    return nearDepth + CloudSunOpticalDepth(position + towardSun * nearDistance, towardSun, angularDiameter);
}

float CloudLightTransmittance(float3 position, float3 towardSun, float angularDiameter = 0)
{
    return exp(-CloudSunOpticalDepth(position, towardSun, angularDiameter) * CloudSunDepthScale());
}

// 太陽円盤の等面積サンプル 4 個を平均する（角半径は約 0.266 度）。
float CloudSolarTransmittance(float3 position, float3 towardSun)
{
    float3 tangent = normalize(cross(abs(towardSun.y) < 0.99 ? float3(0, 1, 0) : float3(1, 0, 0), towardSun));
    float3 bitangent = cross(towardSun, tangent);
    const float discOffset = CloudSolarRadius * 0.5;
    float transmission = 0;
    [unroll] for (uint sample = 0; sample < 4; ++sample)
    {
        float2 offset = float2((sample & 1) ? 1 : -1, (sample & 2) ? 1 : -1) * discOffset;
        float3 direction = normalize(towardSun + tangent * offset.x + bitangent * offset.y);
        if (direction.y > 0)
        {
            transmission += CloudLightTransmittance(position, direction);
        }
    }
    return transmission * 0.25;
}

// 月光用の簡易透過率。光源の中心方向へ 1 本だけ。
// 円盤の 4 サンプル（角半径 0.27 度）は、雲の高さ（数 km）でも数十 m しかずれず、
// 雲の密度の変化（数百 m 単位）に対して差が見えない。一方コストは 4 倍で、
// ディファードライティングの全ピクセルで「4 本 × LightSteps 回」の 3D ノイズ評価になっていた。
// さらに、地表に落ちる雲の影は柔らかいので詳細ノイズ（侵食）は見えない。基本形状だけで評価する。
float CloudSurfaceTransmittance(float3 position, float3 towardLight)
{
    if (towardLight.y <= 0)
    {
        return 0;
    }
    [branch] if (CloudUsesGaussian())
        return exp(-CloudMarchOpticalDepth(position, towardLight, CloudTrace.x) * CloudShape.w);
    float2 intervals[4];
    uint count = CloudIntervals(position, towardLight, CloudTrace.x, intervals);
    float opticalDepth = 0;
    [loop] for (uint interval = 0; interval < count; ++interval)
    {
        float stepLength = (intervals[interval].y - intervals[interval].x) / max(CloudQuality.y, 1u);
        [loop] for (uint sample = 0; sample < CloudQuality.y; ++sample)
        {
            float distance = intervals[interval].x + (sample + 0.5) * stepLength;
            opticalDepth += CloudDensityLod(position + towardLight * distance, false) * stepLength;
            if (opticalDepth * CloudShape.w > 9.21)
            {
                return 0;
            }
        }
    }
    return exp(-opticalDepth * CloudShape.w);
}

// 光学的厚さに倍率を掛ける。完全に遮光された場所に定数の光を加えない。
// 晴れた隙間（透過率 1）は常に同じ明るさ。ジオメトリの影はこの外で掛ける。
float CloudShaftTransmittance(float transmission)
{
    float contrast = CloudTemporal.w;
    if (contrast <= 0)
        return 1;
    return contrast == 1 ? transmission : pow(saturate(transmission), contrast);
}

#ifdef CLOUD_SUN_VOLUME_REGISTER
// 横方向は別々の太陽光線なので、光学的厚さでなく透過率を補間する。
// 例：不透明な 1 列（τ=256）が 1% 混ざると exp(-平均τ) は 0.077、平均透過率は 0.99。
// 高度方向は同じ光線上の積分値なので、従来どおり τ を線形補間してから exp を取る。
float CloudShaftColumnVisibility(float3 coord, float relativeSpacing, inout float weight)
{
    uint w, h, d;
    CloudSunVolume.GetDimensions(w, h, d);
    float resolution = CloudSunSampling.x;
    float2 pixel = clamp(coord.xy * resolution - 0.5, 0, resolution - 1);
    float2 f = frac(pixel);
    float2 a = floor(pixel) + 0.5;
    float2 b = min(a + 1, resolution - 0.5);
    float z = saturate(coord.z) * CloudSunSampling.y + 0.5;
    float3 step = rcp(float3(w, h, d));
    float4 tau;
    tau.x = CloudSunVolume.SampleLevel(CloudWrap, float3(a.x, a.y, z) * step, 0);
    tau.y = CloudSunVolume.SampleLevel(CloudWrap, float3(b.x, a.y, z) * step, 0);
    tau.z = CloudSunVolume.SampleLevel(CloudWrap, float3(a.x, b.y, z) * step, 0);
    tau.w = CloudSunVolume.SampleLevel(CloudWrap, float3(b.x, b.y, z) * step, 0);
    float4 t = exp(-tau * (CloudSunDepthScale() * CloudTemporal.w));
    float2 denom = max(1 - 2 * abs(coord.xy - 0.5), 1e-5);
    float2 footprint = relativeSpacing / (denom * denom);
    [branch] if (max(footprint.x, footprint.y) > 0.5)
    {
        // Beyond Nyquist, the gap between two stored sun rays is no longer uniform in
        // world space. Recover the interpolation fraction on the projected ground line.
        // For a cell on one side of centre, inverse(u) = (u-.5)/(1-2*abs(u-.5)) gives
        // f_world = f * d_right / lerp(d_left, d_right, f). The symmetric centre cell
        // uses f. Preserve the hardware-like filter on well-resolved features.
        float2 dLeft = 1 - 2 * abs(a / resolution - 0.5);
        float2 dRight = 1 - 2 * abs(b / resolution - 0.5);
        float2 physical = f * (dRight / max(lerp(dLeft, dRight, f), 1e-5));
        f = lerp(f, physical, smoothstep(0.5, 1.0, footprint));
        // The 4 samples are already resident. Only an under-resolved axis with a visible
        // contrast is evidence against this column. Vanish at that axis's texel centres
        // and interpolate the contrast on the other axis so crossing a cell is continuous.
        [branch] if (weight < 1)
        {
            float2 contrast = float2(lerp(abs(t.y - t.x), abs(t.w - t.z), f.y),
                                     lerp(abs(t.z - t.x), abs(t.w - t.y), f.x));
            float2 risk = smoothstep(1.0, 2.0, footprint) * (4 * f * (1 - f)) * contrast;
            // Keep the fully resolved/fully direct endpoints and their query budgets.
            // Between them, interpolate between the base confidence and its cube.
            weight *= 1 - (1 - weight * weight) * max(risk.x, risk.y);
        }
    }
    return lerp(lerp(t.x, t.y, f.x), lerp(t.z, t.w, f.x), f.y);
}

// 格子の外周では 1 テクセルの投影幅が急増し、雲より大きい四角い影ができる。
// 形状の元格子（ノイズは 16 周期のオクターブ）を解像できない範囲だけ実密度へ滑らかに戻す。
float CloudShaftFeatureWidth()
{
    if (CloudUsesSimulation())
    {
        uint w, h, d;
        CloudBaseNoise.GetDimensions(w, h, d);
        return rcp(max(CloudSimulation.z * max(w, d), 1e-6));
    }
    float frequency = CloudLayer.z > 0 && CloudLayer.w > 0 ? CloudShape.x : 0;
    [loop] for (uint i = 1; i < CloudQuality.w; ++i)
    {
        CloudLayerParameters layer = GetCloudLayer(i);
        if (layer.Layer.z > 0 && layer.Layer.w > 0)
            frequency = max(frequency, layer.Shape.x);
    }
    return rcp(max(16 * frequency, 1e-6));
}

float CloudShaftGridConfidence(float2 uv, float relativeSpacing)
{
    // 逆投影 x = u * width / (1 - 2|u|) の微分。両軸の実寸の二乗平均を使う。
    float2 denominator = max(1 - 2 * abs(uv - 0.5), 1e-5);
    float2 footprint = relativeSpacing / (denominator * denominator);
    return CloudSunGridWeight(uv) * (1 - smoothstep(1, 2, sqrt(0.5 * dot(footprint, footprint))));
}

// 格子が無い低い太陽でも、視線全体を中点の雲影で塗らない。視線を手前からたどり、
// 必要な区間の光線だけを直接積分する。隣接する 2 点を保持し、直接積分は 1 区間あたり最大 8 本。
struct CloudShaftPath
{
    float3 sun;
    float top;
    float3 start;
    float relativeSpacing;
    float3 span;
    uint count;
    int cell;
    float2 visibility;
    float2 active;
};

CloudShaftPath PrepareCloudShaftPath(float3 start, float3 end, float3 sun, uint budget)
{
    CloudShaftPath path = (CloudShaftPath)0;
    if (CloudTrace.z < 0.5 || CloudTemporal.w <= 0 || CloudQuality.w == 0)
        return path;
    path.start = start;
    path.span = end - start;
    path.sun = sun;
    // 8 点以下の短い積分ではジッター後の位置をそのまま使う。長い区間だけ 8 点を補間する。
    path.count = budget <= 8 ? 1u : 8u;
    path.cell = -2;
    if (CloudSunGridMatches(sun) && CloudSunLight.z > 0 && CloudSunGrid.w > CloudSunGrid.z)
    {
        path.top = CloudSunGrid.w;
        path.relativeSpacing = CloudSunLight.z / (CloudSunSampling.x * CloudShaftFeatureWidth());
    }
    else
    {
        path.top = CloudHeightBounds().y;
    }
    // 長い霧区間の大部分が雲頂より上でも、下側の影に直接積分の予算を使い切る。
    path.active = float2(0, 1);
    // 全区間が雲頂より上でも無効化しない。地平線下の太陽は惑星で遮られる。
    if (min(start.y, end.y) < path.top && max(start.y, end.y) >= path.top)
    {
        float crossing = saturate((path.top - start.y) / path.span.y);
        path.active = start.y < path.top ? float2(0, crossing) : float2(crossing, 1);
        path.start += path.span * path.active.x;
        path.span *= path.active.y - path.active.x;
    }
    return path;
}

float CloudShaftTraceVisibility(inout CloudShaftPath path, float3 position, float t)
{
    if (path.count == 0)
        return 1;
    if (path.sun.y <= 0)
        return 0;
    if (position.y >= path.top)
        return 1;
    float weight = 0;
    float grid = 0;
    [branch] if (path.relativeSpacing > 0)
    {
        float3 coord = CloudSunGridCoord(position);
        weight = CloudShaftGridConfidence(coord.xy, path.relativeSpacing);
        [branch] if (weight > 0)
            grid = CloudShaftColumnVisibility(coord, path.relativeSpacing, weight);
        if (weight >= 1)
            return grid;
    }

    // t はこの区間の実距離比（単調増加）。格子を再参照して二重にブレンドしない。
    float u = (t - path.active.x) / max(path.active.y - path.active.x, 1e-7);
    float q = clamp(u * path.count - 0.5, 0, float(path.count - 1));
    int cell = min((int)q, max((int)path.count - 2, 0));
    [branch] if (path.count == 1 || cell != path.cell)
    {
        bool advance = cell == path.cell + 1;
        if (advance)
            path.visibility.x = path.visibility.y;
        [loop] for (int i = advance ? 1 : 0; i < min((int)path.count, 2); ++i)
        {
            float3 p = path.count == 1 ? position : path.start + path.span * ((cell + i + 0.5) / path.count);
            float depth = CloudMarchOpticalDepth(p, path.sun, CloudTrace.x, 2 * CloudSolarRadius);
            float v = exp(-depth * CloudShape.w * CloudSunDepthScale() * CloudTemporal.w);
            if (i == 0)
                path.visibility.x = v;
            else
                path.visibility.y = v;
        }
        path.cell = cell;
    }
    float visibility = lerp(path.visibility.x, path.visibility.y, q - cell);
    return lerp(visibility, grid, weight);
}
#endif

#ifndef CLOUD_MEDIUM_NO_SCENE_LIGHTS
// 空と同じ Sun エンティティについて、CPU が Index+1 を書き込む。
int CloudSunIndex()
{
    int index = (int)round(SkySunDirection.w) - 1;
    return index >= 0 && index < min((int)LightCount.x, 160) ? index : -1;
}

// 光芒には侵食後の密度と太陽円盤の投影幅を使う。
// 地表の雲影フラグ（CloudTrace.w）は CPU 側の連動設定でのみ参照する。
float CloudShaftSunVisibility(float3 position)
{
    if (CloudTrace.z < 0.5 || CloudTemporal.w <= 0.0 || CloudSunIndex() < 0)
    {
        return 1.0;
    }
    float3 towardSun = SafeNormalizeCommon(SkySunDirection.xyz, float3(0, 1, 0));
    return towardSun.y > 0 ? CloudShaftTransmittance(CloudLightTransmittance(position, towardSun, 2 * CloudSolarRadius)) : 0.0;
}

float CloudSunVisibility(float3 position)
{
    if (CloudTrace.z < 0.5 || CloudTrace.w < 0.5 || CloudSunIndex() < 0)
    {
        return 1;
    }
    float3 towardSun = SafeNormalizeCommon(SkySunDirection.xyz, float3(0, 1, 0));
    if (towardSun.y <= 0)
    {
        return 0; // 不透明な惑星が地平線より下からの太陽光を遮る。
    }
    // 低仰角の夕日では遠方の雲影が数万 m 引き伸ばされて鋭い水平縞になりやすいため、
    // 見かけの太陽角径を広げて遠方雲影を物理的に柔らかく拡散させる。
    float grazingBlur = (1.0f - smoothstep(0.02f, 0.18f, towardSun.y)) * 0.035f;
    float angularDiameter = max(2.0f * CloudSolarRadius, grazingBlur);
    // Surface shadows must not depend on the camera-centered, nonuniform
    // shaft grid. Integrate the same world-space ray for a fixed receiver.
    float savedFootprint = CloudSampleFootprint;
    CloudSampleFootprint = 0;
    float depth = CloudMarchOpticalDepth(position, towardSun, CloudTrace.x, angularDiameter);
    CloudSampleFootprint = savedFootprint;
    return exp(-depth * CloudShape.w * CloudSunDepthScale());
}
#endif

#endif

