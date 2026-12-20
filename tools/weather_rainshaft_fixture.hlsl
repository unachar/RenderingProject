#include "WeatherRainShaft.hlsli"
struct RayCase {
    float4 a;
    float4 b;
    uint4 meta;
    float4 originFar;
    float4 dirDrift;
    float4 layer;
};
StructuredBuffer<RayCase> Cases : register(t0);
RWStructuredBuffer<float4> Results : register(u1);
[numthreads(64,1,1)] void Check(uint id : SV_DispatchThreadID)
{
    RayCase c=Cases[id];
    const float3 bg=float3(.9,.8,1.8);
    const float3 light=float3(.11,.17,.35);
    float3 actual=WeatherRainShaft(bg,c.originFar.xyz,c.dirDrift.xyz,c.originFar.w,
                                   c.a,c.b,c.meta.xy,c.layer.xy,light,c.dirDrift.w);
    float tau=WeatherRainShaftDepth(c.originFar.xyz,c.dirDrift.xyz,c.originFar.w,
                                    c.a,c.b,c.meta.xy,c.layer.xy,c.dirDrift.w);
    Results[id]=float4(actual,tau);
}
