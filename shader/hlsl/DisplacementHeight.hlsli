#ifndef DISPLACEMENT_HEIGHT_HLSLI
#define DISPLACEMENT_HEIGHT_HLSLI

// ディスプレイスメントの高さマップのサンプル（頂点の変位 CS とピクセルの細部法線で共通）。
// 頂点とピクセルで式が違うと、ピクセル法線が形とずれて「描き込んだ模様」に見えるので、必ずこの関数を使う。
//
// worldContinuous：チャンク Plane 用。高さマップを六角格子のストキャスティック・タイリングで
// 非周期にサンプルする（格子点ごとに乱数でずらした断片を分散保存ブレンド）。格子点は UV だけで決まるため
// 隣接タイルの境界でも同じ値になる。

// 高さマップの型。VG のメッシュシェーダーは Texture2D<float> の配列を使うので、読み込む側で差し替える
#ifndef DISPLACEMENT_HEIGHT_TEXTURE
#define DISPLACEMENT_HEIGHT_TEXTURE Texture2D
#endif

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

float2 DisplacementHexJitter(int2 cell)
{
    const uint h = DisplacementHexHash(cell);
    // [-0.2, 0.2]。セル半径（約 0.29）と合わせても 0.5 ± 0.49 に収まり、テクスチャの折り返しを跨がない
    return (float2(h & 0xffffu, h >> 16) / 65535.0f - 0.5f) * 0.4f;
}

// 高さマップ全体の平均（最小ミップ）。六角ブレンドの分散保存に使う。1 回だけ求めて使い回す
float DisplacementHeightMean(DISPLACEMENT_HEIGHT_TEXTURE heightMap, SamplerState heightSampler)
{
    uint width, height, mips;
    heightMap.GetDimensions(0, width, height, mips);
    return heightMap.SampleLevel(heightSampler, float2(0.5f, 0.5f), (float)max(mips, 1u) - 1.0f).r;
}

// Catmull-Rom 双三次サンプル（バイリニア 9 回）。テクセルより拡大したとき、バイリニアだと高さが区分線形になり
// 勾配が 1 テクセルごとに折れて「ブロック状」の陰影になる。Catmull-Rom は各テクセルの値を通り（頂点の変位と
// テクセル中心で一致）、1 階微分まで連続なので、拡大しても滑らかな勾配になる。lod のミップで行う
float SampleHeightCatmullRom(DISPLACEMENT_HEIGHT_TEXTURE heightMap, SamplerState heightSampler, float2 uv, float lod)
{
    uint width, height, mips;
    heightMap.GetDimensions((uint)lod, width, height, mips);
    const float2 size = float2(max(width, 1u), max(height, 1u));
    const float2 position = uv * size;
    const float2 center = floor(position - 0.5f) + 0.5f;
    const float2 f = position - center;
    const float2 w0 = f * (-0.5f + f * (1.0f - 0.5f * f));
    const float2 w1 = 1.0f + f * f * (-2.5f + 1.5f * f);
    const float2 w2 = f * (0.5f + f * (2.0f - 1.5f * f));
    const float2 w3 = f * f * (-0.5f + 0.5f * f);
    const float2 w12 = w1 + w2;
    const float2 t0 = (center - 1.0f) / size;
    const float2 t3 = (center + 2.0f) / size;
    const float2 t12 = (center + w2 / max(w12, 1e-6f)) / size;
    float result = 0.0f;
    result += heightMap.SampleLevel(heightSampler, float2(t0.x, t0.y), lod).r * w0.x * w0.y;
    result += heightMap.SampleLevel(heightSampler, float2(t12.x, t0.y), lod).r * w12.x * w0.y;
    result += heightMap.SampleLevel(heightSampler, float2(t3.x, t0.y), lod).r * w3.x * w0.y;
    result += heightMap.SampleLevel(heightSampler, float2(t0.x, t12.y), lod).r * w0.x * w12.y;
    result += heightMap.SampleLevel(heightSampler, float2(t12.x, t12.y), lod).r * w12.x * w12.y;
    result += heightMap.SampleLevel(heightSampler, float2(t3.x, t12.y), lod).r * w3.x * w12.y;
    result += heightMap.SampleLevel(heightSampler, float2(t0.x, t3.y), lod).r * w0.x * w3.y;
    result += heightMap.SampleLevel(heightSampler, float2(t12.x, t3.y), lod).r * w12.x * w3.y;
    result += heightMap.SampleLevel(heightSampler, float2(t3.x, t3.y), lod).r * w3.x * w3.y;
    return result;
}

