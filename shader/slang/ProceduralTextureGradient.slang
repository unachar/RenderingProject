// ProceduralTexture::Scalar の値と uv 勾配を、Slang の自動微分で求める HLSL を生成する。
// 生成物：shader/hlsl/ProceduralTextureGradient.generated.hlsli（tools/generate_procedural_gradient.ps1 が作る）。
// DXC でコンパイルする既存シェーダーは生成物を #include して使う。このファイルを直接 DXC に渡さないこと。
//
// 中心差分の法線は Scalar（フラクタルノイズ一式）を 4 回評価していた。
// 一般経路では、前進モードで u・v の方向微分をそれぞれ 1 回の評価で求める。
// Perlin / Value の単一オクターブと FBm は、逆モードで同じ格子の u・v 偏微分をまとめて求める。
//
// 中心差分 (f(u+e) - f(u-e)) / 2e は「画素幅で平均した傾き」なので、ただの微分とは次の点で違う。勾配版もこれに揃える。
//  1. 細かい振動はなまる（周波数 k の成分は sinc(2πke) 倍）。
//     → ノイズのオクターブごと（NoiseBandLimitDerivative）と sin / cos で、導関数だけに同じ減衰を掛ける。
//  2. 折れ目（abs, min, max, saturate, clamp, smoothstep の端など）と急な段差は、画素幅に広がる。
//     → それらの関数の導関数を「入力を線形とみなしたときの、画素幅の割線」に置き換える（NoiseSecant*）。
//        割線は区分線形の関数では厳密で、滑らかな部分では普通の微分と一致する。値は元の関数のまま。
//  値が飛ぶ（不連続な）パターンは割線でも再現できないので、呼び出し側（ProceduralTexture::UseAutodiffSlope）が
//  中心差分を使う。

#define PROCEDURAL_TEXTURE_GRADIENT_GENERATOR 1
#define NOISE_DIFFERENTIABLE [ForwardDifferentiable]
#define NOISE_LATTICE_DIFFERENTIABLE [Differentiable]
#define NOISE_SMOOTH_DIFFERENTIABLE [ForwardDerivative(NoiseSecantSmoothForward)]
#define NOISE_NO_DIFF no_diff
#define NOISE_NO_DIFF_VALUE(expression) no_diff(expression)
#define NOISE_DIFF_MAX_ITERS(count) [MaxIters(count)]
#define NOISE_DIFF_UNROLL [ForceUnroll]
#define NOISE_BAND_LIMIT_DERIVATIVE(value, cycles) NoiseBandLimitDerivative(value, cycles)
#define NOISE_CREASE_MIN(a, b) NoiseSecantMin(a, b)
#define NOISE_CREASE_MAX(a, b) NoiseSecantMax(a, b)
#define NOISE_SATURATE_RANGE(x, mayClip) NoiseSaturateRange(x, mayClip)

static const float NoiseBandLimitPi = 3.14159265358979323846;
// オクターブの基底ノイズの代表周波数（格子 1 セルあたりの周期数）。帯域制限の sinc の引数に掛ける。
static const float NoiseBandLimitCyclesPerCell = 0.75f;

// いま微分している軸の、uv の半ステップ（中心差分の e）。ProceduralTextureValueGradient が軸ごとに設定する。
// 0 のときは割線ではなく普通の微分になる。
static float NoiseSecantHalfStep = 0.0f;

float NoiseBandLimitAttenuation(float cycles)
{
    const float t = 2.0f * NoiseBandLimitPi * NoiseBandLimitCyclesPerCell * cycles;
    return t < 1e-3f ? 1.0f : (t < NoiseBandLimitPi ? sin(t) / t : 0.0f);
}

// 値は value のまま、導関数だけを sinc(2π * cycles) 倍にする（cycles = 半ステップあたりの周期数）。
// 中心差分の減衰 sin(t) / t は t > π で負になる（＝エイリアス）ので、そこから先は 0 にする。
[ForwardDifferentiable]
float NoiseBandLimitDerivative(float value, no_diff float cycles)
{
    const float attenuation = no_diff(NoiseBandLimitAttenuation(cycles));
    const float constant = detach(value);
    return constant + (value - constant) * attenuation;
}

