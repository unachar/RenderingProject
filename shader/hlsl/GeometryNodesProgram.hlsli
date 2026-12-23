// Geometry Nodes の命令列を GPU で実行する。CPU 版（source/geometrynodes/geoprogram.cpp）と同じ計算をすること。
#ifndef GEOMETRY_NODES_PROGRAM
#define GEOMETRY_NODES_PROGRAM
#include "GeometryNodesOps.hlsli"
#include "noise.hlsl"

struct GeoInstruction
{
    uint Op, Dst, A, B;
    uint C, Table, Lanes, Pad;
    float4 P0, P1, P2;
};

StructuredBuffer<GeoInstruction> GeoCode : register(t0);
StructuredBuffer<float4> GeoRamps : register(t1); // 表 1 つにつき GEO_LUT_SIZE 個
StructuredBuffer<float> GeoGrids : register(t2);  // 命令の P2.x が先頭
StructuredBuffer<float4> GeoInputs : register(t3);

struct GeoContext
{
    float3 Position;
    float3 Normal;
    uint Index;
    uint InputStride; // 入力配列 1 本の要素数
};

uint GeoHash(uint v)
{
    v ^= v >> 16;
    v *= 0x7feb352du;
    v ^= v >> 15;
    v *= 0x846ca68bu;
    return v ^ (v >> 16);
}
uint GeoHash2(uint a, uint b)
{
    return GeoHash((a * 0x9e3779b9u) ^ (b + 0x85ebca6bu));
}
uint GeoHash3(uint a, uint b, uint c)
{
    return GeoHash2(GeoHash2(a, b), c);
}
float GeoUnit(uint h)
{
    return float(h >> 8) * (1.0f / 16777216.0f);
}
uint GeoKey(float v)
{
    return uint(int(clamp(floor(v + 0.5f), -16777215.0f, 16777215.0f)));
}

float GeoBasis(uint basis, float3 p, uint seed)
{
    return TextureNoise::BasisNoiseConfigured(basis, p.x, p.y, p.z, seed, 0, 0.0f, 4.0f, 2.0f, 0.0f);
}

// ProcStudio::FractalNoiseUnclamped と同じ合成。種類の番号は ProcStudio::FractalType
float GeoFractal(GeoInstruction op, float3 p)
{
    uint basis = uint(op.P0.x), fractal = uint(op.P0.y), seed = uint(op.P0.w);
    int octaves = clamp(int(op.P0.z), 1, 12);
    float lacunarity = op.P1.x, gain = op.P1.y, offset = op.P1.z;
    if (fractal == 6u)
        return GeoBasis(basis, p, GeoHash(seed)) * 0.5f + 0.5f;
    float amplitude = 1.0f, sum = 0.0f, norm = 0.0f, weight = 1.0f, frequency = 1.0f;
    [loop]
    for (int o = 0; o < octaves; ++o)
    {
        float n = GeoBasis(basis, p * frequency, GeoHash(seed + uint(o) * 1013u));
        if (fractal == 1u)
        {
            n = offset - abs(n);
            n *= n * weight;
            weight = saturate(n * 2.0f);
            sum += n * amplitude;
        }
        else if (fractal == 2u)
            sum += (abs(n) * 2.0f - 1.0f) * amplitude;
        else if (fractal == 3u)
            sum += abs(n) * amplitude;
        else if (fractal == 4u)
        {
            float s = (n + offset * 0.7f) * amplitude;
            sum += o == 0 ? s : s * min(weight, 1.0f);
            weight = min(weight * s * 2.0f, 1.0f);
        }
        else
            sum += n * amplitude;
        norm += amplitude;
        amplitude *= gain;
        frequency *= lacunarity;
    }
    float value = sum / max(norm, 1e-5f);
    if (fractal == 1u)
        return value / max(offset * offset, 0.25f);
    if (fractal == 3u)
        return value * 1.6f;
    if (fractal == 4u)
        return value * 0.8f;
    return value * 0.8f + 0.5f;
}

float GeoSlope(float3 p, float3 e, uint seed)
{
    return (GeoBasis(0u, p + e, seed) - GeoBasis(0u, p - e, seed)) / 0.02f;
}

float GeoPow(float x, float y)
{
    if (x < 0.0f)
    {
        float k = floor(y + 0.5f);
        if (k != y)
            return 0.0f;
        float v = pow(-x, y);
        return abs(k) - 2.0f * floor(abs(k) * 0.5f) == 1.0f ? -v : v;
    }
    return x == 0.0f ? (y == 0.0f ? 1.0f : 0.0f) : pow(x, y);
}

