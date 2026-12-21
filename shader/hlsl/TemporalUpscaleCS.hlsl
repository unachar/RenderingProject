#include "TemporalMaterialState.hlsli"

Texture2D<float4> Color : register(t0);
Texture2D<float> Depth : register(t1);
Texture2D<float4> Velocity : register(t2);
Texture2D<float4> History : register(t3);
Texture2D<float> HistoryDepth : register(t4);
Texture2D<float> Revealage : register(t5);
Texture2D<float2> DetailHistory : register(t6);
Texture2D<float4> GBufferBaseColor : register(t7);
RWTexture2D<float4> Output : register(u0);
RWTexture2D<float> OutputDepth : register(u1);
RWTexture2D<float2> OutputDetail : register(u2);
#ifdef TSR_WRITE_DISPLAY
RWTexture2D<float4> DisplayOutput : register(u3);
#endif
#if TSR_NEURAL_CAPTURE
// 補助 MLP のファインチューニング用（tools/tsr_neural_finetune.py）。
// 補助を適用した出力画素ごとに、特徴量と最終ブレンドの入力を 5 個の float4 で書き出す。
#define TSR_NEURAL_CAPTURE_STRIDE 5
RWStructuredBuffer<float4> NeuralCapture : register(u4);
static float4 g_NeuralCapture[TSR_NEURAL_CAPTURE_STRIDE];
#endif
SamplerState LinearClamp : register(s0);

cbuffer Constants : register(b0)
{
    float4 Extent;     // 入力 xy、出力 zw。
    float4 Jitter;     // 現在 xy、前回 zw。正規化 UV の +Y は下向き。
    float4 Parameters; // 履歴の有効フラグ、透過残量の有効フラグ、サブピクセル AA、細部の安定性。
    float4x4 InvCurrent, Previous;
    float4 Reconstruction; // 平面の深度、薄い形状、マテリアルの時間変化マスク、予約領域。
};
#ifndef TSR_USE_SHARED_TILE
#define TSR_USE_SHARED_TILE 1
#endif
#ifndef TSR_STATIC_DEPTH_PROJECTION
#define TSR_STATIC_DEPTH_PROJECTION 0
#endif

float3 ToY(float3 c)
{
    return float3(dot(c, float3(.25, .5, .25)), c.r - c.b, c.g - (c.r + c.b) * .5);
}

#define TSR_TILE_WIDTH 12
#if TSR_USE_SHARED_TILE
uint PackHalf2(float2 value)
{
    return f32tof16(value.x) | (f32tof16(value.y) << 16u);
}

float2 UnpackHalf2(uint packed)
{
    return float2(f16tof32(packed & 0xffffu), f16tof32(packed >> 16u));
}

uint2 PackHalf4(float4 value)
{
    return uint2(PackHalf2(value.xy), PackHalf2(value.zw));
}

float4 UnpackHalf4(uint2 packed)
{
    return float4(UnpackHalf2(packed.x), UnpackHalf2(packed.y));
}

groupshared uint2 CurrentTileColor[TSR_TILE_WIDTH * TSR_TILE_WIDTH];
groupshared float CurrentTileDepth[TSR_TILE_WIDTH * TSR_TILE_WIDTH];
groupshared int2 CurrentTileOrigin;

int CurrentTileStart(float first, float inputSize)
{
    return clamp((int)floor(first - .5) - 1, 0, (int)inputSize - 1);
}

int CurrentTileEnd(float last, float inputSize)
{
    return clamp((int)floor(last - .5) + 2, 0, (int)inputSize - 1);
}

void PrepareCurrentTile(uint2 group, uint lane)
{
    // 8x8 の出力ピクセルが参照する近傍 3x3 領域（最大 12x12 入力テクセル）を共有メモリにキャッシュする。
    // 色は FP16 にパックして共有メモリ使用量を半減し、SM の同時実行ワープ数を高める。
    if (all(Extent.xy <= Extent.zw))
    {
        float2 first = ((float2(group * 8) + .5) / Extent.zw + Jitter.xy) * Extent.xy;
        float2 last = ((float2(group * 8 + 7) + .5) / Extent.zw + Jitter.xy) * Extent.xy;
        int2 origin = int2(CurrentTileStart(first.x, Extent.x), CurrentTileStart(first.y, Extent.y));
        int2 end = int2(CurrentTileEnd(last.x, Extent.x), CurrentTileEnd(last.y, Extent.y));
        uint2 size = uint2(end - origin + 1);
        if (lane == 0)
        {
            CurrentTileOrigin = origin;
        }
        for (uint index = lane; index < size.x * size.y; index += 64)
        {
            uint2 local = uint2(index % size.x, index / size.x);
            int2 pixel = origin + int2(local);
            uint slot = local.y * TSR_TILE_WIDTH + local.x;
            CurrentTileColor[slot] = PackHalf4(Color.Load(int3(pixel, 0)));
            CurrentTileDepth[slot] = Depth.Load(int3(pixel, 0));
        }
        // このグループ内で一様なバリアは、不完全なグループの return より前に置く。
        GroupMemoryBarrierWithGroupSync();
    }
}
#endif
float4 LoadCurrentColor(int2 pixel)
{
#if TSR_USE_SHARED_TILE
    if (all(Extent.xy <= Extent.zw))
    {
        int2 local = pixel - CurrentTileOrigin;
        return UnpackHalf4(CurrentTileColor[local.y * TSR_TILE_WIDTH + local.x]);
    }
#endif
    return Color.Load(int3(pixel, 0));
}

float LoadCurrentDepth(int2 pixel)
{
#if TSR_USE_SHARED_TILE
    if (all(Extent.xy <= Extent.zw))
    {
        int2 local = pixel - CurrentTileOrigin;
        return CurrentTileDepth[local.y * TSR_TILE_WIDTH + local.x];
    }
#endif
    return Depth.Load(int3(pixel, 0));
}

float3 FromY(float3 c)
{
    return float3(c.x + c.y * .5 - c.z * .5, c.x + c.z * .5, c.x - c.y * .5 - c.z * .5);
}

float4 CatmullRomWeights(float fraction)
{
    float square = fraction * fraction;
    float cube = square * fraction;
    return float4(-.5 * fraction + square - .5 * cube,
                  1 - 2.5 * square + 1.5 * cube,
                  .5 * fraction + 2 * square - 1.5 * cube,
                  -.5 * square + .5 * cube);
}

bool UseStaticAccumulation()
{
    // 静止面のサンプル蓄積は 2 倍から使う。勾配の計算を伴う方向性カーネルは従来どおり 4 倍から。
    // 内部解像度は roundf(表示サイズ × 0.5)。奇数の軸は切り上げ、等倍の 1×1 は除外する。
    const float2 halfExtent = ceil(Extent.zw * .5);
    return Parameters.z > .5 && Parameters.w > .5 && Reconstruction.x > .5 &&
           all(Extent.xy <= halfExtent) && any(Extent.xy < Extent.zw);
}