// ---- 割線の導関数（入力 x(u) を画素内で線形とみなし、[u - e, u + e] で平均した傾き） ----

// 窓 [x - halfRange, x + halfRange] のうち edge より下にある割合。halfRange = 0 なら、点 x での判定。
float NoiseSecantFractionBelow(float x, float halfRange, float edge)
{
    if (halfRange > 0.0f)
    {
        return saturate((edge - (x - halfRange)) / (2.0f * halfRange));
    }
    return x < edge ? 1.0f : (x > edge ? 0.0f : 0.5f);
}

// 画素幅での入力の振れ幅（片側）。導関数は uv あたりなので、半ステップ e を掛ける。
float NoiseSecantHalfRange(float derivative)
{
    return abs(derivative) * NoiseSecantHalfStep;
}

// sin(s) / s。中心差分が正弦波に掛ける減衰そのもの。
float NoiseSecantSinc(float s)
{
    return abs(s) < 1e-4f ? 1.0f : sin(s) / s;
}

DifferentialPair<float> NoiseSecantAbsForward(DifferentialPair<float> x)
{
    const float halfRange = NoiseSecantHalfRange(x.d);
    const float slope = halfRange > 0.0f ? clamp(x.p / halfRange, -1.0f, 1.0f) : sign(x.p);
    return diffPair(abs(x.p), slope * x.d);
}
[ForwardDerivative(NoiseSecantAbsForward)]
float NoiseSecantAbs(float x) { return abs(x); }

DifferentialPair<float> NoiseSecantSaturateForward(DifferentialPair<float> x)
{
    const float halfRange = NoiseSecantHalfRange(x.d);
    const float inside = NoiseSecantFractionBelow(x.p, halfRange, 1.0f) - NoiseSecantFractionBelow(x.p, halfRange, 0.0f);
    return diffPair(saturate(x.p), inside * x.d);
}
[ForwardDerivative(NoiseSecantSaturateForward)]
float NoiseSecantSaturate(float x) { return saturate(x); }

// 作りから [0, 1] に収まる値の saturate（mayClip = false）は、内側では普通の微分。切れうるときは割線。
DifferentialPair<float> NoiseSaturateRangeForward(DifferentialPair<float> x, bool mayClip)
{
    if (mayClip)
    {
        return NoiseSecantSaturateForward(x);
    }
    const bool inside = x.p > 0.0f && x.p < 1.0f;
    return diffPair(saturate(x.p), inside ? x.d : 0.0f);
}
[ForwardDerivative(NoiseSaturateRangeForward)]
float NoiseSaturateRange(float x, bool mayClip) { return saturate(x); }

DifferentialPair<float> NoiseSecantClampForward(DifferentialPair<float> x, DifferentialPair<float> low,
                                                DifferentialPair<float> high)
{
    const float halfRange = NoiseSecantHalfRange(x.d);
    const float below = NoiseSecantFractionBelow(x.p, halfRange, low.p);
    const float above = 1.0f - NoiseSecantFractionBelow(x.p, halfRange, high.p);
    const float inside = max(1.0f - below - above, 0.0f);
    return diffPair(clamp(x.p, low.p, high.p), inside * x.d + below * low.d + above * high.d);
}
[ForwardDerivative(NoiseSecantClampForward)]
float NoiseSecantClamp(float x, float low, float high) { return clamp(x, low, high); }