float3 GeoRotate(float3 v, float3 e)
{
    float3 c = cos(e), s = sin(e);
    return float3(v.x * c.y * c.z + v.y * (s.x * s.y * c.z - c.x * s.z) + v.z * (c.x * s.y * c.z + s.x * s.z),
                  v.x * c.y * s.z + v.y * (s.x * s.y * s.z + c.x * c.z) + v.z * (c.x * s.y * s.z - s.x * c.z),
                  -v.x * s.y + v.y * s.x * c.y + v.z * c.x * c.y);
}

float GeoSmoothMin(float a, float b, float k)
{
    if (k <= 0.0f)
        return min(a, b);
    float h = max(k - abs(a - b), 0.0f) / k;
    return min(a, b) - h * h * k * 0.25f;
}

float GeoRepeat(float v, float spacing, float count)
{
    if (spacing <= 0.0f)
        return v;
    float cell = floor(v / spacing + 0.5f);
    if (count >= 0.0f)
        cell = clamp(cell, -count, count);
    return v - spacing * cell;
}

float GeoGridAt(int3 c, int3 size, uint first)
{
    if (any(c < 0) || any(c >= size))
        return 0.0f;
    return GeoGrids[first + uint(c.x) + uint(size.x) * (uint(c.y) + uint(size.y) * uint(c.z))];
}

float GeoGrid(GeoInstruction op, float3 p)
{
    float3 origin = op.P0.xyz;
    float voxel = op.P0.w;
    int3 size = int3(op.P1.xyz);
    uint first = asuint(op.P2.x);
    float3 q = min(max(p, origin), origin + float3(size - 1) * voxel);
    float3 g = (q - origin) / voxel;
    float3 f = floor(g);
    int3 c = int3(f);
    float3 t = g - f;
    float x00 = lerp(GeoGridAt(c, size, first), GeoGridAt(c + int3(1, 0, 0), size, first), t.x);
    float x10 = lerp(GeoGridAt(c + int3(0, 1, 0), size, first), GeoGridAt(c + int3(1, 1, 0), size, first), t.x);
    float x01 = lerp(GeoGridAt(c + int3(0, 0, 1), size, first), GeoGridAt(c + int3(1, 0, 1), size, first), t.x);
    float x11 = lerp(GeoGridAt(c + int3(0, 1, 1), size, first), GeoGridAt(c + int3(1, 1, 1), size, first), t.x);
    return lerp(lerp(x00, x10, t.y), lerp(x01, x11, t.y), t.z) + length(p - q);
}

