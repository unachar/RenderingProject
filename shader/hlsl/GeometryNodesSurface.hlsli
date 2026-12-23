// Surface Nets の共通部分。セル (x, y, z) は格子点 (x..x+1, y..y+1, z..z+1) を持つ
StructuredBuffer<float> Samples : register(t0);

cbuffer Constants : register(b0)
{
    float3 Origin;
    float Voxel;
    uint3 Size; // 格子点の数
    uint Pad0;
    float4 Color;
};

float SampleAt(uint3 p)
{
    return Samples[p.x + Size.x * (p.y + Size.y * p.z)];
}

// x・y・z 軸の辺が面と交わるか（下位 3 ビット）と、始点が内側か（4 ビット目）
uint CrossingMask(uint3 p)
{
    bool inside = SampleAt(p) < 0.0f;
    uint mask = inside ? 8u : 0u;
    if (p.y > 0u && p.z > 0u && inside != (SampleAt(p + uint3(1, 0, 0)) < 0.0f))
        mask |= 1u;
    if (p.x > 0u && p.z > 0u && inside != (SampleAt(p + uint3(0, 1, 0)) < 0.0f))
        mask |= 2u;
    if (p.x > 0u && p.y > 0u && inside != (SampleAt(p + uint3(0, 0, 1)) < 0.0f))
        mask |= 4u;
    return mask;
}
