// Test-only compute fixture. No renderer bindings or GBuffer writes are registered.
#include "UnifiedFieldAmbientOcclusion.hlsli"

cbuffer Controls : register(b0) { uint QueryCount; };
StructuredBuffer<UnifiedFieldNode> Nodes : register(t0);
StructuredBuffer<UnifiedFieldAmbientQuery> Queries : register(t1);
RWStructuredBuffer<UnifiedFieldAmbientResult> Results : register(u0);

[numthreads(16,1,1)]
void EvaluateAmbient(uint3 id : SV_DispatchThreadID)
{
    if (id.x < QueryCount)
        Results[id.x] = UnifiedFieldAmbientOcclusion(Nodes, Queries[id.x]);
}
