#ifndef CLOUD_MEDIUM
#define CLOUD_MEDIUM
Texture3D<float> CloudBaseNoise : register(t31);
Texture3D<float> CloudDetailNoise : register(t32);
SamplerState CloudWrap : register(s3);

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
};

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
    float large = CloudDetailNoise.SampleLevel(CloudWrap, uv, 0);
    float small = CloudDetailNoise.SampleLevel(CloudWrap, uv * 2.83 + float3(0.31, 0.57, 0.13), 0);
    // ピクセルより細かいオクターブは平均値へ寄せ、遠景の縞とちらつきを防ぐ。
    large = lerp(0.5, large, CloudNoiseVisibility(layer.Shape.y, 32.0));
    small = lerp(0.5, small, CloudNoiseVisibility(layer.Shape.y * 2.83, 32.0));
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

// 雲解像モデルの体積消散係数 σ_ext [1/m]（CloudBaseNoise のスロットに束縛される）。
// CloudShape.w（m / ワールド単位）を掛けると、ワールド単位あたりの消散係数になる。
float CloudSimulationExtinction(float3 worldPosition, CloudLayerParameters layer, bool detail)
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
    float billow = detail ? CloudSimulationBillows(worldPosition, layer) : 1;
    return CloudSimulationEdge(extinction, edgeExtinction, billow, erosion);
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

