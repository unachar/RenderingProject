#ifndef DISPLACEMENT_HEIGHT_HLSLI
#define DISPLACEMENT_HEIGHT_HLSLI

// ディスプレイスメントの高さマップのサンプル（頂点の変位 CS とピクセルの細部法線で共通）。
// 頂点とピクセルで式が違うと、ピクセル法線が形とずれて「描き込んだ模様」に見えるので、必ずこの関数を使う。
//
// worldContinuous：チャンク Plane 用。高さマップをドメインワープ付き六角ストキャスティック・タイリングで
// 非周期にサンプルする（セルごとにランダム回転・鏡像・スケール・全域平行移動を適用）。
// 格子点とワープは UV だけで決まるため、隣接タイルの境界でも同じ値になる。

// 高さマップの型。VG のメッシュシェーダーは Texture2D<float> の配列を使うので、読み込む側で差し替える
#ifndef DISPLACEMENT_HEIGHT_TEXTURE
#define DISPLACEMENT_HEIGHT_TEXTURE Texture2D
#endif

// 1 UV あたり √3 セル（従来の 2√3 より面積 4 倍のパッチ）
static const float kDisplacementHexScale = 1.73205081f;
// w^8 ブレンドで寄与が 2% 未満の断片を 0 へ落とす閾値
static const float kDisplacementTapThreshold = 0.02f;
// 単一セル領域が数学的に保証される生の重心重み下限（1 / (1 + (0.02 / 0.98)^(1/8)) ≈ 0.6193 に余裕を加算）
static const float kDisplacementSingleCellMinWeight = 0.63f;
// UV 移動に対する重心重み変化の上界（kHexScale * ||I + J_warp|| * (2/√3) ≈ 2.99 に余裕を加算）
static const float kDisplacementWeightLipschitz = 3.2f;

uint DisplacementHexHash(int2 cell)
{
    uint h = asuint(cell.x) * 0x8da6b343u ^ asuint(cell.y) * 0xd8163841u;
    h ^= h >> 16;
    h *= 0x7feb352du;
    h ^= h >> 15;
    h *= 0x846ca68bu;
    h ^= h >> 16;
    return h;
}

// 高さマップ全体の平均（最小ミップ）。ブレンドの分散保存に使う。1 回だけ求めて使い回す
float DisplacementHeightMean(DISPLACEMENT_HEIGHT_TEXTURE heightMap, SamplerState heightSampler)
{
    uint width, height, mips;
    heightMap.GetDimensions(0, width, height, mips);
    return heightMap.SampleLevel(heightSampler, float2(0.5f, 0.5f), (float)max(mips, 1u) - 1.0f).r;
}

// 高速 5 タップ Catmull-Rom 双三次サンプル（寄与が最大 1/256 の 4 隅を省いて正規化）。
// テクセル中心では正確に元の値を通り、1 階微分まで滑らか。mipSize を外から渡すことで GetDimensions の反復を避ける。
float SampleHeightCatmullRomSized(DISPLACEMENT_HEIGHT_TEXTURE heightMap, SamplerState heightSampler, float2 uv,
                                  float lod, float2 mipSize)
{
    const float2 invSize = 1.0f / mipSize;
    const float2 position = uv * mipSize;
    const float2 center = floor(position - 0.5f) + 0.5f;
    const float2 f = position - center;
    const float2 w0 = f * (-0.5f + f * (1.0f - 0.5f * f));
    const float2 w1 = 1.0f + f * f * (-2.5f + 1.5f * f);
    const float2 w2 = f * (0.5f + f * (2.0f - 1.5f * f));
    const float2 w3 = f * f * (-0.5f + 0.5f * f);
    const float2 w12 = w1 + w2;
    const float2 t0 = (center - 1.0f) * invSize;
    const float2 t3 = (center + 2.0f) * invSize;
    const float2 t12 = (center + w2 / max(w12, 1e-6f)) * invSize;

    const float weightTop = w12.x * w0.y;
    const float weightLeft = w0.x * w12.y;
    const float weightCenter = w12.x * w12.y;
    const float weightRight = w3.x * w12.y;
    const float weightBottom = w12.x * w3.y;
    const float weightSum = weightTop + weightLeft + weightCenter + weightRight + weightBottom;

    float result = 0.0f;
    result += heightMap.SampleLevel(heightSampler, float2(t12.x, t0.y), lod).r * weightTop;
    result += heightMap.SampleLevel(heightSampler, float2(t0.x, t12.y), lod).r * weightLeft;
    result += heightMap.SampleLevel(heightSampler, float2(t12.x, t12.y), lod).r * weightCenter;
    result += heightMap.SampleLevel(heightSampler, float2(t3.x, t12.y), lod).r * weightRight;
    result += heightMap.SampleLevel(heightSampler, float2(t12.x, t3.y), lod).r * weightBottom;
    return result / weightSum;
}

