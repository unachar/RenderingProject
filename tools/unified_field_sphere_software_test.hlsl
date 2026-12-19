// Test fixture only: dynamic packed Sphere -> first-hit proof -> existing MRT contract.
#include "UnifiedFieldAnalyticSphere.hlsli"

struct FixtureInput
{
    UnifiedFieldSphereQuery ray;
    UnifiedFieldGBufferQuery materialQuery;
    float4 viewRows[4];
    float4 projectionRows[4];
};

struct FixtureOutput
{
    UnifiedFieldSphereResult hit;
    UnifiedFieldGBufferPayload payload;
    float4 projection;
    uint4 status;
};

cbuffer Controls : register(b0) { uint QueryCount; };
StructuredBuffer<UnifiedFieldNode> Nodes : register(t0);
StructuredBuffer<FixtureInput> Queries : register(t1);
RWStructuredBuffer<FixtureOutput> Results : register(u0);

[numthreads(16,1,1)]
void EvaluateSphere(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= QueryCount) return;
    const FixtureInput q=Queries[id.x];
    FixtureOutput result=Results[id.x];
    const float4x4 view=float4x4(q.viewRows[0],q.viewRows[1],q.viewRows[2],q.viewRows[3]);
    const float4x4 proj=float4x4(q.projectionRows[0],q.projectionRows[1],q.projectionRows[2],q.projectionRows[3]);
    result.status.x=UnifiedFieldTrySphereGBuffer(Nodes,q.ray,q.materialQuery,view,proj,
                                                result.hit,result.payload,result.projection);
    Results[id.x]=result;
}