float4 Reconstruct(float2 uv)
{
    // ハードウェアのバイリニア補間を使って Catmull-Rom の 4x4 を 5 タップへ縮約する
    // （ReconstructHistory と同じ手法：中央 2x2 を 1 タップにまとめ、寄与の小さい 4 隅を省く）。
    float2 position = uv * Extent.xy - .5;
    float2 base = floor(position);
    float2 fraction = position - base;
    float4 weightsX = CatmullRomWeights(fraction.x);
    float4 weightsY = CatmullRomWeights(fraction.y);
    float2 middleWeight = float2(weightsX.y + weightsX.z, weightsY.y + weightsY.z);
    float2 invExtent = rcp(Extent.xy);
    float2 middleUv = (base + .5 + float2(weightsX.z, weightsY.z) / middleWeight) * invExtent;
    float2 lowUv = (base - .5) * invExtent;
    float2 highUv = (base + 2.5) * invExtent;

    float4 tapCenter = Color.SampleLevel(LinearClamp, middleUv, 0);
    float4 tapLeft = Color.SampleLevel(LinearClamp, float2(lowUv.x, middleUv.y), 0);
    float4 tapRight = Color.SampleLevel(LinearClamp, float2(highUv.x, middleUv.y), 0);
    float4 tapUp = Color.SampleLevel(LinearClamp, float2(middleUv.x, lowUv.y), 0);
    float4 tapDown = Color.SampleLevel(LinearClamp, float2(middleUv.x, highUv.y), 0);

    float4 color = tapCenter * (middleWeight.x * middleWeight.y) +
                   tapLeft * (weightsX.x * middleWeight.y) +
                   tapRight * (weightsX.w * middleWeight.y) +
                   tapUp * (weightsY.x * middleWeight.x) +
                   tapDown * (weightsY.w * middleWeight.x);
    float totalWeight = 1 - (weightsX.x + weightsX.w) * (weightsY.x + weightsY.w);
    color /= totalWeight;

    // 長く保持する最初の色に負のサイドローブによる明暗の縁を残さない。
    // 5 倍を超える場合は引き続き全フレームで制限する。
    bool limitRinging = any(Extent.xy < Extent.zw * .2) || (Parameters.x < .5 && UseStaticAccumulation());
    if (limitRinging)
    {
        float4 supportMin = min(tapCenter, min(min(tapLeft, tapRight), min(tapUp, tapDown)));
        float4 supportMax = max(tapCenter, max(max(tapLeft, tapRight), max(tapUp, tapDown)));
        color = clamp(color, supportMin, supportMax);
    }
    return max(color, 0);
}

float4 ReconstructHistory(float2 uv, float4 historyTexel, bool alignedHistory)
{
    [branch] if (alignedHistory)
    {
        // 画素中心付近では round(uv * size - .5) と履歴状態を読んだ int(uv * size) が一致する。
        return max(historyTexel, 0);
    }
    float2 position = uv * Extent.zw - .5;

    float2 base = floor(position);
    float2 fraction = position - base;
    float4 weightsX = CatmullRomWeights(fraction.x);
    float4 weightsY = CatmullRomWeights(fraction.y);
    float2 middleWeight = float2(weightsX.y + weightsX.z, weightsY.y + weightsY.z);
    float2 invExtent = rcp(Extent.zw);
    float2 middleUv = (base + .5 + float2(weightsX.z, weightsY.z) / middleWeight) * invExtent;
    float2 lowUv = (base - .5) * invExtent;
    float2 highUv = (base + 2.5) * invExtent;

    // Merge the two positive taps on each axis using bilinear filtering.
    // Drop the four weak corner terms and normalize to preserve flat colors.
    float4 reconstructed = History.SampleLevel(LinearClamp, middleUv, 0) * (middleWeight.x * middleWeight.y);
    reconstructed += History.SampleLevel(LinearClamp, float2(lowUv.x, middleUv.y), 0) * (weightsX.x * middleWeight.y);
    reconstructed += History.SampleLevel(LinearClamp, float2(highUv.x, middleUv.y), 0) * (weightsX.w * middleWeight.y);
    reconstructed += History.SampleLevel(LinearClamp, float2(middleUv.x, lowUv.y), 0) * (weightsY.x * middleWeight.x);
    reconstructed += History.SampleLevel(LinearClamp, float2(middleUv.x, highUv.y), 0) * (weightsY.w * middleWeight.x);
    float totalWeight = 1 - (weightsX.x + weightsX.w) * (weightsY.x + weightsY.w);
    return max(reconstructed / totalWeight, 0);
}

bool DepthMatches(float sampleDepth, float expectedDepth, float tolerance)
{
    // Reverse Z uses zero for the sky. Keep even the farthest geometry distinct.
    // Both predicates are cheap; don't serialize independent corner loads on a per-tap branch.
    return all(bool2((sampleDepth > 0) == (expectedDepth > 0), abs(sampleDepth - expectedDepth) <= tolerance));
}

float HistoryDepthTolerance(float depth)
{
    // Preserve the subpixel allowance at ordinary distances. In the distance,
    // limit it to a fraction of reverse-Z depth to avoid merging distinct surfaces.
    return max(max(2e-7, depth * .01), min(.0002, depth * .04));
}

bool HistoryDepthMatches(float2 uv, float centerDepth, float expectedDepth, float footprintTolerance,
                         bool searchFootprint, bool acceptRidge)
{
    // 履歴深度はポイントサンプリングする。前景と空を補間すると架空の面が生まれ、
    // 輪郭の AA に必要なサブピクセルの被覆が除外されてしまう。
    // 被覆がジッターに伴って移動するため、入力サンプル 1 個分の投影範囲を覆う。
    const float tolerance = max(HistoryDepthTolerance(expectedDepth), footprintTolerance);
    const bool accepted = any(bool2(acceptRidge, DepthMatches(centerDepth, expectedDepth, tolerance)));
    [branch] if (accepted || !searchFootprint)
    {
        return accepted;
    }
    const int2 maximumPixel = int2(Extent.zw) - 1;
    bool matches = false;
    [unroll] for (int y = -1; y <= 1; y += 2)
    {
        [unroll] for (int x = -1; x <= 1; x += 2)
        {
            const float2 sampleUv = uv + float2(x, y) / Extent.xy;
            const int2 samplePixel = clamp(int2(sampleUv * Extent.zw), 0, maximumPixel);
            matches = DepthMatches(HistoryDepth.Load(int3(samplePixel, 0)), expectedDepth, tolerance) || matches;
        }
    }
    return matches;
}
struct Neighborhood
{
    int2 VelocityPixel;
    float Nearest;
    float3 MinimumColor;
    float3 MaximumColor;
    float3 RawMinimumColor; // 分散で狭める前の 3x3 の最小・最大。
    float3 RawMaximumColor;
    float3 Mean;
    float3 Sigma;
    float3 CenterColor;
    float4 CardinalLuma;
    float4 CardinalDepth;
    float2 EdgeNormal;
};