// 占有区間をソートして結合し、空の隙間を飛ばして重複部分は一度だけ積分する。
uint CloudIntervals(float3 origin, float3 direction, float limit, out float2 intervals[4])
{
    uint count = 0;
    [unroll] for (uint clearIndex = 0; clearIndex < 4; ++clearIndex)
    {
        // 空の区間は、開始位置が limit より小さい全占有区間の後に並べる。
        intervals[clearIndex] = float2(limit, limit);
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

// detail = false は基本形状だけを返す（詳細ノイズの 3D サンプルを省く）。
// 空白のスキップと、遠い光のサンプルで使う。浸食は輪郭を削るだけなので、基本形状は上限として安全。
float CloudLayerDensityLod(float3 worldPosition, CloudLayerParameters layer, uint index, bool detail)
{
    [branch] if (CloudUsesSimulation())
    {
        return index == 0 && layer.Layer.z > 0 ? CloudSimulationExtinction(worldPosition, layer, detail) : 0;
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
    float3 advectedBaseUv = baseUv + warpVector * warpStrength;

    float baseNoise = CloudBaseNoise.SampleLevel(CloudWrap, advectedBaseUv, 0);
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
    float coverageShape = shape * gradient;
    if (!detail)
    {
        return saturate(coverageShape) * layer.Layer.w;
    }
    // 細部ノイズは上向きの対流とワープによる渦を伴い、輪郭が沸き立つように変化する。
    float3 detailUv = worldPosition * layer.Shape.y + noiseOffset;
    detailUv.xz -= layer.Wind.zw + windDir * (height * 0.18);
    detailUv.y -= detailPhase * 0.85;
    detailUv += warpVector * 0.14;
    float detailNoise = CloudDetailNoise.SampleLevel(CloudWrap, detailUv, 0);
    // 遠景では詳細ノイズ（32^3）の 1 テクセルがピクセルより小さくなり、風で動くと縞やちらつきになる。
    // ピクセルで解像できない分は平均値（0.5）へ寄せる（ミップの代わりの前置フィルター）。
    detailNoise = lerp(0.5, detailNoise, CloudNoiseVisibility(layer.Shape.y, 32.0));
    // 下側は細かく（ちぎれた雲底）、上側はふくらんだ（反転した）詳細で浸食する
    float detailModifier = lerp(detailNoise, 1.0 - detailNoise, saturate(height * 3.5));
    return saturate(coverageShape - detailModifier * layer.Shape.z * (1.0 - coverageShape)) * layer.Layer.w;
}

float CloudLayerDensity(float3 worldPosition, CloudLayerParameters layer, uint index)
{
    return CloudLayerDensityLod(worldPosition, layer, index, true);
}

float CloudDensity(float3 worldPosition)
{
    float density = CloudLayerDensity(worldPosition, GetCloudLayer(0), 0);
    [branch] if (CloudQuality.w <= 1)
    {
        return density;
    }
    [loop] for (uint index = 1; index < CloudQuality.w; ++index)
    {
        density += CloudLayerDensity(worldPosition, GetCloudLayer(index), index);
    }
    return density;
}

float CloudDensityLod(float3 worldPosition, bool detail)
{
    float density = CloudLayerDensityLod(worldPosition, GetCloudLayer(0), 0, detail);
    [branch] if (CloudQuality.w <= 1)
    {
        return density;
    }
    [loop] for (uint index = 1; index < CloudQuality.w; ++index)
    {
        density += CloudLayerDensityLod(worldPosition, GetCloudLayer(index), index, detail);
    }
    return density;
}

// 空の光（環境光）がどれだけ届くか：真上の 2 点の雲による遮り（雲解像モデル用）。
// 光は多重散乱で回り込むので、光学的厚さを 1/10 に弱めて使う（濃い雲の内部でも真っ暗にしない）。
// 雲底や塔の間の谷間が暗く、雲頂が明るくなり、のっぺりした一様な明るさを崩す。
float CloudSimulationSkyVisibility(float3 position, float distance)
{
    const float3 up = float3(0, 1, 0);
    float opticalDepth = CloudDensityLod(position + up * (distance * 0.08), false) * (distance * 0.16) +
                         CloudDensityLod(position + up * (distance * 0.30), false) * (distance * 0.28);
    return exp(-0.1 * CloudSimulationVertical.w * opticalDepth * CloudShape.w);
}

// 雲の内部の照明用の光マーチ。地表の影用（CloudLightTransmittance）とは別。
//  ・距離を指数的に伸ばす（近くは細かく、遠くは粗く）。全区間（数 km）を等分していた従来より、
//    自己遮蔽の細部が出て、サンプル数も少なくて済む
//  ・最初の 2 サンプル以外は基本形状のみ（詳細ノイズを省く）
//  ・最後に長いサンプルを 1 つ追加して、遠くの雲の塊による遮蔽も拾う
float CloudMarchOpticalDepth(float3 position, float3 towardLight, float maxDistance)
{
    const uint stepCount = clamp(CloudQuality.y, 2u, 16u);
    float opticalDepth = 0;
    float previous = 0;
    // 1 + r + r^2 + ... = maxDistance になる公比 r = 1.6 の等比数列
    const float ratio = 1.6;
    float first = maxDistance * (ratio - 1) / (pow(ratio, (float)stepCount) - 1);
    float segment = first;
    [loop] for (uint i = 0; i < stepCount; ++i)
    {
        float distance = previous + segment * 0.5;
        float density = CloudDensityLod(position + towardLight * distance, i < 2);
        opticalDepth += density * segment;
        previous += segment;
        segment *= ratio;
        if (opticalDepth * CloudShape.w > 9.21)
        {
            return opticalDepth;
        }
    }
    // 遠方の塊：光線方向に maxDistance の 3 倍先を 1 サンプル
    opticalDepth += CloudDensityLod(position + towardLight * (maxDistance * 2.5), false) * maxDistance * 2.0;
    return opticalDepth;
}

float CloudHG(float cosine)
{
    float g = CloudLighting.x;
    return (1 - g * g) / (12.566370614 * pow(max(1 + g * g - 2 * g * cosine, 0.001), 1.5));
}

float CloudHGg(float cosine, float g)
{
    return (1 - g * g) / (12.566370614 * pow(max(1 + g * g - 2 * g * cosine, 0.001), 1.5));
}

// 二重ローブ（前方の銀の縁 + 弱い後方散乱）。設定の g を前方ローブに使う
float CloudDualPhase(float cosine, float g)
{
    return lerp(CloudHGg(cosine, -0.25 * saturate(g / 0.85)), CloudHGg(cosine, g), 0.75);
}

// Draine (2003) の位相関数。α = 0 で HG、g = 0, α = 1 で Rayleigh になる。
float CloudDraine(float cosine, float g, float alpha)
{
    float g2 = g * g;
    float hg = (1 - g2) / (12.566370614 * pow(max(1 + g2 - 2 * g * cosine, 0.001), 1.5));
    return hg * (1 + alpha * cosine * cosine) / (1 + alpha * (1 + 2 * g2) / 3);
}

// 水滴による Mie 散乱の近似：HG の前方ピークと Draine の本体の混合（Jendersie & d'Eon 2023, Eq. 3）。
// anisotropyScale は多重散乱のオクターブで異方性を弱めるための倍率。
float CloudMiePhase(float cosine, float anisotropyScale)
{
    return lerp(CloudHGg(cosine, CloudOptics.x * anisotropyScale),
                CloudDraine(cosine, CloudOptics.y * anisotropyScale, CloudOptics.z), CloudOptics.w);
}

float CloudPhase(float cosine, float anisotropyScale)
{
    [branch] if (CloudUsesSimulation())
    {
        return CloudMiePhase(cosine, anisotropyScale);
    }
    return CloudDualPhase(cosine, CloudLighting.x * anisotropyScale);
}

float CloudLightTransmittance(float3 position, float3 towardSun, float angularDiameter = 0)
{
    float2 intervals[4];
    uint count = CloudIntervals(position, towardSun, CloudTrace.x, intervals);
    float opticalDepth = 0;
    [loop] for (uint interval = 0; interval < count; ++interval)
    {
        float stepLength = (intervals[interval].y - intervals[interval].x) / max(CloudQuality.y, 1u);
        [loop] for (uint sample = 0; sample < CloudQuality.y; ++sample)
        {
            float distance = intervals[interval].x + (sample + 0.5) * stepLength;
            // 太陽円盤が雲層で覆う幅より細かい侵食ノイズを平均化する。
            float previousFootprint = CloudSampleFootprint;
            CloudSampleFootprint = max(previousFootprint, distance * angularDiameter);
            opticalDepth += CloudDensity(position + towardSun * distance) * stepLength;
            CloudSampleFootprint = previousFootprint;
            if (opticalDepth * CloudShape.w > 9.21)
            {
                return 0;
            }
        }
    }
    return exp(-opticalDepth * CloudShape.w);
}

// 太陽円盤の等面積サンプル 4 個を平均する（角半径は約 0.266 度）。
static const float CloudSolarRadius = 0.00465;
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

// 月光と光芒用の簡易透過率。光源の中心方向へ 1 本だけ。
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

// 雲間の光芒だけに作用する。1 未満では遮光を徐々に外し、1 を超えたら光学的厚さを増す。
// 晴れた隙間（透過率 1）は常に同じ明るさ。ジオメトリの影はこの外で掛ける。
float CloudShaftTransmittance(float transmission)
{
    float contrast = CloudTemporal.w;
    float result = transmission;
    [branch] if (contrast > 1.0)
    {
        result = pow(max(transmission, 0.0), contrast);
    }
    else if (contrast < 1.0)
    {
        result = lerp(1.0, transmission, contrast);
    }
    return result;
}

#ifndef CLOUD_MEDIUM_NO_SCENE_LIGHTS
// 空と同じ Sun エンティティについて、CPU が Index+1 を書き込む。
int CloudSunIndex()
{
    int index = (int)round(SkySunDirection.w) - 1;
    return index >= 0 && index < min((int)LightCount.x, 160) ? index : -1;
}

// フロクセル外の大気・高さフォグでは地表と同じ軽量な積分を使う。
// 地表の雲影フラグ（CloudTrace.w）は CPU 側の連動設定でのみ参照する。
float CloudShaftSunVisibility(float3 position)
{
    if (CloudTrace.z < 0.5 || CloudTemporal.w <= 0.0 || CloudSunIndex() < 0)
    {
        return 1.0;
    }
    float3 towardSun = SafeNormalizeCommon(SkySunDirection.xyz, float3(0, 1, 0));
    return towardSun.y > 0 ? CloudShaftTransmittance(CloudSurfaceTransmittance(position, towardSun)) : 0.0;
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
    return CloudLightTransmittance(position, towardSun, 2.0 * CloudSolarRadius);
}
#endif

#endif

