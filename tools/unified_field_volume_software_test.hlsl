// Test-only buffer-fed compute fixture for the resource-free volume include.
#include "UnifiedFieldVolume.hlsli"

struct VolumeQuery
{
    uint first;
    uint count;
    float background;
    uint unused;
};

struct VolumeResult
{
    float transmittance;
    float mediumRadiance;
    float radiance;
    uint valid;
};

cbuffer Controls : register(b0)
{
    uint QueryCount;
    uint SegmentCount;
};

StructuredBuffer<VolumeQuery> Queries : register(t0);
StructuredBuffer<UnifiedFieldVolumeSegment> Segments : register(t1);
RWStructuredBuffer<VolumeResult> Results : register(u0);

[numthreads(32, 1, 1)]
void EvaluateVolume(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= QueryCount)
        return;

    const VolumeQuery q = Queries[id.x];
    VolumeResult result = (VolumeResult)0;
    // Subtract only after testing first, so wrapped bounds can't pass.
    if (q.first <= SegmentCount && q.count <= SegmentCount - q.first &&
        q.count <= UnifiedFieldVolumeMaxSegments)
    {
        UnifiedFieldVolumeState state = UnifiedFieldVolumeBegin();
        bool ok = true;
        [loop] for (uint i = 0; i < q.count; ++i)
        {
            if (!UnifiedFieldVolumeAppend(state, Segments[q.first + i]))
            {
                ok = false;
                break;
            }
        }
        float3 composite = 0;
        if (ok && UnifiedFieldVolumeFinish(state, q.background, composite))
        {
            result.transmittance = composite.x;
            result.mediumRadiance = composite.y;
            result.radiance = composite.z;
            result.valid = 1;
        }
    }
    Results[id.x] = result;
}
