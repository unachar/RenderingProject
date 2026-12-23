// 四角形 1 枚を三角形 2 枚に分け、エンジンの頂点（位置・法線・UV・色の 48 バイト）を直接書き出す。CPU へ読み戻さない
#include "GeometryNodesSurface.hlsli"
StructuredBuffer<uint> Offsets : register(t1);
RWStructuredBuffer<float> Vertices : register(u0);

struct NetVertex
{
    float3 Position;
    float3 Normal;
};

NetVertex CellVertex(uint3 cell)
{
    float v[8];
    for (uint k = 0u; k < 8u; ++k)
        v[k] = SampleAt(cell + uint3(k & 1u, (k >> 1u) & 1u, k >> 2u));
    // 12 本の辺。CPU 版と同じ順に足す
    static const uint2 edges[12] = {uint2(0, 1), uint2(2, 3), uint2(4, 5), uint2(6, 7), uint2(0, 2), uint2(1, 3),
                                    uint2(4, 6), uint2(5, 7), uint2(0, 4), uint2(1, 5), uint2(2, 6), uint2(3, 7)};
    float3 low = Origin + float3(cell) * Voxel;
    float3 sum = float3(0, 0, 0);
    float n = 0.0f;
    for (uint e = 0u; e < 12u; ++e)
    {
        uint a = edges[e].x, b = edges[e].y;
        if ((v[a] < 0.0f) == (v[b] < 0.0f))
            continue;
        float t = saturate(v[a] / (v[a] - v[b]));
        float3 pa = float3(a & 1u, (a >> 1u) & 1u, a >> 2u), pb = float3(b & 1u, (b >> 1u) & 1u, b >> 2u);
        sum += low + lerp(pa, pb, t) * Voxel;
        n += 1.0f;
    }
    NetVertex r;
    r.Position = sum / max(n, 1.0f);
    float3 f = saturate((r.Position - low) / Voxel);
    // セル内の三線形補間の勾配
    float3 g;
    g.x = lerp(lerp(v[1] - v[0], v[3] - v[2], f.y), lerp(v[5] - v[4], v[7] - v[6], f.y), f.z);
    g.y = lerp(lerp(v[2] - v[0], v[3] - v[1], f.x), lerp(v[6] - v[4], v[7] - v[5], f.x), f.z);
    g.z = lerp(lerp(v[4] - v[0], v[5] - v[1], f.x), lerp(v[6] - v[2], v[7] - v[3], f.x), f.y);
    float l = length(g);
    r.Normal = l > 1e-12f ? g / l : float3(0, 1, 0);
    return r;
}

void Write(uint vertex, NetVertex v, uint axis)
{
    uint o = vertex * 12u;
    // UV は面の向きが最も近い軸から投影する（1 ローカル単位 = UV 1）
    float2 uv = axis == 0u ? v.Position.zy : (axis == 1u ? v.Position.xz : v.Position.xy);
    Vertices[o] = v.Position.x;
    Vertices[o + 1u] = v.Position.y;
    Vertices[o + 2u] = v.Position.z;
    Vertices[o + 3u] = v.Normal.x;
    Vertices[o + 4u] = v.Normal.y;
    Vertices[o + 5u] = v.Normal.z;
    Vertices[o + 6u] = uv.x;
    Vertices[o + 7u] = uv.y;
    Vertices[o + 8u] = Color.x;
    Vertices[o + 9u] = Color.y;
    Vertices[o + 10u] = Color.z;
    Vertices[o + 11u] = Color.w;
}

void Quad(uint first, uint3 a, uint3 b, uint3 c, uint3 d, bool flip, uint axis)
{
    NetVertex va = CellVertex(a), vb = CellVertex(b), vc = CellVertex(c), vd = CellVertex(d);
    if (flip)
    {
        NetVertex swap = vb;
        vb = vd;
        vd = swap;
    }
    // 短い対角線で割る
    if (distance(va.Position, vc.Position) <= distance(vb.Position, vd.Position))
    {
        Write(first, va, axis);
        Write(first + 1u, vb, axis);
        Write(first + 2u, vc, axis);
        Write(first + 3u, va, axis);
        Write(first + 4u, vc, axis);
        Write(first + 5u, vd, axis);
    }
    else
    {
        Write(first, vb, axis);
        Write(first + 1u, vc, axis);
        Write(first + 2u, vd, axis);
        Write(first + 3u, vb, axis);
        Write(first + 4u, vd, axis);
        Write(first + 5u, va, axis);
    }
}

[numthreads(4, 4, 4)]
void main(uint3 id : SV_DispatchThreadID)
{
    uint3 cells = Size - 1u;
    if (any(id >= cells))
        return;
    uint mask = CrossingMask(id);
    if ((mask & 7u) == 0u)
        return;
    bool flip = (mask & 8u) == 0u;
    uint first = Offsets[id.x + cells.x * (id.y + cells.y * id.z)] * 6u;
    if ((mask & 1u) != 0u)
    {
        Quad(first, id - uint3(0, 1, 1), id - uint3(0, 0, 1), id, id - uint3(0, 1, 0), flip, 0u);
        first += 6u;
    }
    if ((mask & 2u) != 0u)
    {
        Quad(first, id - uint3(1, 0, 1), id - uint3(1, 0, 0), id, id - uint3(0, 0, 1), flip, 1u);
        first += 6u;
    }
    if ((mask & 4u) != 0u)
        Quad(first, id - uint3(1, 1, 0), id - uint3(0, 1, 0), id, id - uint3(1, 0, 0), flip, 2u);
}
