// 三角形の上に点を散らし、インスタンスの行列を作る。CPU の ScatterOnFaces と同じ乱数・同じ点になる
#include "GeometryNodesProgram.hlsli"
StructuredBuffer<float> Triangles : register(t4); // 1 枚 18 個：位置 3 点 + 法線 3 点
StructuredBuffer<uint> Offsets : register(t5);
RWStructuredBuffer<uint> Counts : register(u0);      // Mode 0：三角形ごとの候補数 / Mode 1：候補を残すか
RWStructuredBuffer<float4> Instances : register(u1); // Mode 1：1 個 5 本（行列 4 行と ID・三角形番号・法線の傾き）

cbuffer Constants : register(b0)
{
    uint TriangleCount, Mode, Seed, Instructions;
    uint Output0, First, Capacity, AlignToNormal;
    float ScaleMin, ScaleMax, DensityScale, Pad0;
};

float3 Load(uint t, uint k)
{
    uint o = t * 18u + k * 3u;
    return float3(Triangles[o], Triangles[o + 1u], Triangles[o + 2u]);
}

float Density(uint t, uint k)
{
    GeoContext ctx;
    ctx.Position = Load(t, k);
    ctx.Normal = Load(t, k + 3u);
    ctx.Index = t * 3u + k;
    ctx.InputStride = 0u;
    float4 a, b;
    GeoRun(Instructions, uint2(Output0, Output0), ctx, a, b);
    return a.x * DensityScale;
}

[numthreads(16, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    uint t = id.x + First;
    if (t >= TriangleCount)
        return;
    float3 a = Load(t, 0u), b = Load(t, 1u), c = Load(t, 2u);
    float da = Density(t, 0u), db = Density(t, 1u), dc = Density(t, 2u);
    float top = max(max(da, db), max(dc, 0.0f));
    uint count = uint(floor(length(cross(b - a, c - a)) * 0.5f * top + GeoUnit(GeoHash2(t, Seed))));
    if (Mode == 0u)
    {
        Counts[t] = count;
        return;
    }
    float3 na = Load(t, 3u), nb = Load(t, 4u), nc = Load(t, 5u);
    [loop]
    for (uint i = 0u; i < count; ++i)
    {
        uint slot = Offsets[t] + i;
        if (slot >= Capacity)
            return;
        uint h = GeoHash3(t, i, Seed);
        float u = sqrt(GeoUnit(h));
        uint h1 = GeoHash(h + 1u);
        float v = GeoUnit(h1);
        float3 w = float3(1.0f - u, u * (1.0f - v), u * v);
        bool keep = GeoUnit(GeoHash(h1 + 2u)) * top < da * w.x + db * w.y + dc * w.z;
        Counts[slot] = keep ? 1u : 0u;
        uint key = GeoHash2(t, i) & 0xffffffu;
        float3 position = a * w.x + b * w.y + c * w.z;
        float3 normal = normalize(na * w.x + nb * w.y + nc * w.z);
        float angle = GeoUnit(GeoHash2(key, Seed + 1u)) * 6.28318530718f;
        float scale = lerp(ScaleMin, ScaleMax, GeoUnit(GeoHash2(key, Seed + 2u)));
        float3 up = AlignToNormal != 0u ? normal : float3(0, 1, 0);
        float3 helper = abs(up.x) < 0.9f ? float3(1, 0, 0) : float3(0, 0, 1);
        float3 z0 = normalize(cross(helper, up)), x0 = cross(up, z0);
        float co = cos(angle), si = sin(angle);
        Instances[slot * 5u] = float4((x0 * co - z0 * si) * scale, 0.0f);
        Instances[slot * 5u + 1u] = float4(up * scale, 0.0f);
        Instances[slot * 5u + 2u] = float4((x0 * si + z0 * co) * scale, 0.0f);
        Instances[slot * 5u + 3u] = float4(position, 1.0f);
        Instances[slot * 5u + 4u] = float4(float(key), float(t), normal.y, 0.0f);
    }
}
