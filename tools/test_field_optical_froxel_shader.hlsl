#include "UnifiedFieldOpticalFroxel.hlsli"

struct Segment
{
    float4 legacy;
    float4 authored;
    float4 setup; // x: metres, y: authored enabled, z: spare, w: spare
};
StructuredBuffer<Segment> Inputs : register(t0);
RWStructuredBuffer<float4> Outputs : register(u0);

// Each query has 3 segments, consumed in camera-to-background order.
[numthreads(64, 1, 1)]
void Probe(uint3 id : SV_DispatchThreadID)
{
    uint queries, stride;
    Outputs.GetDimensions(queries, stride);
    if (id.x >= queries)
        return;
    UnifiedOpticalFroxelState state = UnifiedOpticalFroxelBegin();
    uint rejected = 0u;
    for (uint i = 0u; i < 3u; ++i)
    {
        Segment s = Inputs[id.x * 3u + i];
        rejected += UnifiedOpticalFroxelAppend(state, s.legacy, s.authored, s.setup.x, s.setup.y > 0) ? 0u : 1u;
    }
    float4 result = UnifiedOpticalFroxelFinish(state);
    // Surface rejected samples for the CPU check without modifying the result.
    Outputs[id.x] = float4(result.rgb, result.a + float(rejected) * 10.0f);
}