// min(a, b) = b + min(a - b, 0)。差 a - b の振れ幅で、a を選ぶ割合を決める。
DifferentialPair<float> NoiseSecantMinForward(DifferentialPair<float> a, DifferentialPair<float> b)
{
    const float difference = a.p - b.p;
    const float chooseA = NoiseSecantFractionBelow(difference, NoiseSecantHalfRange(a.d - b.d), 0.0f);
    return diffPair(min(a.p, b.p), chooseA * a.d + (1.0f - chooseA) * b.d);
}
[ForwardDerivative(NoiseSecantMinForward)]
float NoiseSecantMin(float a, float b) { return min(a, b); }

DifferentialPair<float> NoiseSecantMaxForward(DifferentialPair<float> a, DifferentialPair<float> b)
{
    const float difference = a.p - b.p;
    const float chooseA = 1.0f - NoiseSecantFractionBelow(difference, NoiseSecantHalfRange(a.d - b.d), 0.0f);
    return diffPair(max(a.p, b.p), chooseA * a.d + (1.0f - chooseA) * b.d);
}
[ForwardDerivative(NoiseSecantMaxForward)]
float NoiseSecantMax(float a, float b) { return max(a, b); }

// 平方根・累乗は端点（0）で傾きが発散する。振れ幅が値に比べて大きいときだけ割線を使う（小さいと桁落ちする）。
DifferentialPair<float> NoiseSecantSqrtForward(DifferentialPair<float> x)
{
    const float value = sqrt(x.p);
    const float step = x.d * NoiseSecantHalfStep;
    float derivative = x.p > 0.0f ? 0.5f * x.d / value : 0.0f;
    if (abs(step) > 1e-3f * abs(x.p))
    {
        derivative = (sqrt(max(x.p + step, 0.0f)) - sqrt(max(x.p - step, 0.0f))) / (2.0f * NoiseSecantHalfStep);
    }
    return diffPair(value, derivative);
}
[ForwardDerivative(NoiseSecantSqrtForward)]
float NoiseSecantSqrt(float x) { return sqrt(x); }

DifferentialPair<float> NoiseSecantPowForward(DifferentialPair<float> x, DifferentialPair<float> y)
{
    const float value = pow(x.p, y.p);
    const float step = x.d * NoiseSecantHalfStep;
    float derivative = x.p > 0.0f ? y.p * pow(x.p, y.p - 1.0f) * x.d : 0.0f;
    if (abs(step) > 1e-3f * abs(x.p))
    {
        derivative = (pow(max(x.p + step, 0.0f), y.p) - pow(max(x.p - step, 0.0f), y.p)) / (2.0f * NoiseSecantHalfStep);
    }
    if (x.p > 0.0f)
    {
        derivative += value * log(x.p) * y.d;
    }
    return diffPair(value, derivative);
}
[ForwardDerivative(NoiseSecantPowForward)]
float NoiseSecantPow(float x, float y) { return pow(x, y); }

// 線形な入力の正弦波を画素幅で平均した傾きは、普通の微分の sinc(振れ幅) 倍。
DifferentialPair<float> NoiseSecantSinForward(DifferentialPair<float> x)
{
    return diffPair(sin(x.p), cos(x.p) * x.d * NoiseSecantSinc(x.d * NoiseSecantHalfStep));
}
[ForwardDerivative(NoiseSecantSinForward)]
float NoiseSecantSin(float x) { return sin(x); }

DifferentialPair<float> NoiseSecantCosForward(DifferentialPair<float> x)
{
    return diffPair(cos(x.p), -sin(x.p) * x.d * NoiseSecantSinc(x.d * NoiseSecantHalfStep));
}
[ForwardDerivative(NoiseSecantCosForward)]
float NoiseSecantCos(float x) { return cos(x); }