float SampleHeightCatmullRom(DISPLACEMENT_HEIGHT_TEXTURE heightMap, SamplerState heightSampler, float2 uv, float lod)
{
    uint width, height, mips;
    heightMap.GetDimensions((uint)lod, width, height, mips);
    const float2 mipSize = float2(max(width, 1u), max(height, 1u));
    return SampleHeightCatmullRomSized(heightMap, heightSampler, uv, lod, mipSize);
}

float HeightTapSized(DISPLACEMENT_HEIGHT_TEXTURE heightMap, SamplerState heightSampler, float2 uv, float lod,
                     bool cubic, float2 mipSize)
{
    if (cubic)
    {
        return SampleHeightCatmullRomSized(heightMap, heightSampler, uv, lod, mipSize);
    }
    return heightMap.SampleLevel(heightSampler, uv, lod).r;
}

struct DisplacementHexState
{
    int2 Cell1;
    int2 Cell2;
    int2 Cell3;
    float3 RawWeights;
    float3 SharpWeights;
};

// 2 組の非格子角（0°/60°/120° と非整合）サイン波で六角格子の直線境界を滑らかな曲線へ歪める。
// ハッシュを使わず 4 命令で評価でき、最大ヤコビアン < 0.50 のため折り返しが起きない。
DisplacementHexState DisplacementEvaluateHex(float2 uv)
{
    const float2 p = uv * kDisplacementHexScale;
    const float2 warp = float2(
        sin(p.x * 0.71f + p.y * 0.53f) * 0.24f + cos(p.x * 0.29f - p.y * 0.89f) * 0.16f,
        cos(p.x * 0.61f - p.y * 0.67f) * 0.24f + sin(p.x * 0.83f + p.y * 0.37f) * 0.16f);
    const float2 warpedP = p + warp;
    const float2 skewed = float2(warpedP.x - 0.57735027f * warpedP.y, 1.15470054f * warpedP.y);
    const int2 base = int2(floor(skewed));
    float3 t = float3(frac(skewed), 0.0f);
    t.z = 1.0f - t.x - t.y;

    DisplacementHexState state;
    if (t.z > 0.0f)
    {
        state.RawWeights = float3(t.z, t.y, t.x);
        state.Cell1 = base;
        state.Cell2 = base + int2(0, 1);
        state.Cell3 = base + int2(1, 0);
    }
    else
    {
        state.RawWeights = float3(-t.z, 1.0f - t.y, 1.0f - t.x);
        state.Cell1 = base + int2(1, 1);
        state.Cell2 = base + int2(1, 0);
        state.Cell3 = base + int2(0, 1);
    }

    // w^8 ブレンド：直線的なハニカム模様を避けつつ、単一セル領域を広く保ってタップ数を抑える。
    const float3 clampedW = max(state.RawWeights, 1e-6f);
    const float3 w2 = clampedW * clampedW;
    const float3 w4 = w2 * w2;
    float3 sharp = w4 * w4;
    sharp /= max(sharp.x + sharp.y + sharp.z, 1e-20f);
    sharp = max(sharp - kDisplacementTapThreshold, 0.0f);
    sharp /= max(sharp.x + sharp.y + sharp.z, 1e-20f);
    state.SharpWeights = sharp;
    return state;
}

// セル固有のアフィン UV 変換（ランダム回転・鏡像・スケール揺らぎ・全域平行移動）を 1 回のハッシュで構築する。
// ドメインワープは境界重みの計算だけに使い、サンプル座標自体は歪めないため尾根や斜面の形が崩れない。
void DisplacementCellBasis(float2 uv, int2 cell, out float2 sampleOrigin, out float2 basisU, out float2 basisV)
{
    const float2 cellCenter = float2(cell.x + 0.5f * cell.y, 0.8660254f * cell.y) / kDisplacementHexScale;
    const uint h = DisplacementHexHash(cell);

    const float angle = (float)(h & 0xffu) * (6.2831853f / 256.0f);
    float sinAngle;
    float cosAngle;
    sincos(angle, sinAngle, cosAngle);

    const float flipX = (h & 0x100u) != 0u ? -1.0f : 1.0f;
    const float scale = 0.90f + (float)((h >> 9) & 0x1fu) * (0.22f / 31.0f);
    const float2 offset = float2((h >> 14) & 0x1ffu, (h >> 23) & 0x1ffu) * (1.0f / 512.0f);

    basisU = float2(cosAngle, sinAngle) * (scale * flipX);
    basisV = float2(-sinAngle, cosAngle) * scale;
    const float2 local = uv - cellCenter;
    sampleOrigin = basisU * local.x + basisV * local.y + offset;
}

