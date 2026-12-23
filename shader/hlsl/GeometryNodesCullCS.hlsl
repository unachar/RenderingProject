// インスタンスの視錐台カリングと大きさによる間引き。残した番号と間接描画の引数を書く
StructuredBuffer<float4> Instances : register(t0);
RWStructuredBuffer<uint> Visible : register(u0);
RWStructuredBuffer<uint> Arguments : register(u1); // DrawInstanced の 4 要素

cbuffer Constants : register(b0)
{
    float4 Planes[6];
    float3 Center; // プロトタイプの境界球
    float Radius;
    float3 Camera;
    float MinimumPixels;
    uint Count, First, Capacity;
    float PixelScale; // 画面の高さ / (2 tan(fov / 2))
};

[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    uint i = id.x + First;
    if (i >= Count)
        return;
    float3 x = Instances[i * 5u].xyz, y = Instances[i * 5u + 1u].xyz, z = Instances[i * 5u + 2u].xyz, t = Instances[i * 5u + 3u].xyz;
    float3 center = x * Center.x + y * Center.y + z * Center.z + t;
    float radius = Radius * sqrt(max(dot(x, x), max(dot(y, y), dot(z, z))));
    for (uint p = 0u; p < 6u; ++p)
        if (dot(Planes[p].xyz, center) + Planes[p].w < -radius)
            return;
    if (radius * PixelScale < MinimumPixels * max(distance(center, Camera) - radius, 1e-3f))
        return;
    uint slot;
    InterlockedAdd(Arguments[1], 1u, slot);
    if (slot < Capacity)
        Visible[slot] = i;
}