// TextureNoise::Smooth（saturate した 3 次の smoothstep）の導関数。値の端（0 / 1 に張り付く所）でも、
// 画素幅の窓が遷移帯にかかっていれば傾きを返す。幅 b - a の微分は普通の微分で扱う。
float NoiseSmoothValue(float a, float b, float value)
{
    const float t = saturate((value - a) / max(b - a, 1e-6f));
    return t * t * (3.0f - 2.0f * t);
}
DifferentialPair<float> NoiseSecantSmoothForward(DifferentialPair<float> a, DifferentialPair<float> b,
                                                 DifferentialPair<float> value)
{
    const float width = max(b.p - a.p, 1e-6f);
    const float linear = (value.p - a.p) / width;
    const float t = saturate(linear);
    const float slopeT = 6.0f * t * (1.0f - t); // d smoothstep / dt
    const bool insideBand = linear > 0.0f && linear < 1.0f;
    // 区間の端 a, b が動く分（ほぼ定数なので普通の微分）
    float derivative = insideBand ? slopeT * (-a.d - linear * (b.d - a.d)) / width : 0.0f;
    const float step = value.d * NoiseSecantHalfStep;
    if (abs(step) > 1e-3f * width)
    {
        derivative += (NoiseSmoothValue(a.p, b.p, value.p + step) - NoiseSmoothValue(a.p, b.p, value.p - step)) /
                      (2.0f * NoiseSecantHalfStep);
    }
    else
    {
        derivative += insideBand ? slopeT * value.d / width : 0.0f;
    }
    return diffPair(NoiseSmoothValue(a.p, b.p, value.p), derivative);
}

// ベクトル版は成分ごと。整数版は導関数が無いので組み込み関数そのもの。
[ForwardDifferentiable] float2 NoiseSecantAbs(float2 x) { return float2(NoiseSecantAbs(x.x), NoiseSecantAbs(x.y)); }
[ForwardDifferentiable] float3 NoiseSecantAbs(float3 x) { return float3(NoiseSecantAbs(x.x), NoiseSecantAbs(x.y), NoiseSecantAbs(x.z)); }
[ForwardDifferentiable] float2 NoiseSecantSaturate(float2 x) { return float2(NoiseSecantSaturate(x.x), NoiseSecantSaturate(x.y)); }
[ForwardDifferentiable] float3 NoiseSecantSaturate(float3 x)
{
    return float3(NoiseSecantSaturate(x.x), NoiseSecantSaturate(x.y), NoiseSecantSaturate(x.z));
}
[ForwardDifferentiable] float2 NoiseSecantSqrt(float2 x) { return float2(NoiseSecantSqrt(x.x), NoiseSecantSqrt(x.y)); }
[ForwardDifferentiable] float2 NoiseSecantMin(float2 a, float2 b) { return float2(NoiseSecantMin(a.x, b.x), NoiseSecantMin(a.y, b.y)); }
[ForwardDifferentiable] float3 NoiseSecantMin(float3 a, float3 b)
{
    return float3(NoiseSecantMin(a.x, b.x), NoiseSecantMin(a.y, b.y), NoiseSecantMin(a.z, b.z));
}
[ForwardDifferentiable] float2 NoiseSecantMax(float2 a, float2 b) { return float2(NoiseSecantMax(a.x, b.x), NoiseSecantMax(a.y, b.y)); }
[ForwardDifferentiable] float3 NoiseSecantMax(float3 a, float3 b)
{
    return float3(NoiseSecantMax(a.x, b.x), NoiseSecantMax(a.y, b.y), NoiseSecantMax(a.z, b.z));
}
[ForwardDifferentiable] float2 NoiseSecantClamp(float2 x, float2 low, float2 high)
{
    return float2(NoiseSecantClamp(x.x, low.x, high.x), NoiseSecantClamp(x.y, low.y, high.y));
}
[ForwardDifferentiable] float3 NoiseSecantClamp(float3 x, float3 low, float3 high)
{
    return float3(NoiseSecantClamp(x.x, low.x, high.x), NoiseSecantClamp(x.y, low.y, high.y),
                  NoiseSecantClamp(x.z, low.z, high.z));
}
int NoiseSecantAbs(int x) { return abs(x); }
int NoiseSecantMin(int a, int b) { return min(a, b); }
uint NoiseSecantMin(uint a, uint b) { return min(a, b); }
int NoiseSecantMax(int a, int b) { return max(a, b); }
uint NoiseSecantMax(uint a, uint b) { return max(a, b); }
int NoiseSecantClamp(int x, int low, int high) { return clamp(x, low, high); }
int2 NoiseSecantClamp(int2 x, int2 low, int2 high) { return clamp(x, low, high); }