float2 DisplacementCellSampleUv(float2 uv, int2 cell)
{
    float2 sampleOrigin;
    float2 basisU;
    float2 basisV;
    DisplacementCellBasis(uv, cell, sampleOrigin, basisU, basisV);
    return sampleOrigin;
}

// uv から半径 marginUv 以内が確実に単一セルに収まるなら、そのセルのサンプル座標と基底を返す。
bool DisplacementTryGetSingleCellBasis(DisplacementHexState state, float2 uv, float marginUv,
                                       out float2 sampleOrigin, out float2 basisU, out float2 basisV)
{
    const float threshold = kDisplacementSingleCellMinWeight + kDisplacementWeightLipschitz * marginUv;
    const float maxWeight = max(state.RawWeights.x, max(state.RawWeights.y, state.RawWeights.z));
    if (maxWeight > threshold)
    {
        int2 dominantCell = state.Cell1;
        if (state.RawWeights.y >= state.RawWeights.x && state.RawWeights.y >= state.RawWeights.z)
        {
            dominantCell = state.Cell2;
        }
        else if (state.RawWeights.z >= state.RawWeights.x && state.RawWeights.z >= state.RawWeights.y)
        {
            dominantCell = state.Cell3;
        }
        DisplacementCellBasis(uv, dominantCell, sampleOrigin, basisU, basisV);
        return true;
    }
    sampleOrigin = float2(0.0f, 0.0f);
    basisU = float2(1.0f, 0.0f);
    basisV = float2(0.0f, 1.0f);
    return false;
}

float SampleDisplacementHeightFromState(DISPLACEMENT_HEIGHT_TEXTURE heightMap, SamplerState heightSampler, float2 uv,
                                        float lod, float mean, bool cubic, float2 mipSize, DisplacementHexState state)
{
    const float3 sharp = state.SharpWeights;
    float h1 = mean;
    float h2 = mean;
    float h3 = mean;
    [branch] if (sharp.x > 0.0f)
    {
        h1 = HeightTapSized(heightMap, heightSampler, DisplacementCellSampleUv(uv, state.Cell1), lod, cubic, mipSize);
    }
    [branch] if (sharp.y > 0.0f)
    {
        h2 = HeightTapSized(heightMap, heightSampler, DisplacementCellSampleUv(uv, state.Cell2), lod, cubic, mipSize);
    }
    [branch] if (sharp.z > 0.0f)
    {
        h3 = HeightTapSized(heightMap, heightSampler, DisplacementCellSampleUv(uv, state.Cell3), lod, cubic, mipSize);
    }
    const float blended = dot(sharp, float3(h1, h2, h3));
    // 三重交点での 1/norm 過増幅（ハニカム頂点の明暗スポット）を抑えるため、ゲインを上限付きで緩やかに適用する。
    const float invNorm = rsqrt(max(dot(sharp, sharp), 0.36f));
    const float dampedGain = lerp(1.0f, min(invNorm, 1.25f), 0.60f);
    return mean + (blended - mean) * dampedGain;
}

float SampleDisplacementHeightSized(DISPLACEMENT_HEIGHT_TEXTURE heightMap, SamplerState heightSampler, float2 uv,
                                    float lod, bool worldContinuous, float mean, bool cubic, float2 mipSize)
{
    if (!worldContinuous)
    {
        return HeightTapSized(heightMap, heightSampler, uv, lod, cubic, mipSize);
    }
    const DisplacementHexState state = DisplacementEvaluateHex(uv);
    return SampleDisplacementHeightFromState(heightMap, heightSampler, uv, lod, mean, cubic, mipSize, state);
}

float SampleDisplacementHeight(DISPLACEMENT_HEIGHT_TEXTURE heightMap, SamplerState heightSampler, float2 uv, float lod,
                               bool worldContinuous, float mean, bool cubic)
{
    float2 mipSize = float2(1.0f, 1.0f);
    if (cubic)
    {
        uint width, height, mips;
        heightMap.GetDimensions((uint)lod, width, height, mips);
        mipSize = float2(max(width, 1u), max(height, 1u));
    }
    return SampleDisplacementHeightSized(heightMap, heightSampler, uv, lod, worldContinuous, mean, cubic, mipSize);
}