// 生の 3x3 の範囲を、平均 ±1.5σ の分散ボックスで狭める。
Neighborhood CompleteNeighborhood(Neighborhood neighborhood)
{
    neighborhood.MinimumColor = max(neighborhood.RawMinimumColor, neighborhood.Mean - 1.5 * neighborhood.Sigma);
    neighborhood.MaximumColor = min(neighborhood.RawMaximumColor, neighborhood.Mean + 1.5 * neighborhood.Sigma);
    return neighborhood;
}

Neighborhood GatherNeighborhood(int2 pixel, float depth, bool directionalSupport)
{
    int2 velocityPixel = pixel;
    float nearest = depth;
    float3 minimumColor = 1e20;
    float3 maximumColor = -1e20;
    float3 mean = 0;
    float3 square = 0;
    float3 centerColor = LoadCurrentColor(pixel).rgb;
    float4 cardinalLuma = 0; // 3x3 のタップから再利用する左、右、上、下。
    float4 cardinalDepth = depth;
    float4 cornerLuma = 0; // 左上、右上、左下、右下。
    [unroll] for (int y = -1; y <= 1; ++y)
    {
        [unroll] for (int x = -1; x <= 1; ++x)
        {
            int2 neighbor = clamp(pixel + int2(x, y), 0, int2(Extent.xy) - 1);
            float neighborDepth = LoadCurrentDepth(neighbor);
            if (x == -1 && y == 0)
            {
                cardinalDepth.x = neighborDepth;
            }
            if (x == 1 && y == 0)
            {
                cardinalDepth.y = neighborDepth;
            }
            if (x == 0 && y == -1)
            {
                cardinalDepth.z = neighborDepth;
            }
            if (x == 0 && y == 1)
            {
                cardinalDepth.w = neighborDepth;
            }
            if (neighborDepth > nearest)
            {
                nearest = neighborDepth;
                velocityPixel = neighbor;
            }
            float3 color = ToY(LoadCurrentColor(neighbor).rgb);
            if (x != 0 && y != 0)
            {
                cornerLuma[y + 1 + (x + 1) / 2] = color.x;
            }
            if (x == -1 && y == 0)
            {
                cardinalLuma.x = color.x;
            }
            if (x == 1 && y == 0)
            {
                cardinalLuma.y = color.x;
            }
            if (x == 0 && y == -1)
            {
                cardinalLuma.z = color.x;
            }
            if (x == 0 && y == 1)
            {
                cardinalLuma.w = color.x;
            }
            minimumColor = min(minimumColor, color);
            maximumColor = max(maximumColor, color);
            mean += color;
            square += color * color;
        }
    }
    mean /= 9;
    float3 sigma = sqrt(max(square / 9 - mean * mean, 0));
    float2 edgeNormal = 0;
    [branch] if (directionalSupport)
    {
        float2 diagonals = cornerLuma.wy - cornerLuma.xz;
        float2 gradient = 2 * (cardinalLuma.yw - cardinalLuma.xz) +
                          float2(diagonals.x + diagonals.y, diagonals.x - diagonals.y);
        float contrast = max(maximumColor.x - minimumColor.x, .01);
        float gradientSq = dot(gradient, gradient);
        float edgeConfidence = saturate((gradientSq / (16 * contrast * contrast) - .25) * 4);
        edgeNormal = gradient * rsqrt(max(gradientSq, 1e-8)) * sqrt(edgeConfidence);
    }
    Neighborhood result;
    result.RawMinimumColor = minimumColor;
    result.RawMaximumColor = maximumColor;
    result.VelocityPixel = velocityPixel;
    result.Nearest = nearest;
    result.Mean = mean;
    result.Sigma = sigma;
    result.CenterColor = centerColor;
    result.CardinalLuma = cardinalLuma;
    result.CardinalDepth = cardinalDepth;
    result.EdgeNormal = edgeNormal;
    return CompleteNeighborhood(result);
}

bool UseDirectionalSupport()
{
    return Parameters.z > .5 && all(Extent.xy <= Extent.zw * .25);
}

#if TSR_USE_SHARED_TILE
// 近傍の統計は入力画素だけで決まる。拡大時は同じ入力画素を複数の出力画素が参照するため、
// 8x8 グループが参照する入力画素ぶんだけ先に計算して共有する。拡大率 r で計算量はおよそ 1/r^2 になり、
// 入力解像度を下げるほど TSR 自体の負荷も下がる。統計値は FP16 にパックして共有メモリを半減する。
#define TSR_NEIGHBORHOOD_WIDTH 9
#define TSR_NEIGHBORHOOD_COUNT (TSR_NEIGHBORHOOD_WIDTH * TSR_NEIGHBORHOOD_WIDTH)
groupshared uint3 CachedRawMinMax[TSR_NEIGHBORHOOD_COUNT];   // min.xyz + max.xyz (6 halfs)
groupshared uint3 CachedMeanSigma[TSR_NEIGHBORHOOD_COUNT];   // mean.xyz + sigma.xyz (6 halfs)
groupshared uint2 CachedCardinalLuma[TSR_NEIGHBORHOOD_COUNT]; // 4 halfs
groupshared uint CachedEdgeNormal[TSR_NEIGHBORHOOD_COUNT];    // 2 halfs
groupshared float CachedNearest[TSR_NEIGHBORHOOD_COUNT];      // 逆 Z 深度は FP32 のまま保持する
groupshared int CachedVelocityOffset[TSR_NEIGHBORHOOD_COUNT]; // dx, dy を各 16 ビットにパック
groupshared int2 NeighborhoodOrigin;
groupshared int2 NeighborhoodSize;

bool UseNeighborhoodCache()
{
    // 拡大率が 1.25 倍未満では、グループが参照する入力画素数が出力画素数（64）を超えて得をしない。
    return Parameters.x > .5 && all(Extent.xy * 1.25 <= Extent.zw);
}