// ここから取り込むノイズのコードでは、組み込み関数を割線版に置き換える（このファイルの中だけ）。
#define abs(x) NoiseSecantAbs(x)
#define saturate(x) NoiseSecantSaturate(x)
#define clamp(x, low, high) NoiseSecantClamp(x, low, high)
#define min(a, b) NoiseSecantMin(a, b)
#define max(a, b) NoiseSecantMax(a, b)
#define sqrt(x) NoiseSecantSqrt(x)
#define pow(x, y) NoiseSecantPow(x, y)
#define sin(x) NoiseSecantSin(x)
#define cos(x) NoiseSecantCos(x)
#include "../hlsl/ProceduralTexture.hlsli"
#undef abs
#undef saturate
#undef clamp
#undef min
#undef max
#undef sqrt
#undef pow
#undef sin
#undef cos

// At z = 0, the lattice fade selects the lower plane. Hash those four corners
// once and share them between the primal value and the reverse-mode derivative.
[BackwardDifferentiable]
float LatticeNoiseXY(uint basis, float2 position, uint4 hashes)
{
    float4 corners;
    [ForceUnroll]
    for (int index = 0; index < 4; ++index)
    {
        float2 offset = float2(index & 1, (index >> 1) & 1);
        corners[index] = TextureNoise::LatticeCorner(basis, hashes[index], float3(position - offset, 0));
    }
    return TextureNoise::LatticeBilinear(corners, TextureNoise::LatticeFade(float3(position, 0)).xy);
}

float2 LatticeSecantClip(float value, float2 derivative, float2 footprint, float low, float high)
{
    float2 halfRange = abs(derivative) * footprint;
    float2 slope;
    [ForceUnroll]
    for (int axis = 0; axis < 2; ++axis)
    {
        float belowHigh = NoiseSecantFractionBelow(value, halfRange[axis], high);
        float belowLow = NoiseSecantFractionBelow(value, halfRange[axis], low);
        slope[axis] = (belowHigh - belowLow) * derivative[axis];
    }
    return slope;
}

float3 LatticeTextureValueGradient(ProceduralTexture::Parameters params, float2 uv, float2 footprint)
{
    bool tileable = params.Tileable != 0;
    bool singleOctave = params.Fractal == TextureNoise::FractalNone;
    float frequency = max(params.Frequency, 0.001f);
    float lacunarity = tileable ? max(1.0f, floor(params.Lacunarity + 0.5f)) : params.Lacunarity;
    int octaveCount = singleOctave ? 1 : clamp(params.Octaves, 1, 12);
    float amplitude = 1.0f;
    float normalization = 0.0f;
    float3 sum = 0.0f;
    [loop]
    for (int octave = 0; octave < octaveCount; ++octave)
    {
        int period = tileable ? max(1, (int)floor(frequency + 0.5f)) : 0;
        float scale = tileable ? (float)period : frequency;
        uint seed = TextureNoise::Hash(params.Seed + octave * int(NoiseHashConstants::SpectralWaveStride));
        float2 position = uv * scale;
        int2 cell = int2(floor(position));
        uint4 hashes;
        [ForceUnroll]
        for (int index = 0; index < 4; ++index)
        {
            int2 offset = int2(index & 1, (index >> 1) & 1);
            hashes[index] = TextureNoise::Hash3(TextureNoise::WrapCell(int3(cell + offset, 0), period), seed);
        }
        DifferentialPair<float2> latticePosition = diffPair(position - float2(cell));
        bwd_diff(LatticeNoiseXY)(params.BasisType, latticePosition, hashes, 1.0f);
        float value = LatticeNoiseXY(params.BasisType, latticePosition.p, hashes);
        float2 slope = latticePosition.d * scale;
        if (params.BasisType == TextureNoise::BasisPerlin)
        {
            value *= 0.95f;
            slope = LatticeSecantClip(value, slope * 0.95f, footprint, -1.0f, 1.0f);
            value = clamp(value, -1.0f, 1.0f);
        }
        slope *= float2(NoiseBandLimitAttenuation(scale * footprint.x),
                        NoiseBandLimitAttenuation(scale * footprint.y));
        sum += float3(value, slope) * amplitude;
        normalization += amplitude;
        amplitude *= params.Gain;
        frequency *= lacunarity;
    }
    if (singleOctave)
    {
        sum *= 0.5f;
    }
    else
    {
        sum = sum / max(normalization, 1e-5f) * 0.8f;
    }
    float noise = saturate(sum.x + 0.5f);
    float2 slope = LatticeSecantClip(sum.x + 0.5f, sum.yz, footprint, 0.0f, 1.0f);
    float value = (noise - 0.5f) * params.Contrast + 0.5f + params.Bias;
    slope *= params.Contrast;
    if (0.5f * abs(params.Contrast) + abs(params.Bias) > 0.5f)
    {
        slope = LatticeSecantClip(value, slope, footprint, 0.0f, 1.0f);
    }
    else if (value <= 0.0f || value >= 1.0f)
    {
        slope = 0.0f;
    }
    return float3(saturate(value), slope);
}