float HeightTap(DISPLACEMENT_HEIGHT_TEXTURE heightMap, SamplerState heightSampler, float2 uv, float lod, bool cubic)
{
    return cubic ? SampleHeightCatmullRom(heightMap, heightSampler, uv, lod)
                 : heightMap.SampleLevel(heightSampler, uv, lod).r;
}

float SampleDisplacementHeight(DISPLACEMENT_HEIGHT_TEXTURE heightMap, SamplerState heightSampler, float2 uv, float lod,
                               bool worldContinuous, float mean, bool cubic)
{
    if (!worldContinuous)
    {
        return HeightTap(heightMap, heightSampler, uv, lod, cubic);
    }
    static const float kHexScale = 3.46410162f; // 2√3：1 UV あたり約 3.5 セル
    const float2 p = uv * kHexScale;
    const float2 skewed = float2(p.x - 0.57735027f * p.y, 1.15470054f * p.y);
    const int2 base = int2(floor(skewed));
    float3 t = float3(frac(skewed), 0);
    t.z = 1.0f - t.x - t.y;
    float3 w;
    int2 v1, v2, v3;
    if (t.z > 0)
    {
        w = float3(t.z, t.y, t.x);
        v1 = base;
        v2 = base + int2(0, 1);
        v3 = base + int2(1, 0);
    }
    else
    {
        w = float3(-t.z, 1.0f - t.y, 1.0f - t.x);
        v1 = base + int2(1, 1);
        v2 = base + int2(1, 0);
        v3 = base + int2(0, 1);
    }
    // ---- ぼやけの原因と対策 ----
    // 三角格子の重心座標 w は、格子点の真上以外ではほぼ常に 2〜3 個が 0 より大きい。
    // 以前はこの w のまま 3 つの断片を平均していたため、地表のほとんどで「位置の違う尾根 / 谷」が重なって
    // 打ち消し合い、稜線が丸くなっていた（分散の補正は振幅を戻すだけで、形の鋭さは戻らない）。
    // w を高い指数で強調してから正規化すると、各セルの大部分は 1 つの断片だけになり（= チャンクなしと同じ
    // 1 回のサンプル）、混ざるのはセル境界の細い帯だけになる。重みは連続なので継ぎ目はできない。
    static const float kBlendSharpness = 12.0f; // 大きいほど混ざる帯が細い（8〜16）
    float3 sharp = pow(max(w, 1e-6f), kBlendSharpness);
    sharp /= max(sharp.x + sharp.y + sharp.z, 1e-20f);
    // ---- 最適化：重みがほぼ 0 の断片は読まない ----
    // 鋭くした重みは、セルの大部分で 1 つの断片だけがほぼ 1 になる（他の 2 つは 1e-4 以下）。
    // 閾値を引いて 0 で切り、正規化し直す。重みは連続のまま（閾値を下回るところで 0 に滑らかに達する）なので
    // 継ぎ目は出ない（中央差分の勾配もとがらない）。結果の差は閾値の大きさ（高さの 1/4096 程度）以下。
    // 3 回（Catmull-Rom では 27 回）のサンプルが平均 1.5 回ほどになる。頂点の変位・VG・ピクセルで共通の式
    static const float kTapThreshold = 1.0f / 4096.0f;
    sharp = max(sharp - kTapThreshold, 0.0f);
    sharp /= max(sharp.x + sharp.y + sharp.z, 1e-20f);
    float h1 = mean, h2 = mean, h3 = mean;
    [branch] if (sharp.x > 0.0f)
    {
        const float2 c1 = float2(v1.x + 0.5f * v1.y, 0.8660254f * v1.y) / kHexScale;
        h1 = HeightTap(heightMap, heightSampler, 0.5f + (uv - c1) + DisplacementHexJitter(v1), lod, cubic);
    }
    [branch] if (sharp.y > 0.0f)
    {
        const float2 c2 = float2(v2.x + 0.5f * v2.y, 0.8660254f * v2.y) / kHexScale;
        h2 = HeightTap(heightMap, heightSampler, 0.5f + (uv - c2) + DisplacementHexJitter(v2), lod, cubic);
    }
    [branch] if (sharp.z > 0.0f)
    {
        const float2 c3 = float2(v3.x + 0.5f * v3.y, 0.8660254f * v3.y) / kHexScale;
        h3 = HeightTap(heightMap, heightSampler, 0.5f + (uv - c3) + DisplacementHexJitter(v3), lod, cubic);
    }
    const float blended = dot(sharp, float3(h1, h2, h3));
    // 帯の中だけ、平均で弱まった起伏の振幅を戻す（帯の外では norm = 1 で何もしない）。
    // 上限で切ると山頂が平らになるので saturate しない（高さはテクスチャの範囲外に少し出てもよい）
    const float norm = sqrt(max(dot(sharp, sharp), 1e-4f));
    return mean + (blended - mean) / norm;
}