float4 GeoExecute(GeoInstruction op, float4 a, float4 b, float4 c, GeoContext ctx)
{
    float4 zero = float4(0, 0, 0, 0);
    float4 yes = float4(1, 1, 1, 1);
    switch (op.Op)
    {
        case GEO_OP_CONST: return op.P0;
        case GEO_OP_POSITION: return float4(ctx.Position, 0);
        case GEO_OP_NORMAL: return float4(ctx.Normal, 0);
        case GEO_OP_INDEX: return float(ctx.Index).xxxx;
        case GEO_OP_INPUT: return GeoInputs[op.Table * ctx.InputStride + ctx.Index];
        case GEO_OP_ADD: return a + b;
        case GEO_OP_SUB: return a - b;
        case GEO_OP_MUL: return a * b;
        case GEO_OP_DIV: return float4(b.x != 0 ? a.x / b.x : 0, b.y != 0 ? a.y / b.y : 0, b.z != 0 ? a.z / b.z : 0, b.w != 0 ? a.w / b.w : 0);
        case GEO_OP_MIN: return min(a, b);
        case GEO_OP_MAX: return max(a, b);
        case GEO_OP_POW: return float4(GeoPow(a.x, b.x), GeoPow(a.y, b.y), GeoPow(a.z, b.z), GeoPow(a.w, b.w));
        case GEO_OP_MOD:
            return float4(b.x != 0 ? a.x - b.x * floor(a.x / b.x) : 0, b.y != 0 ? a.y - b.y * floor(a.y / b.y) : 0,
                          b.z != 0 ? a.z - b.z * floor(a.z / b.z) : 0, b.w != 0 ? a.w - b.w * floor(a.w / b.w) : 0);
        case GEO_OP_ATAN2: return (a.x == 0 && b.x == 0 ? 0.0f : atan2(a.x, b.x)).xxxx;
        case GEO_OP_MULADD: return a * b + c;
        case GEO_OP_ABS: return abs(a);
        case GEO_OP_FLOOR: return floor(a);
        case GEO_OP_CEIL: return ceil(a);
        case GEO_OP_FRACT: return a - floor(a);
        case GEO_OP_SQRT: return sqrt(max(a, zero));
        case GEO_OP_SIN: return sin(a);
        case GEO_OP_COS: return cos(a);
        case GEO_OP_TAN: return tan(a);
        case GEO_OP_EXP: return exp(min(a, 80.0f * yes));
        case GEO_OP_LOG: return float4(a.x > 0 ? log(a.x) : 0, a.y > 0 ? log(a.y) : 0, a.z > 0 ? log(a.z) : 0, a.w > 0 ? log(a.w) : 0);
        case GEO_OP_SIGN: return float4(sign(a));
        case GEO_OP_ROUND: return floor(a + 0.5f * yes);
        case GEO_OP_ASIN: return asin(clamp(a, -yes, yes));
        case GEO_OP_ACOS: return acos(clamp(a, -yes, yes));
        case GEO_OP_CLAMP: return min(max(a, b), c);
        case GEO_OP_MIX: return a + (b - a) * c;
        case GEO_OP_SMOOTHSTEP:
        {
            float t = b.x != a.x ? saturate((c.x - a.x) / (b.x - a.x)) : (c.x >= b.x ? 1.0f : 0.0f);
            return (t * t * (3.0f - 2.0f * t)).xxxx;
        }
        case GEO_OP_LESS: return (a.x < b.x ? 1.0f : 0.0f).xxxx;
        case GEO_OP_LESS_EQUAL: return (a.x <= b.x ? 1.0f : 0.0f).xxxx;
        case GEO_OP_EQUAL: return (abs(a.x - b.x) <= op.P0.x ? 1.0f : 0.0f).xxxx;
        case GEO_OP_AND: return (a.x > 0 && b.x > 0 ? 1.0f : 0.0f).xxxx;
        case GEO_OP_OR: return (a.x > 0 || b.x > 0 ? 1.0f : 0.0f).xxxx;
        case GEO_OP_XOR: return ((a.x > 0) != (b.x > 0) ? 1.0f : 0.0f).xxxx;
        case GEO_OP_NOT: return (a.x > 0 ? 0.0f : 1.0f).xxxx;
        case GEO_OP_SELECT: return c.x > 0 ? b : a;
        case GEO_OP_DOT: return dot(a.xyz, b.xyz).xxxx;
        case GEO_OP_CROSS: return float4(cross(a.xyz, b.xyz), 0);
        case GEO_OP_LENGTH: return length(a.xyz).xxxx;
        case GEO_OP_NORMALIZE:
        {
            float l = length(a.xyz);
            return float4(l > 1e-20f ? a.xyz / l : float3(0, 0, 0), 0);
        }
        case GEO_OP_SPLAT: return float4(a.xxx, op.Lanes == 4u ? 1.0f : a.x);
        case GEO_OP_COMPONENT: return (op.P0.x < 0.5f ? a.x : (op.P0.x < 1.5f ? a.y : (op.P0.x < 2.5f ? a.z : a.w))).xxxx;
        case GEO_OP_COMBINE: return float4(a.x, b.x, c.x, 0);
        case GEO_OP_AVERAGE: return ((a.x + a.y + a.z) / 3.0f).xxxx;
        case GEO_OP_LUMINANCE: return dot(a.xyz, float3(0.2126f, 0.7152f, 0.0722f)).xxxx;
        case GEO_OP_ROTATE: return float4(GeoRotate(a.xyz, b.xyz), 0);
        case GEO_OP_TO_BOOL: return (a.x > 0 ? 1.0f : 0.0f).xxxx;
        case GEO_OP_ANY: return (a.x != 0 || a.y != 0 || a.z != 0 ? 1.0f : 0.0f).xxxx;
        case GEO_OP_OPAQUE: return float4(a.xyz, 1);
        case GEO_OP_NOISE: return GeoFractal(op, a.xyz).xxxx;
        case GEO_OP_CURL:
        {
            uint seed = uint(op.P0.w);
            uint sx = GeoHash2(seed, 0u), sy = GeoHash2(seed, 1u), sz = GeoHash2(seed, 2u);
            float3 dx = float3(0.01f, 0, 0), dy = float3(0, 0.01f, 0), dz = float3(0, 0, 0.01f);
            return float4(GeoSlope(a.xyz, dy, sz) - GeoSlope(a.xyz, dz, sy), GeoSlope(a.xyz, dz, sx) - GeoSlope(a.xyz, dx, sz),
                          GeoSlope(a.xyz, dx, sy) - GeoSlope(a.xyz, dy, sx), 0);
        }
        case GEO_OP_RANDOM:
        {
            uint h0 = GeoHash(GeoHash2(GeoKey(a.x), GeoKey(b.x)) + 0x9e3779b9u);
            uint h1 = GeoHash(h0 + 0x9e3779b9u);
            uint h2 = GeoHash(h1 + 0x9e3779b9u);
            uint h3 = GeoHash(h2 + 0x9e3779b9u);
            return float4(GeoUnit(h0), GeoUnit(h1), GeoUnit(h2), GeoUnit(h3));
        }
        case GEO_OP_RAMP:
        {
            float t = saturate(a.x) * float(GEO_LUT_SIZE - 1u);
            uint k = min(uint(t), GEO_LUT_SIZE - 2u);
            uint first = op.Table * GEO_LUT_SIZE + k;
            return lerp(GeoRamps[first], GeoRamps[first + 1u], t - float(k));
        }
        case GEO_OP_SD_SPHERE: return (length(a.xyz) - op.P0.x).xxxx;
        case GEO_OP_SD_BOX:
        {
            float3 q = abs(a.xyz) - op.P0.xyz + op.P0.www;
            return (length(max(q, float3(0, 0, 0))) + min(max(q.x, max(q.y, q.z)), 0.0f) - op.P0.w).xxxx;
        }
        case GEO_OP_SD_CAPSULE: return (length(float3(a.x, a.y - clamp(a.y, -op.P0.x, op.P0.x), a.z)) - op.P0.y).xxxx;
        case GEO_OP_SD_TORUS: return (length(float2(length(a.xz) - op.P0.x, a.y)) - op.P0.y).xxxx;
        case GEO_OP_SD_CYLINDER:
        {
            float2 d = float2(length(a.xz) - op.P0.x, abs(a.y) - op.P0.y);
            return (length(max(d, float2(0, 0))) + min(max(d.x, d.y), 0.0f)).xxxx;
        }
        case GEO_OP_SD_PLANE: return (dot(a.xyz, op.P0.xyz) - op.P0.w).xxxx;
        case GEO_OP_SD_UNION: return GeoSmoothMin(a.x, b.x, op.P0.x).xxxx;
        case GEO_OP_SD_INTERSECT: return (-GeoSmoothMin(-a.x, -b.x, op.P0.x)).xxxx;
        case GEO_OP_SD_SUBTRACT: return (-GeoSmoothMin(-a.x, b.x, op.P0.x)).xxxx;
        case GEO_OP_SD_GRID: return GeoGrid(op, a.xyz).xxxx;
        case GEO_OP_P_REPEAT: return float4(GeoRepeat(a.x, op.P0.x, op.P0.w), GeoRepeat(a.y, op.P0.y, op.P1.x), GeoRepeat(a.z, op.P0.z, op.P1.y), 0);
        case GEO_OP_P_TWIST:
        {
            float co = cos(op.P0.x * a.y), si = sin(op.P0.x * a.y);
            return float4(co * a.x - si * a.z, a.y, si * a.x + co * a.z, 0);
        }
        case GEO_OP_P_BEND:
        {
            float co = cos(op.P0.x * a.x), si = sin(op.P0.x * a.x);
            return float4(co * a.x - si * a.y, si * a.x + co * a.y, a.z, 0);
        }
        case GEO_OP_P_AFFINE:
            return float4(a.x * op.P0.x + a.y * op.P0.w + a.z * op.P1.z + op.P2.y, a.x * op.P0.y + a.y * op.P1.x + a.z * op.P1.w + op.P2.z,
                          a.x * op.P0.z + a.y * op.P1.y + a.z * op.P2.x + op.P2.w, 0);
        default: return zero;
    }
}

// 命令 [0, count) を実行し、outputs.x（と outputs.y）のレジスターを返す
void GeoRun(uint count, uint2 outputs, GeoContext ctx, out float4 first, out float4 second)
{
    float4 r[GEO_MAX_REGISTERS];
    for (uint k = 0u; k < GEO_MAX_REGISTERS; ++k)
        r[k] = float4(0, 0, 0, 0);
    [loop]
    for (uint i = 0u; i < count; ++i)
    {
        GeoInstruction op = GeoCode[i];
        r[op.Dst] = GeoExecute(op, r[op.A], r[op.B], r[op.C], ctx);
    }
    first = r[outputs.x];
    second = r[outputs.y];
}
#endif