void PrepareNeighborhoodCache(uint2 group, uint lane)
{
    // Resolve() の pixel = int(source * Extent.xy) と同じ式で、グループ内の最初と最後の入力画素を求める。
    const float2 first = ((float2(group * 8) + .5) / Extent.zw + Jitter.xy) * Extent.xy;
    const float2 last = ((float2(group * 8 + 7) + .5) / Extent.zw + Jitter.xy) * Extent.xy;
    const int2 maximumPixel = int2(Extent.xy) - 1;
    const int2 origin = clamp(int2(floor(first)), 0, maximumPixel);
    const int2 end = clamp(int2(floor(last)), 0, maximumPixel);
    const int2 size = min(end - origin + 1, TSR_NEIGHBORHOOD_WIDTH);
    if (lane == 0)
    {
        NeighborhoodOrigin = origin;
        NeighborhoodSize = size;
    }
    const bool directionalSupport = UseDirectionalSupport();
    for (uint index = lane; index < uint(size.x * size.y); index += 64)
    {
        const int2 local = int2(index % uint(size.x), index / uint(size.x));
        const int2 pixel = origin + local;
        const Neighborhood neighborhood = GatherNeighborhood(pixel, LoadCurrentDepth(pixel), directionalSupport);
        const uint slot = local.y * TSR_NEIGHBORHOOD_WIDTH + local.x;
        CachedRawMinMax[slot] = uint3(PackHalf2(neighborhood.RawMinimumColor.xy),
                                      PackHalf2(float2(neighborhood.RawMinimumColor.z, neighborhood.RawMaximumColor.x)),
                                      PackHalf2(neighborhood.RawMaximumColor.yz));
        CachedMeanSigma[slot] = uint3(PackHalf2(neighborhood.Mean.xy),
                                      PackHalf2(float2(neighborhood.Mean.z, neighborhood.Sigma.x)),
                                      PackHalf2(neighborhood.Sigma.yz));
        CachedCardinalLuma[slot] = PackHalf4(neighborhood.CardinalLuma);
        CachedEdgeNormal[slot] = PackHalf2(neighborhood.EdgeNormal);
        CachedNearest[slot] = neighborhood.Nearest;
        const int2 offset = neighborhood.VelocityPixel - pixel;
        CachedVelocityOffset[slot] = ((offset.y + 16) << 8) | (offset.x + 16);
    }
    GroupMemoryBarrierWithGroupSync();
}
#endif

Neighborhood LoadNeighborhood(int2 pixel, float depth, bool directionalSupport)
{
#if TSR_USE_SHARED_TILE
    if (UseNeighborhoodCache())
    {
        const int2 local = pixel - NeighborhoodOrigin;
        if (all(local >= 0) && all(local < NeighborhoodSize))
        {
            const uint slot = local.y * TSR_NEIGHBORHOOD_WIDTH + local.x;
            const int2 maximumPixel = int2(Extent.xy) - 1;
            const uint3 rawMinMax = CachedRawMinMax[slot];
            const float2 rawMinXy = UnpackHalf2(rawMinMax.x);
            const float2 rawMinZMaxX = UnpackHalf2(rawMinMax.y);
            const float2 rawMaxYz = UnpackHalf2(rawMinMax.z);
            const uint3 meanSigma = CachedMeanSigma[slot];
            const float2 meanXy = UnpackHalf2(meanSigma.x);
            const float2 meanZSigmaX = UnpackHalf2(meanSigma.y);
            const float2 sigmaYz = UnpackHalf2(meanSigma.z);
            const int packedOffset = CachedVelocityOffset[slot];
            const int2 velocityOffset = int2((packedOffset & 0xff) - 16, ((packedOffset >> 8) & 0xff) - 16);
            Neighborhood result;
            result.VelocityPixel = pixel + velocityOffset;
            result.Nearest = CachedNearest[slot];
            result.RawMinimumColor = float3(rawMinXy, rawMinZMaxX.x);
            result.RawMaximumColor = float3(rawMinZMaxX.y, rawMaxYz);
            result.Mean = float3(meanXy, meanZSigmaX.x);
            result.Sigma = float3(meanZSigmaX.y, sigmaYz);
            result.CenterColor = LoadCurrentColor(pixel).rgb;
            result.CardinalLuma = UnpackHalf4(CachedCardinalLuma[slot]);
            // 深度は共有タイルから直接読むほうが、キャッシュへ保存するより安い。
            result.CardinalDepth = float4(LoadCurrentDepth(clamp(pixel - int2(1, 0), 0, maximumPixel)),
                                          LoadCurrentDepth(clamp(pixel + int2(1, 0), 0, maximumPixel)),
                                          LoadCurrentDepth(clamp(pixel - int2(0, 1), 0, maximumPixel)),
                                          LoadCurrentDepth(clamp(pixel + int2(0, 1), 0, maximumPixel)));
            result.EdgeNormal = UnpackHalf2(CachedEdgeNormal[slot]);
            return CompleteNeighborhood(result);
        }
    }
#endif
    return GatherNeighborhood(pixel, depth, directionalSupport);
}

// 前フレームの再構築輝度（Rec.709）と比べ、ジッターでは説明できない輝度変化を 0..1 で返す。
// ジッターは入力画像と再構築位置を同じだけずらすので、再構築値は同じ場所を指し、
// 揺れるのは再構築誤差（highFrequency で上限を見積もる）だけになる。
// 静止時は滑らかなアニメーションのわずかな変化も検出でき、ゆっくり流れる模様のゴーストを防げる。
float MeasureShadingChange(float currentLuma, float previousLuma, float highFrequency, float lumaRange,
                           float motionPixels)
{
    // 移動中は前フレームの輝度をバイリニアで再投影するので、その補間誤差も許容する。
    const float tolerance = .35 * highFrequency + .5 * lumaRange * saturate(motionPixels * 2) + .004 +
                            .025 * max(currentLuma, previousLuma);
    return saturate((abs(currentLuma - previousLuma) - tolerance) / (tolerance + .01));
}

// ジッターで細部を取り逃す画素は、輝度の変化方向が反転を繰り返す（DetailHistory.y の不安定度）。
// これはサンプリング不足であってアニメーションではないので、色変化の検出から外す。
float JitterAliasingEvidence(float previousInstability)
{
    float instability = abs(previousInstability);
    if (instability > 1)
    {
        instability -= 1; // 1 を超える値は細い形状の保持の印。小数部分が不安定度。
    }
    return saturate((instability - .15) / .5);
}

// 履歴色のアルファには、静止平面の高速経路が 2 つの 4 ビットカウンターを保存する（0x9F はマテリアル用）。
// 残りの 160..255 を、アニメーションを検出したことの記憶（減衰する 0..1）に使う。
// シーン色が R8G8B8A8_UNORM の場合も表現できるよう、負の値は使わない。
static const uint kAnimationStateBase = 160u;
static const float kAnimationStateRange = 95.0;

uint DecodeHistoryState(float alpha)
{
    return (uint)round(saturate(alpha) * 255);
}

float DecodeAnimationMemory(uint historyState)
{
    return historyState >= kAnimationStateBase ? float(historyState - kAnimationStateBase) / kAnimationStateRange : 0;
}

float UpdateAnimationMemory(uint historyState, float shadingChange)
{
    // 0.9 倍だけでは丸めで 163 や 164 が同じ値に戻る。過去の記憶だけを最低 1 段階減らす。
    const float previous = DecodeAnimationMemory(historyState);
    const float decayed = min(previous * .9, previous - 1.0 / kAnimationStateRange);
    return max(shadingChange, decayed);
}

float EncodeAnimationMemory(float animation)
{
    if (animation < .02)
    {
        return 0;
    }
    return float(kAnimationStateBase + (uint)round(saturate(animation) * kAnimationStateRange)) / 255.0;
}

#if TSR_NEURAL_ASSIST
#include "TsrNeuralAssist.hlsli"
#endif