// 頂点の変位 CS など、従来の呼び出し（バイリニア）
float SampleDisplacementHeight(DISPLACEMENT_HEIGHT_TEXTURE heightMap, SamplerState heightSampler, float2 uv, float lod,
                               bool worldContinuous, float mean)
{
    return SampleDisplacementHeight(heightMap, heightSampler, uv, lod, worldContinuous, mean, false);
}

// UV 方向の高さの勾配（中央差分）。lod のミップで、そのミップのテクセル間隔で微分する。
// cubic = true：Catmull-Rom（テクセルより拡大するピクセル用）
float2 DisplacementHeightGradient(DISPLACEMENT_HEIGHT_TEXTURE heightMap, SamplerState heightSampler, float2 uv, float2 delta, float lod,
                                  bool worldContinuous, float mean, bool cubic)
{
    const float hu0 = SampleDisplacementHeight(heightMap, heightSampler, uv - float2(delta.x, 0), lod, worldContinuous, mean, cubic);
    const float hu1 = SampleDisplacementHeight(heightMap, heightSampler, uv + float2(delta.x, 0), lod, worldContinuous, mean, cubic);
    const float hv0 = SampleDisplacementHeight(heightMap, heightSampler, uv - float2(0, delta.y), lod, worldContinuous, mean, cubic);
    const float hv1 = SampleDisplacementHeight(heightMap, heightSampler, uv + float2(0, delta.y), lod, worldContinuous, mean, cubic);
    return float2(hu1 - hu0, hv1 - hv0) / (2.0f * delta);
}

float2 DisplacementHeightGradient(DISPLACEMENT_HEIGHT_TEXTURE heightMap, SamplerState heightSampler, float2 uv, float2 delta, float lod,
                                  bool worldContinuous, float mean)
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
    const float k0 = a, k1 = b - a, k2 = c - a, k4 = a - b - c + d;
    return float3(k0 + k1 * u.x + k2 * u.y + k4 * u.x * u.y,
                  du * float2(k1 + k4 * u.y, k2 + k4 * u.x));
}

// p = uv * (テクセル数 / 2)（最初のオクターブの波長 = 2 テクセル）。3 オクターブ
float2 DisplacementDetailGradient(float2 uv, float2 textureSize)
{
    float2 p = uv * (0.5f * min(textureSize.x, textureSize.y));
    float2 accumulated = 0.0f;
    float2 gradient = 0.0f;
    float amplitude = 1.0f;
    [unroll] for (uint octave = 0; octave < 3; ++octave)
    {
        const float3 n = DisplacementValueNoised(p);
        accumulated += n.yz;
        gradient += amplitude * n.yz / (1.0f + dot(accumulated, accumulated));
        p = p * 2.0f + float2(17.3f, 9.1f);
        amplitude *= 0.5f;
    }
    return gradient;
}

#endif