// 頂点の変位 CS など、従来の呼び出し（バイリニア）
float SampleDisplacementHeight(DISPLACEMENT_HEIGHT_TEXTURE heightMap, SamplerState heightSampler, float2 uv, float lod,
                               bool worldContinuous, float mean)
{
    return SampleDisplacementHeightSized(heightMap, heightSampler, uv, lod, worldContinuous, mean, false,
                                         float2(1.0f, 1.0f));
}

// 隣接 4 点のサンプル値を取得し、単一セル内部ではセル計算とハッシュを 1 回にまとめる高速経路を使う。
void SampleDisplacementNeighborsSized(DISPLACEMENT_HEIGHT_TEXTURE heightMap, SamplerState heightSampler, float2 uv,
                                      float2 delta, float lod, bool worldContinuous, float mean, bool cubic,
                                      float2 mipSize, DisplacementHexState state, bool hasState,
                                      out float hu0, out float hu1, out float hv0, out float hv1)
{
    if (!worldContinuous)
    {
        hu0 = HeightTapSized(heightMap, heightSampler, uv - float2(delta.x, 0.0f), lod, cubic, mipSize);
        hu1 = HeightTapSized(heightMap, heightSampler, uv + float2(delta.x, 0.0f), lod, cubic, mipSize);
        hv0 = HeightTapSized(heightMap, heightSampler, uv - float2(0.0f, delta.y), lod, cubic, mipSize);
        hv1 = HeightTapSized(heightMap, heightSampler, uv + float2(0.0f, delta.y), lod, cubic, mipSize);
        return;
    }

    DisplacementHexState centerState = state;
    if (!hasState)
    {
        centerState = DisplacementEvaluateHex(uv);
    }
    float2 sampleOrigin;
    float2 basisU;
    float2 basisV;
    if (DisplacementTryGetSingleCellBasis(centerState, uv, max(delta.x, delta.y), sampleOrigin, basisU, basisV))
    {
        const float2 du = basisU * delta.x;
        const float2 dv = basisV * delta.y;
        hu0 = HeightTapSized(heightMap, heightSampler, sampleOrigin - du, lod, cubic, mipSize);
        hu1 = HeightTapSized(heightMap, heightSampler, sampleOrigin + du, lod, cubic, mipSize);
        hv0 = HeightTapSized(heightMap, heightSampler, sampleOrigin - dv, lod, cubic, mipSize);
        hv1 = HeightTapSized(heightMap, heightSampler, sampleOrigin + dv, lod, cubic, mipSize);
        return;
    }

    hu0 = SampleDisplacementHeightSized(heightMap, heightSampler, uv - float2(delta.x, 0.0f), lod, true, mean, cubic,
                                        mipSize);
    hu1 = SampleDisplacementHeightSized(heightMap, heightSampler, uv + float2(delta.x, 0.0f), lod, true, mean, cubic,
                                        mipSize);
    hv0 = SampleDisplacementHeightSized(heightMap, heightSampler, uv - float2(0.0f, delta.y), lod, true, mean, cubic,
                                        mipSize);
    hv1 = SampleDisplacementHeightSized(heightMap, heightSampler, uv + float2(0.0f, delta.y), lod, true, mean, cubic,
                                        mipSize);
}

float2 DisplacementHeightGradientSized(DISPLACEMENT_HEIGHT_TEXTURE heightMap, SamplerState heightSampler, float2 uv,
                                       float2 delta, float lod, bool worldContinuous, float mean, bool cubic,
                                       float2 mipSize)
{
    float hu0;
    float hu1;
    float hv0;
    float hv1;
    DisplacementHexState unusedState = (DisplacementHexState)0;
    SampleDisplacementNeighborsSized(heightMap, heightSampler, uv, delta, lod, worldContinuous, mean, cubic, mipSize,
                                     unusedState, false, hu0, hu1, hv0, hv1);
    return float2(hu1 - hu0, hv1 - hv0) / (2.0f * delta);
}

