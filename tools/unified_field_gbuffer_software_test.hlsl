// Test fixture only. It preserves an existing simulated GBuffer on rejected pixels.
#include "UnifiedFieldGBuffer.hlsli"

struct FixtureInput
{
    UnifiedFieldGBufferQuery surfaceQuery;
    float4 viewRows[4];
    float4 projectionRows[4];
};

struct FixtureOutput
{
    UnifiedFieldGBufferPayload payload;
    float4 projection;
    uint4 status;
};

cbuffer Controls : register(b0) { uint QueryCount; };
StructuredBuffer<FixtureInput> Queries : register(t0);
RWStructuredBuffer<FixtureOutput> Results : register(u0);

[numthreads(16,1,1)]
void EvaluateGBuffer(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= QueryCount) return;
    const FixtureInput q = Queries[id.x];
    FixtureOutput result = Results[id.x];
    float4x4 view = float4x4(q.viewRows[0], q.viewRows[1], q.viewRows[2], q.viewRows[3]);
    float4x4 projection = float4x4(q.projectionRows[0], q.projectionRows[1], q.projectionRows[2], q.projectionRows[3]);
    result.status.x = UnifiedFieldTryGBuffer(q.surfaceQuery, view, projection, result.payload, result.projection);
    Results[id.x] = result;
}
