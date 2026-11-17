#ifndef DISPLACEMENT_HEIGHT_HLSLI
#define DISPLACEMENT_HEIGHT_HLSLI

// ディスプレイスメントの高さマップのサンプル（頂点の変位 CS とピクセルの細部法線で共通）。
// 頂点とピクセルで式が違うと、ピクセル法線が形とずれて「描き込んだ模様」に見えるので、必ずこの関数を使う。
//
// worldContinuous：チャンク Plane 用。高さマップを六角格子のストキャスティック・タイリングで
// 非周期にサンプルする（格子点ごとに乱数でずらした断片を分散保存ブレンド）。格子点は UV だけで決まるため
// 隣接タイルの境界でも同じ値になる。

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
float DisplacementHeightMean(Texture2D heightMap, SamplerState heightSampler)
{
    uint width, height, mips;
    heightMap.GetDimensions(0, width, height, mips);
    return heightMap.SampleLevel(heightSampler, float2(0.5f, 0.5f), (float)max(mips, 1u) - 1.0f).r;
}

float SampleDisplacementHeight(Texture2D heightMap, SamplerState heightSampler, float2 uv, float lod,
                               bool worldContinuous, float mean)
{
    if (!worldContinuous)
    {
        return heightMap.SampleLevel(heightSampler, uv, lod).r;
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
    const float2 c1 = float2(v1.x + 0.5f * v1.y, 0.8660254f * v1.y) / kHexScale;
    const float2 c2 = float2(v2.x + 0.5f * v2.y, 0.8660254f * v2.y) / kHexScale;
    const float2 c3 = float2(v3.x + 0.5f * v3.y, 0.8660254f * v3.y) / kHexScale;
    const float h1 = heightMap.SampleLevel(heightSampler, 0.5f + (uv - c1) + DisplacementHexJitter(v1), lod).r;
    const float h2 = heightMap.SampleLevel(heightSampler, 0.5f + (uv - c2) + DisplacementHexJitter(v2), lod).r;
    const float h3 = heightMap.SampleLevel(heightSampler, 0.5f + (uv - c3) + DisplacementHexJitter(v3), lod).r;
    // ---- ぼやけの原因と対策 ----
    // 三角格子の重心座標 w は、格子点の真上以外ではほぼ常に 2〜3 個が 0 より大きい。
    // 以前はこの w のまま 3 つの断片を平均していたため、地表のほとんどで「位置の違う尾根 / 谷」が重なって
    // 打ち消し合い、稜線が丸くなっていた（分散の補正は振幅を戻すだけで、形の鋭さは戻らない）。
    // w を高い指数で強調してから正規化すると、各セルの大部分は 1 つの断片だけになり（= チャンクなしと同じ
    // 1 回のサンプル）、混ざるのはセル境界の細い帯だけになる。重みは連続なので継ぎ目はできない。
    static const float kBlendSharpness = 12.0f; // 大きいほど混ざる帯が細い（8〜16）
    float3 sharp = pow(max(w, 1e-6f), kBlendSharpness);
    sharp /= max(sharp.x + sharp.y + sharp.z, 1e-20f);
    const float blended = dot(sharp, float3(h1, h2, h3));
    // 帯の中だけ、平均で弱まった起伏の振幅を戻す（帯の外では norm = 1 で何もしない）。
    // 上限で切ると山頂が平らになるので saturate しない（高さはテクスチャの範囲外に少し出てもよい）
    const float norm = sqrt(max(dot(sharp, sharp), 1e-4f));
    return mean + (blended - mean) / norm;
}

// UV 方向の高さの勾配（中央差分）。lod のミップで、そのミップのテクセル間隔で微分する
float2 DisplacementHeightGradient(Texture2D heightMap, SamplerState heightSampler, float2 uv, float2 delta, float lod,
                                  bool worldContinuous, float mean)
{
    const float hu0 = SampleDisplacementHeight(heightMap, heightSampler, uv - float2(delta.x, 0), lod, worldContinuous, mean);
    const float hu1 = SampleDisplacementHeight(heightMap, heightSampler, uv + float2(delta.x, 0), lod, worldContinuous, mean);
    const float hv0 = SampleDisplacementHeight(heightMap, heightSampler, uv - float2(0, delta.y), lod, worldContinuous, mean);
    const float hv1 = SampleDisplacementHeight(heightMap, heightSampler, uv + float2(0, delta.y), lod, worldContinuous, mean);
    return float2(hu1 - hu0, hv1 - hv0) / (2.0f * delta);
}

#endif

