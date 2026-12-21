// Previous defensive filter, evaluated for every source sample (including engine-owned mips).
float3 SampleSource0(float2 uv)
{
    return BloomFiniteHdr(Source0.SampleLevel(LinearClamp, uv, 0).rgb);
}

float3 SampleSource1(float2 uv)
{
    return BloomFiniteHdr(Source1.SampleLevel(LinearClamp, uv, 0).rgb);
}

// 4 値の平均（逐次加算でオーバーフローしない）
float3 Average4(float3 a, float3 b, float3 c, float3 d)
{
    const float quarter = 0.25f;
    return a * quarter + b * quarter + c * quarter + d * quarter;
}

[numthreads(8, 8, 1)] void BloomDownsample(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= DestinationSize))
    {
        return;
    }
    float2 uv = (id.xy + 0.5f) / DestinationSize;
    float2 t = 1.0f / SourceSize;
    float3 a = SampleSource0(uv + t * float2(-2, -2));
    float3 b = SampleSource0(uv + t * float2(0, -2));
    float3 c = SampleSource0(uv + t * float2(2, -2));
    float3 d = SampleSource0(uv + t * float2(-2, 0));
    float3 e = SampleSource0(uv);
    float3 f = SampleSource0(uv + t * float2(2, 0));
    float3 g = SampleSource0(uv + t * float2(-2, 2));
    float3 h = SampleSource0(uv + t * float2(0, 2));
    float3 i = SampleSource0(uv + t * float2(2, 2));
    float3 j = SampleSource0(uv + t * float2(-1, -1));
    float3 k = SampleSource0(uv + t * float2(1, -1));
    float3 l = SampleSource0(uv + t * float2(-1, 1));
    float3 m = SampleSource0(uv + t * float2(1, 1));
    float3 result;
    if (FirstLevel != 0)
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
    Destination[id.xy] = float4(BloomFiniteHdr(max(result, 0.0f)), 1.0f);
}

[numthreads(8, 8, 1)] void BloomUpsample(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= DestinationSize))
    {
        return;
    }
    float2 uv = (id.xy + 0.5f) / DestinationSize;
    float2 t = 1.0f / SourceSize; // 下位の粗いレベルのサイズ
    // 3x3 テント（重み 4/16, 2/16, 1/16）。重みを先に掛けて加算する。
    const float centerWeight = 0.25f, edgeWeight = 0.125f, cornerWeight = 0.0625f;
    float3 tent = SampleSource1(uv) * centerWeight;
    tent += SampleSource1(uv + t * float2(-1, 0)) * edgeWeight + SampleSource1(uv + t * float2(1, 0)) * edgeWeight +
            SampleSource1(uv + t * float2(0, -1)) * edgeWeight + SampleSource1(uv + t * float2(0, 1)) * edgeWeight;
    tent += SampleSource1(uv + t * float2(-1, -1)) * cornerWeight +
            SampleSource1(uv + t * float2(1, -1)) * cornerWeight +
            SampleSource1(uv + t * float2(-1, 1)) * cornerWeight + SampleSource1(uv + t * float2(1, 1)) * cornerWeight;
    const float3 current = SampleSource0(uv);
    // A normalized mip is a weighted average, never a sum stored into FP16.
    // Older executables pass zero here; keep their legacy scaling bounded.
    const float3 result = Normalization > 0.0f ? lerp(current, tent, Normalization) : current + tent * Radius;
    Destination[id.xy] = float4(BloomFiniteHdr(result), 1.0f);
}