// UV 方向の高さの勾配（中央差分）。lod のミップで、そのミップのテクセル間隔で微分する。
// cubic = true：Catmull-Rom（テクセルより拡大するピクセル用）
float2 DisplacementHeightGradient(DISPLACEMENT_HEIGHT_TEXTURE heightMap, SamplerState heightSampler, float2 uv,
                                  float2 delta, float lod, bool worldContinuous, float mean, bool cubic)
{
    float2 mipSize = float2(1.0f, 1.0f);
    if (cubic)
    {
        uint width, height, mips;
        heightMap.GetDimensions((uint)lod, width, height, mips);
        mipSize = float2(max(width, 1u), max(height, 1u));
    }
    return DisplacementHeightGradientSized(heightMap, heightSampler, uv, delta, lod, worldContinuous, mean, cubic,
                                           mipSize);
}

float2 DisplacementHeightGradient(DISPLACEMENT_HEIGHT_TEXTURE heightMap, SamplerState heightSampler, float2 uv,
                                  float2 delta, float lod, bool worldContinuous, float mean)
{
    return DisplacementHeightGradient(heightMap, heightSampler, uv, delta, lod, worldContinuous, mean, false);
}

// ---- テクスチャ解像度を超える細部（Quilez の解析微分つき fBm）----
// 高さマップはテクセルより細かい情報を持たない。近づいて 1 テクセルが数ピクセルになると、勾配が滑らかでも
// 「のっぺり」して見えるので、勾配だけに微細な起伏を足す（頂点は動かさない = 影 / DXR と矛盾しない）。
// 値ノイズの微分は解析式で求まるので、差分（5 倍遅い）を使わない。各オクターブの勾配を、それまでに積んだ勾配で
// 割って減衰させると、斜面が急なところで細部が弱まり、浸食地形のような起伏になる。
// 戻り値は p 空間の勾配（おおよそ 1 のオーダー）。UV 勾配に直す係数は呼び出し側で掛ける
float3 DisplacementValueNoised(float2 p)
{
    const float2 i = floor(p);
    const float2 f = frac(p);
    const float2 u = f * f * f * (f * (f * 6.0f - 15.0f) + 10.0f);
    const float2 du = 30.0f * f * f * (f * (f - 2.0f) + 1.0f);
    const int2 cell = int2(i);
    const float a = (DisplacementHexHash(cell) & 0xffffffu) / 16777215.0f;
    const float b = (DisplacementHexHash(cell + int2(1, 0)) & 0xffffffu) / 16777215.0f;
    const float c = (DisplacementHexHash(cell + int2(0, 1)) & 0xffffffu) / 16777215.0f;
    const float d = (DisplacementHexHash(cell + int2(1, 1)) & 0xffffffu) / 16777215.0f;
    const float k0 = a;
    const float k1 = b - a;
    const float k2 = c - a;
    const float k4 = a - b - c + d;
    return float3(k0 + k1 * u.x + k2 * u.y + k4 * u.x * u.y,
                  du * float2(k1 + k4 * u.y, k2 + k4 * u.x));
}

// 帯域ごとのフェード（ナイキスト）：波長 wavelength（mip 0 のテクセル）の起伏は、1 ピクセルが波長の半分以下なら
// 解像できる。ピクセルの大きさ（mip 0 のテクセル数 = 2^rawLod）が wavelength / 2 → wavelength / 4 の 1 オクターブで 0 → 1。
// 解像できない帯域を足すと折り返し（ちらつき）になり、解像できる帯域を消すと細部が近くまで出ない
float DisplacementBandWeight(float rawLod, float wavelength)
{
    return saturate(log2(wavelength * 0.5f) - rawLod);
}

// p = uv * (テクセル数 / 2)（最初のオクターブの波長 = 2 テクセル）。3 オクターブ。
// rawLod：ピクセルの大きさ（mip 0 のテクセル数の log2）。オクターブごとに DisplacementBandWeight で帯域制限する
float2 DisplacementDetailGradient(float2 uv, float2 textureSize, float rawLod)
{
    float2 p = uv * (0.5f * min(textureSize.x, textureSize.y));
    float2 accumulated = 0.0f;
    float2 gradient = 0.0f;
    float amplitude = 1.0f;
    float wavelength = 2.0f;
    [unroll] for (uint octave = 0; octave < 3; ++octave)
    {
        const float weight = DisplacementBandWeight(rawLod, wavelength);
        const float3 n = DisplacementValueNoised(p);
        accumulated += weight * n.yz;
        gradient += (weight * amplitude) * n.yz / (1.0f + dot(accumulated, accumulated));
        p = p * 2.0f + float2(17.3f, 9.1f);
        amplitude *= 0.5f;
        wavelength *= 0.5f;
    }
    return gradient;
}

#endif