// x = 値、yz = (∂/∂u, ∂/∂v)。footprint は u・v それぞれの中心差分の半ステップ（平均する画素幅の半分）。
// 一般経路では 2 方向を 1 つのループで回し、ノイズの評価器を DXIL に 1 つだけ展開させる。
float3 ProceduralTextureValueGradient(ProceduralTexture::Parameters params, float2 uv, float2 footprint)
{
    [branch]
    if (params.Kind == ProceduralTexture::TextureFractalNoise &&
        (params.BasisType == TextureNoise::BasisPerlin || params.BasisType == TextureNoise::BasisValue) &&
        (params.Fractal == TextureNoise::FractalNone || params.Fractal == TextureNoise::FractalFBm))
    {
        return LatticeTextureValueGradient(params, uv, footprint);
    }
    float3 result = 0;
    [loop]
    for (int axis = 0; axis < 2; ++axis)
    {
        const float2 direction = axis == 0 ? float2(1, 0) : float2(0, 1);
        const float halfStep = axis == 0 ? footprint.x : footprint.y;
        NoiseSecantHalfStep = halfStep;
        const DifferentialPair<float> evaluated =
            fwd_diff(ProceduralTexture::Scalar)(params, diffPair(uv, direction), halfStep);
        result.x = evaluated.p;
        result[1 + axis] = evaluated.d;
    }
    return result;
}

// HLSL を出力させるためだけのエントリーポイント。生成スクリプトがこの関数とリソースを取り除く。
// 引数をスレッドごとのバッファ読み込みにして、Slang が関数の引数を定数バッファ参照へ特殊化しないようにする。
struct ProceduralTextureGradientQuery
{
    ProceduralTexture::Parameters Params;
    float4 UvFootprint;
};
StructuredBuffer<ProceduralTextureGradientQuery> ProceduralTextureGradientExportInput;
RWStructuredBuffer<float3> ProceduralTextureGradientExportOutput;

[shader("compute")]
[numthreads(64, 1, 1)]
void ProceduralTextureGradientExport(uint3 thread: SV_DispatchThreadID)
{
    const ProceduralTextureGradientQuery query = ProceduralTextureGradientExportInput[thread.x];
    var params = query.Params;
    params.Padding1 = thread.y; // 値として渡す（バッファ参照への特殊化を防ぐ）
    ProceduralTextureGradientExportOutput[thread.x] =
        ProceduralTextureValueGradient(params, query.UvFootprint.xy, query.UvFootprint.zw);
}