float4 Resolve(float2 uv, out float outputDepth, out float2 outputDetail, out float outputHistoryState)
{
    outputHistoryState = 0;
    float2 source = uv + Jitter.xy;
    int2 pixel = clamp(int2(source * Extent.xy), 0, int2(Extent.xy) - 1);
    // 静止面の高速蓄積経路では空間再構築色を使わないため、最初は 1 タップのバイリニアだけを読み、
    // 5 タップ Catmull-Rom 再構築は本当に必要な分岐まで遅延する。
    float4 bilinearCurrent = Color.SampleLevel(LinearClamp, source, 0);
    float currentLuma = dot(bilinearCurrent.rgb, float3(.2126, .7152, .0722));
    float depth = LoadCurrentDepth(pixel);
    outputDepth = depth;
    outputDetail = float2(currentLuma, 0);
    // 画素の中心を囲む 2x2 を見る。拡大時にアニメーション面の輪郭へ履歴がにじむのを防ぐ。
    [branch] if (Reconstruction.z > .5)
    {
        const bool4 animated = GBufferBaseColor.GatherAlpha(LinearClamp, source) == 0.0f;
        if (any(animated))
        {
            outputHistoryState = float(kCurrentFrameMaterialState) / 255.0f;
            // At a material boundary, use a positive reconstruction kernel so the
            // current geometry coverage blends without Catmull-Rom ringing.
            if (!all(animated))
            {
                return bilinearCurrent;
            }
            return Reconstruct(source);
        }
    }
    if (Parameters.x < .5)
    {
        return Reconstruct(source);
    }

    bool subpixelAA = Parameters.z > .5;
    bool directionalSupport = UseDirectionalSupport();
    Neighborhood neighborhood = LoadNeighborhood(pixel, depth, directionalSupport);
    int2 velocityPixel = neighborhood.VelocityPixel;
    float nearest = neighborhood.Nearest;
    float3 minimumColor = neighborhood.MinimumColor;
    float3 maximumColor = neighborhood.MaximumColor;
    float3 mean = neighborhood.Mean;
    float3 sigma = neighborhood.Sigma;
    float3 centerColor = neighborhood.CenterColor;
    float4 cardinalLuma = neighborhood.CardinalLuma;
    float4 cardinalDepth = neighborhood.CardinalDepth;
    float centerLumaY = ToY(centerColor).x;
    float highFrequency = max(abs(2 * centerLumaY - cardinalLuma.x - cardinalLuma.y),
                              abs(2 * centerLumaY - cardinalLuma.z - cardinalLuma.w));

    // 速度には投影ジッターを含め、履歴はジッターなしで保存する。
    float2 motion = Velocity.Load(int3(velocityPixel, 0)).zw;
    float separation = max(2e-7, abs(depth) * .02);
    bool differentSurfaceMotion = false;
    [branch] if (Parameters.z > .5 && nearest > depth + separation)
    {
        float2 surfaceMotion = Velocity.Load(int3(pixel, 0)).zw;
        float2 motionDifference = (surfaceMotion - motion) * Extent.zw;
        // Dilation protects subpixel coverage, but a moving foreground object
        // must not drag the history of the background surface behind it.
        if (all(isfinite(surfaceMotion)) && (!all(isfinite(motion)) || dot(motionDifference, motionDifference) > 1))
        {
            motion = surfaceMotion;
            differentSurfaceMotion = true;
        }
    }
    float2 oldUv = uv - motion + Jitter.xy - Jitter.zw;
    if (!all(isfinite(motion)) || any(oldUv <= 0) || any(oldUv >= 1))
    {
        return Reconstruct(source);
    }
    float motionPixels = length((motion - Jitter.xy + Jitter.zw) * Extent.zw);
    float reactive = 0;
    [branch] if (Parameters.y > .5)
    {
        reactive = 1 - saturate(Revealage.Load(int3(pixel, 0)));
        // Protect pixels exposed between jittered samples of moving transparent hair.
        if (motionPixels > .25 && reactive < .5 && maximumColor.x - minimumColor.x > .02)
        {
            const int2 lastPixel = int2(Extent.xy) - 1;
            const int2 left = clamp(int2(pixel) - int2(1, 0), int2(0, 0), lastPixel);
            const int2 right = clamp(int2(pixel) + int2(1, 0), int2(0, 0), lastPixel);
            const int2 up = clamp(int2(pixel) - int2(0, 1), int2(0, 0), lastPixel);
            const int2 down = clamp(int2(pixel) + int2(0, 1), int2(0, 0), lastPixel);
            const float adjacentRevealage = min(min(Revealage.Load(int3(left, 0)), Revealage.Load(int3(right, 0))),
                                                min(Revealage.Load(int3(up, 0)), Revealage.Load(int3(down, 0))));
            reactive = max(reactive, (1 - saturate(adjacentRevealage)) * .5 * saturate(motionPixels));
        }
    }
    int2 historyPixel = clamp(int2(oldUv * Extent.zw), 0, int2(Extent.zw) - 1);
    const float4 historyTexel = History.Load(int3(historyPixel, 0));
    if (IsCurrentFrameMaterial(historyTexel.a))
    {
        return Reconstruct(source);
    }
    // アニメーションするマテリアルは、深度も速度も静止した面と同じに見える。
    // 前フレームの再構築輝度との差で実際の色変化を検出し、履歴を長く保つ経路（静止平面の高速経路、
    // 細部の保護、広げたクリップ、細い形状の保持）から外す。外さないとクリップされない履歴が残りゴーストになる。
    float2 historyPosition = oldUv * Extent.zw - .5;
    bool alignedHistory = all(abs(historyPosition - round(historyPosition)) < .001);
    float2 previousDetail = 0;
    uint previousHistoryState = 0;
    float shadingChange = 0;
    float animation = 0;
    if (subpixelAA)
    {
        previousDetail = alignedHistory ? DetailHistory.Load(int3(historyPixel, 0))
                                        : DetailHistory.SampleLevel(LinearClamp, oldUv, 0);
        previousHistoryState = DecodeHistoryState(historyTexel.a);
        // YCoCg の範囲から Rec.709 輝度の幅の上限を求める（L = Y + .0702 Co + .2152 Cg）。
        const float3 rawRange = neighborhood.RawMaximumColor - neighborhood.RawMinimumColor;
        const float lumaRange = dot(rawRange, float3(1, .0702, .2152));
        shadingChange = MeasureShadingChange(currentLuma, previousDetail.x, highFrequency, lumaRange, motionPixels);
        if (Parameters.w > .5)
        {
            shadingChange *= 1 - JitterAliasingEvidence(previousDetail.y);
        }
        // 一度検出した面はしばらく記憶し、変化が小さいフレームでも長い蓄積へ戻さない。
        animation = UpdateAnimationMemory(previousHistoryState, shadingChange);
        reactive = max(reactive, shadingChange * .5);
    }
    bool thinDepthRidge =
        depth > 0.0f && ((cardinalDepth.x < depth - separation && cardinalDepth.y < depth - separation) ||
                         (cardinalDepth.z < depth - separation && cardinalDepth.w < depth - separation));
    bool canRetainThinGeometry = Reconstruction.y > .5 && Parameters.w > .5 &&
                                 motionPixels < .25 && reactive == 0 && animation < .05 && !differentSurfaceMotion;
    bool observedThinGeometry = canRetainThinGeometry && thinDepthRidge;
    // 色の履歴を再利用できない、新しく現れたサンプルでも初期値を与える。
    if (observedThinGeometry)
    {
        outputDetail.y = 1.8;
    }
    float footprintTolerance = 0;
    if (Reconstruction.x > .5 && depth > 0)
    {
        // NDC depth is affine on a continuous projected plane. Evaluate it at
        // the output sample's position so jitter does not move the stored surface.
        float2 curvature = abs(cardinalDepth.xz + cardinalDepth.yw - 2 * depth);
        float2 gradient = .5 * (cardinalDepth.yw - cardinalDepth.xz);
        // The clamped cardinal footprint duplicates the center at the viewport
        // boundary. Use two inward samples so jitter cannot disable the plane fit.
        int2 lastPixel = int2(Extent.xy) - 1;
        [unroll] for (int axis = 0; axis < 2; ++axis)
        {
            if (lastPixel[axis] >= 2 && (pixel[axis] == 0 || pixel[axis] == lastPixel[axis]))
            {
                int2 step = 0;
                step[axis] = pixel[axis] == 0 ? 1 : -1;
                float first = LoadCurrentDepth(pixel + step);
                float second = Depth.Load(int3(pixel + 2 * step, 0));
                curvature[axis] = second > 0 ? abs(depth + second - 2 * first) : depth;
                gradient[axis] = step[axis] * (first - depth);
            }
        }
        float planarityTolerance = max(2e-7, depth * .0005);
        bool planar = all(curvature < planarityTolerance) && all(cardinalDepth > 0);
        if (planar && all(abs(gradient) < depth * .1))
        {
            // 端の表示画素はジッターで入力範囲の外を指し、最寄りの画素中心までの距離が
            // 0.5 を超える。平面を確認した後は、端で打ち切らず表示画素の位置まで補正する。
            float2 offset = source * Extent.xy - (float2(pixel) + .5);
            outputDepth = saturate(depth + dot(gradient, offset));
            footprintTolerance = abs(gradient.x) + abs(gradient.y) + planarityTolerance;
        }
    }
#if TSR_STATIC_DEPTH_PROJECTION
    float expected = outputDepth;
#else
    float expected = 0;
    float4 world = mul(float4(source * float2(2, -2) + float2(-1, 1), outputDepth, 1), InvCurrent);
    if (depth > 0 && world.w <= 0)
    {
        return Reconstruct(source);
    }
    // 背景は w = 0 の方向のまま再投影し、カメラ移動による視差を与えない。
    float4 previous = mul(world, Previous);
    if (previous.w <= 0 || !all(isfinite(previous.zw)))
    {
        return Reconstruct(source);
    }
    if (depth > 0)
    {
        expected = previous.z / previous.w;
        if (expected <= 0 || expected > 1 || !isfinite(expected))
        {
            return Reconstruct(source);
        }
    }
#endif
    float oldDepth = HistoryDepth.Load(int3(historyPixel, 0));
    // 細線が手前に残り得る画素だけ、補間前の保持フラグを読む。
    [branch] if (canRetainThinGeometry && oldDepth > depth + separation && nearest <= oldDepth + separation)
    {
        const float thinMarker = DetailHistory.Load(int3(historyPixel, 0)).y;
        // [-1,1] を超える値は、過去に観測した深度の稜線を示す。
        // 観測がないたびに小数部分の信頼度を減衰させ、速度が同じまま
        // 実際の細い物体が消えた場合に、保持期間を制限する。
        float confidence = max(abs(thinMarker) - 1, 0);
        if (confidence > .1)
        {
            float4 retained = History.SampleLevel(LinearClamp, oldUv, 0);
            if (all(isfinite(retained)))
            {
                outputDepth = oldDepth;
                float smallestScale = min(Extent.x / Extent.z, Extent.y / Extent.w);
                float confidenceDecay = lerp(.72, .6, saturate((smallestScale - .15) / .05));
                outputDetail.y = sign(thinMarker) * (1 + confidence * confidenceDecay);
                return float4(lerp(Reconstruct(source).rgb, retained.rgb, .8), bilinearCurrent.a);
            }
        }
    }
    // 新しく観測したサブピクセルの稜線は、最大の明るさで再開せず、
    // 以前の背景の上へ被覆を蓄積する必要がある。
    const bool acceptRidge = observedThinGeometry && oldDepth < depth - separation;
    bool depthMatches;
    if (subpixelAA)
    {
        // 同じ速度の未確定な画素だけ、中心の不一致を四隅の深度で再判定する。
        depthMatches = HistoryDepthMatches(oldUv, oldDepth, expected, footprintTolerance,
                                           !differentSurfaceMotion, acceptRidge);
    }
    else
    {
        float filteredDepth = HistoryDepth.SampleLevel(LinearClamp, oldUv, 0);
        depthMatches = acceptRidge || DepthMatches(filteredDepth, expected, HistoryDepthTolerance(expected));
    }
    if (!depthMatches)
    {
        return Reconstruct(source);
    }
    float4 history = ReconstructHistory(oldUv, historyTexel, alignedHistory);
    if (!all(isfinite(history)))
    {
        return Reconstruct(source);
    }
    float detailProtection = 0;
    float detailLock = 0;
    if (subpixelAA && Parameters.w > .5)
    {
        // 符号付きの不安定度に最後の変化方向を保持する。符号反転の反復は
        // サンプリング不足の細部を示し、一方向に続く変化はロックを減衰させる。
        if (abs(previousDetail.y) > 1)
        {
            previousDetail.y = sign(previousDetail.y) * (abs(previousDetail.y) - 1);
        }
        float change = currentLuma - previousDetail.x;
        float relativeChange = abs(change) / max(max(currentLuma, previousDetail.x), .05);
        float instability = abs(previousDetail.y) * .93;
        float direction = sign(previousDetail.y);
        if (relativeChange > .05)
        {
            float centerLuma = ToY(centerColor).x;
            float horizontalRidge = (centerLuma - cardinalLuma.x) * (centerLuma - cardinalLuma.y);
            float verticalRidge = (centerLuma - cardinalLuma.z) * (centerLuma - cardinalLuma.w);
            // 局所コントラストを使い、影の中の細線にも明るい細線と同じロックを与える。
            // 下限値により、ほぼ平坦な領域の量子化誤差を増幅しない。
            float contrast = max(maximumColor.x - minimumColor.x, .01);
            float thinFeature = saturate(max(horizontalRidge, verticalRidge) / (contrast * contrast));
            bool reverses = change * previousDetail.y < 0 && abs(previousDetail.y) > .05;
            instability =
                reverses ? min(abs(previousDetail.y) + .45, 1) : max(.2 * thinFeature, abs(previousDetail.y) * .85);
            direction = sign(change);
        }
        float stabilityEligibility = saturate(1 - motionPixels) * (1 - reactive);
        outputDetail.y = direction * instability * stabilityEligibility;
        if (observedThinGeometry)
        {
            outputDetail.y = (direction == 0 ? 1 : direction) * 1.8;
        }
        // 近傍が平坦な色へ変わるとき、消えかけた細線を保護する。
        // 十分にサンプリングされた輪郭では、元の鮮明な解決を維持する。
        float flatNeighborhood = saturate(1 - sigma.x * 8);
        // 振動するアニメーション（ノイズの明滅など）も符号反転を繰り返すため、細線と区別して保護しない。
        detailLock = saturate((instability - .15) / .5) * stabilityEligibility * (1 - animation);
        detailProtection = detailLock * flatNeighborhood;
    }
    // 深度で同じ面と確認できた静止画素では、分散で狭めた箱ではなく 3x3 の最小・最大を少し広げて使う。
    // 低解像度の 3x3 はジッターごとに別の細部を拾うため、狭い箱へ毎フレーム異なるクリップを掛けると、
    // 蓄積した表示解像度の細部が削られ、ぼやけとちらつきになる。大きな変化は引き続き箱で制限する。
    float staticClip = subpixelAA && !differentSurfaceMotion
                           ? saturate(1 - motionPixels * 2) * (1 - reactive) * (1 - animation)
                           : 0;
    [branch] if (staticClip > 0)
    {
        float3 rawRange = neighborhood.RawMaximumColor - neighborhood.RawMinimumColor;
        minimumColor = lerp(minimumColor, neighborhood.RawMinimumColor - .2 * rawRange, staticClip);
        maximumColor = lerp(maximumColor, neighborhood.RawMaximumColor + .2 * rawRange, staticClip);
    }
    // ジッター付きの輪郭と蓄積した被覆が異なること自体は正常。
    // 現在の近傍色の範囲外だけを、説明できない変化と見なす。
    bool stablePlane = subpixelAA && Parameters.w > .5 && footprintTolerance > 0 && motionPixels < .25 &&
                       reactive == 0 && sigma.x < max(abs(mean.x), .05) * .15;
    if (stablePlane)
    {
        // 平坦な近傍には空間的な分散がほとんどない。その幅 0 の範囲へクリップすると、
        // 弱い GI ノイズが蓄積されず、そのまま出力されてしまう。
        // 検証済みの静止平面では、小さな絶対・相対許容差を認める。
        // 大きな照明変化は、引き続き現在フレームの範囲で制限する。
        float3 noiseAllowance = float3(.001, .002, .002) + .003 * abs(mean);
        minimumColor -= noiseAllowance;
        maximumColor += noiseAllowance;
    }
    bool planarDepthMatches = subpixelAA && footprintTolerance > 0 &&
                              DepthMatches(oldDepth, expected, max(2e-7, expected * .01));
    [branch] if (UseStaticAccumulation() && planarDepthMatches && !differentSurfaceMotion &&
                 !thinDepthRidge && motionPixels < .01 && reactive == 0 && animation < .05)
    {
        // Read the two 4-bit counters at the matched pixel. The display output retains its own alpha.
        // アニメーションの記憶（kAnimationStateBase 以上）はカウンターではないので 0 として扱う。
        uint historyState = previousHistoryState < kCurrentFrameMaterialState ? previousHistoryState : 0u;
        // この経路は近傍でクリップしない。テクスチャのある面で履歴が現在の生の 3x3 の範囲から
        // 外れていれば、ジッターでは説明できない色変化なので通常のクリップ経路へ回す。
        // 平坦な面では、ジッターで取り逃した細部を quietFrames の上限まで保持する従来の動作を残す。
        float3 fastHistoryY = ToY(history.rgb);
        float3 rawRange = neighborhood.RawMaximumColor - neighborhood.RawMinimumColor;
        // 余裕を広めに取り、ジッターで一時的に 3x3 から外れた細部は保持する。大きな色変化だけを拒否する。
        float3 explainedMargin = .35 * rawRange + .005 + .03 * abs(mean.x);
        bool historyExplained = stablePlane ||
                                (all(fastHistoryY >= neighborhood.RawMinimumColor - explainedMargin) &&
                                 all(fastHistoryY <= neighborhood.RawMaximumColor + explainedMargin));
        if (!historyExplained)
        {
            // 次のフレーム以降もしばらく高速経路へ戻らないようにし、毎フレームの再収束によるブロック状の模様を防ぐ。
            animation = max(animation, .5);
            // このフレームも、広げたクリップと細部の保護を使わず分散ボックスでクリップする。
            // （拒否は平坦でない面に限るので、stablePlane のノイズ許容は加わっていない。）
            minimumColor = neighborhood.MinimumColor;
            maximumColor = neighborhood.MaximumColor;
            staticClip = 0;
            detailProtection = 0;
        }
        else if (!stablePlane || historyState != 0)
        {
            uint quietFrames = stablePlane ? historyState & 15u : 0u;
            // A jitter phase can miss thin texture detail for several frames.
            // A sustained uniform neighborhood is evidence that it has actually disappeared.
            if (quietFrames >= 10)
            {
                return Reconstruct(source);
            }
            uint observations = historyState >> 4;
            float2 sampleOffset = ((float2(pixel) + .5) / Extent.xy - source) * Extent.zw;
            float confidence = exp2(-4.2 * dot(sampleOffset, sampleOffset));
            // 遠いサンプルも距離に応じて混ぜるが、収束を進めるのは約 0.64 出力画素以内の観測だけ。
            // 初期の単一位相による上書きを抑え、近い観測が揃ったら更新量をさらに落とす。
            float convergence = saturate((float(observations) - 5) / 4.0);
            float update = lerp(.40, .05, convergence) * confidence;
            observations = min(observations + (confidence > .30 ? 1u : 0u), 9u);
            outputHistoryState = ((observations << 4) | (quietFrames + 1u)) / 255.0;
            return float4(lerp(history.rgb, centerColor, update), bilinearCurrent.a);
        }
    }
    float3 historyY = ToY(history.rgb);
    float3 clippedHistory = lerp(clamp(historyY, minimumColor, maximumColor), historyY, detailProtection);
    float neighborhoodReaction = saturate(abs(historyY.x - clippedHistory.x) / max(abs(clippedHistory.x), .05));
    // 静止画素の小さなクリップはエイリアスによる差なので、クリップ済みの履歴を使い続ける。
    // 反応させると、ぼやけた空間補間（Catmull-Rom）が毎フレーム混ざってしまう。
    neighborhoodReaction = lerp(neighborhoodReaction, saturate((neighborhoodReaction - .05) * 1.5), staticClip);
    float historyLuma = dot(history.rgb, float3(.2126, .7152, .0722));
    float legacyReaction = saturate(abs(currentLuma - historyLuma) / max(max(currentLuma, historyLuma), .05));
    reactive = max(reactive, subpixelAA ? neighborhoodReaction : legacyReaction);
    float motionDecay = .25;
    if (planarDepthMatches)
    {
        // A reprojected continuous surface can accumulate real samples even during a camera pan.
        motionDecay = .125;
    }
    float stillness = subpixelAA ? exp2(-motionPixels * motionDecay) * (1 - reactive) : 0;
    // Low-resolution samples can be several output pixels apart. Accumulate each
    // sample chiefly at its original location instead of integrating prefiltered edges.
    // 移動したピクセルと除外したピクセルでは、空間再構築を維持する。
    float2 sampleDistance = ((float2(pixel) + .5) / Extent.xy - source) * Extent.zw;
    float sampleDistanceSq = dot(sampleDistance, sampleDistance);
    float normalization = 1;
    if (directionalSupport && !thinDepthRidge)
    {
        // Share more samples along a strong edge while keeping its normal width.
        // Normalize the kernel so the wider tangent does not increase overall history response.
        float2 edgeTangent = float2(-neighborhood.EdgeNormal.y, neighborhood.EdgeNormal.x);
        float tangentDistance = dot(sampleDistance, edgeTangent);
        const float stretch = .2;
        sampleDistanceSq = max(0, sampleDistanceSq - stretch * tangentDistance * tangentDistance);
        normalization = sqrt(1 - stretch * dot(edgeTangent, edgeTangent));
    }
    // 蓄積カーネルの幅（出力ピクセル単位）。exp2(-.5 d^2) は σ≈1.2 px で、表示解像度の細部まで平均してぼやける。
    // 2.2 倍程度までは σ≈0.6 px まで絞り、各サンプルを本来の位置へ鋭く積む。サンプルが疎になる
    // 極端な低解像度（20% 以下）では穴が出ないよう、従来の幅へ戻す。
    float upscale = max(Extent.z / Extent.x, Extent.w / Extent.y);
    float kernelSharpness = lerp(2.0, .5, saturate((upscale - 2.5) / 2.5));
    float sampleConfidence = exp2(-kernelSharpness * sampleDistanceSq) * normalization;
    // 狭いカーネルで減る平均の重みを、上限を少し上げて補い、収束の速さを保つ。
    float currentWeight = lerp(.08, .0001 + .16 * sampleConfidence, stillness);
    if (stablePlane)
    {
        currentWeight *= .5;
    }
    currentWeight *= lerp(1, .25, detailLock);
    // 静止時の狭いカーネルでは、サンプルから離れた出力画素の現在フレームの重みがほぼ 0 になり、
    // 色が変わり続ける面ではクリップ範囲の端に履歴が残ってゴーストになる。
    // アニメーションを検出した面は重みの下限を上げ、履歴の追従を数フレームに抑える。
    // 現在フレーム側も最寄りの入力画素ではなく空間再構築を使い、ブロック状の模様を出さない。
    currentWeight = max(currentWeight, .3 * animation);
    float historyLimit = (1 - reactive) * exp2(-motionPixels * .04);
    float weight = (1 - currentWeight) * historyLimit;
    const float centerBlend = stillness * (1 - animation);
    // 静止画素では centerBlend がほぼ 1.0 になり、5 タップ Catmull-Rom の寄与は 0.01 未満になる。
    // 実際に空間再構築色を使う画素だけ Reconstruct(source) を実行してテクスチャ参照を大幅に削減する。
    float4 current = bilinearCurrent;
    [branch] if (centerBlend < .98f)
    {
        current = Reconstruct(source);
    }
    float3 temporalSample = lerp(current.rgb, centerColor, centerBlend);
#if TSR_NEURAL_ASSIST
    // Keep depth rejection, thin-geometry retention and the static fast path
    // authoritative. Reuse the spatial reconstruction for AA on candidate edges.
    [branch] if (subpixelAA && upscale > 1.15 && !thinDepthRidge &&
                 !differentSurfaceMotion && reactive < .35 && animation < .25 && motionPixels < 4 &&
                 highFrequency > .03 && !stablePlane)
    {
        float lumaScale = max(max(currentLuma, historyLuma), .05);
        float4 features = saturate(float4(highFrequency, sampleConfidence,
                                          4 * abs(historyLuma - currentLuma) / lumaScale,
                                          JitterAliasingEvidence(previousDetail.y)));
        float motionFeature = saturate(motionPixels * .25);
        float2 prediction = PredictTsrBlend(features, motionFeature);
        float confidence = (1 - reactive) * (1 - animation);
#if TSR_NEURAL_CAPTURE
        g_NeuralCapture[0] = features;
        g_NeuralCapture[1] = float4(motionFeature, confidence, sampleConfidence, weight);
        g_NeuralCapture[2] = float4(temporalSample, historyLimit);
        g_NeuralCapture[3] = float4(current.rgb, 1);
        g_NeuralCapture[4] = float4(FromY(clippedHistory), 0);
#endif
        weight = clamp(weight + .14 * (prediction.x - .5) * confidence, 0, historyLimit);
        temporalSample = lerp(temporalSample, current.rgb,
                              .30 * prediction.y * (1 - sampleConfidence) * confidence);
    }
#endif
    outputHistoryState = EncodeAnimationMemory(animation);
    return float4(max(lerp(temporalSample, FromY(clippedHistory), weight), 0), current.a);
}

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID, uint3 group : SV_GroupID, uint lane : SV_GroupIndex)
{
#if TSR_USE_SHARED_TILE
    PrepareCurrentTile(group.xy, lane);
    // 定数バッファだけで決まる一様な条件なので、バリアを含む呼び出しを分岐内に置いてよい。
    if (UseNeighborhoodCache())
    {
        PrepareNeighborhoodCache(group.xy, lane);
    }
#endif
    if (any(id.xy >= uint2(Extent.zw)))
    {
        return;
    }
    float depth;
    float2 detail;
    float historyState;
#if TSR_NEURAL_CAPTURE
    [unroll] for (uint cleared = 0; cleared < TSR_NEURAL_CAPTURE_STRIDE; ++cleared)
    {
        g_NeuralCapture[cleared] = 0;
    }
#endif
    float4 color = Resolve((id.xy + .5) / Extent.zw, depth, detail, historyState);
#if TSR_NEURAL_CAPTURE
    // 補助を通らなかった画素は w = 0 のレコードになる。
    uint captureBase = (id.y * uint(Extent.z) + id.x) * TSR_NEURAL_CAPTURE_STRIDE;
    [unroll] for (uint record = 0; record < TSR_NEURAL_CAPTURE_STRIDE; ++record)
    {
        NeuralCapture[captureBase + record] = g_NeuralCapture[record];
    }
#endif
    Output[id.xy] = float4(color.rgb, historyState);
#ifdef TSR_WRITE_DISPLAY
    DisplayOutput[id.xy] = color;
#endif
    OutputDepth[id.xy] = depth;
    OutputDetail[id.xy] = detail;
}

