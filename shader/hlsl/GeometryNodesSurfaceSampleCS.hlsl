// 距離場を格子点で評価する。外周は外側にそろえ、範囲で切れた面に蓋をする（CPU の CloseBorder と同じ）
#include "GeometryNodesProgram.hlsli"
RWStructuredBuffer<float> Samples : register(u0);

cbuffer Constants : register(b0)
{
    float3 Origin;
    float Voxel;
    uint3 Size;
    float Threshold;
    uint Instructions, Output0, Pad0, Pad1;
};

[numthreads(4, 4, 4)]
void main(uint3 id : SV_DispatchThreadID)
{
    if (any(id >= Size))
        return;
    GeoContext ctx;
    ctx.Position = Origin + float3(id) * Voxel;
    ctx.Normal = float3(0, 1, 0);
    ctx.Index = 0u;
    ctx.InputStride = 0u;
    float4 a, b;
    GeoRun(Instructions, uint2(Output0, Output0), ctx, a, b);
    float d = a.x - Threshold;
    float tiny = Voxel * 1e-3f;
    if (abs(d) < tiny)
        d = tiny;
    if (any(id == uint3(0, 0, 0)) || any(id == Size - 1u))
        d = max(d, Voxel * 0.5f);
    Samples[id.x + Size.x * (id.y + Size.y * id.z)] = d;
}
