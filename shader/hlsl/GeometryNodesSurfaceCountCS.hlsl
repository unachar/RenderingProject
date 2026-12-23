// セルごとの四角形の数（0〜3）
#include "GeometryNodesSurface.hlsli"
RWStructuredBuffer<uint> Counts : register(u0);

[numthreads(4, 4, 4)]
void main(uint3 id : SV_DispatchThreadID)
{
    uint3 cells = Size - 1u;
    if (any(id >= cells))
        return;
    uint mask = CrossingMask(id);
    Counts[id.x + cells.x * (id.y + cells.y * id.z)] = (mask & 1u) + ((mask >> 1u) & 1u) + ((mask >> 2u) & 1u);
}
