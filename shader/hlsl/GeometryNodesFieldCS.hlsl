// Field（位置・法線・番号・入力配列の式）を要素ごとに評価する
#include "GeometryNodesProgram.hlsli"
StructuredBuffer<float> Positions : register(t4); // xyz を詰めて並べる
StructuredBuffer<float> Normals : register(t5);
RWStructuredBuffer<float4> Results : register(u0); // 出力 0 が [0, Count)、出力 1 が [Count, 2 * Count)

cbuffer Constants : register(b0)
{
    uint Count, Instructions, Output0, Output1;
    uint HasNormals, OutputCount, FirstElement, Pad0;
};

[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    uint i = id.x + FirstElement;
    if (i >= Count)
        return;
    GeoContext ctx;
    ctx.Position = float3(Positions[i * 3u], Positions[i * 3u + 1u], Positions[i * 3u + 2u]);
    ctx.Normal = HasNormals != 0u ? float3(Normals[i * 3u], Normals[i * 3u + 1u], Normals[i * 3u + 2u]) : float3(0, 1, 0);
    ctx.Index = i;
    ctx.InputStride = Count;
    float4 a, b;
    GeoRun(Instructions, uint2(Output0, Output1), ctx, a, b);
    Results[i] = a;
    if (OutputCount > 1u)
        Results[Count + i] = b;
}
