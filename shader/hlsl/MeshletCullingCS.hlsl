#include "MeshletCullingCommon.hlsli"

[numthreads(64, 1, 1)] void main(uint3 id : SV_DispatchThreadID)
{
    const uint index = id.x;
    const uint candidateCount = min(Statistics.Load(0), Capacity);
    uint4 item = uint4(0u, 0u, 0u, 0u);
    bool active = index < candidateCount;
    if (active)
    {
        item = Candidates[index];
        if (item.z == 2u)
        {
            active = false;
        }
    }

    uint outcome = 0u;
    uint vertexCount = 0u;
    uint primitiveCount = 0u;
    if (active)
    {
        const GPUInstanceData instance = Instances[item.x];
        const InstanceCullCache cullCache = BuildInstanceCullCache(instance);
        const MeshletBounds bounds = Bounds[item.y];
        const float4 sphere = SphereWorldCached(bounds, instance, cullCache);
        if (EnableFrustum != 0u && FrustumCull(sphere))
        {
            outcome = 1u;
            item.z = 3u;
        }
        else if (ConeCullCached(bounds, sphere, instance, cullCache))
        {
            outcome = 1u << 7u;
            item.z = 4u;
        }
        else if (OcclusionCullCached(sphere, cullCache))
        {
            outcome = 1u << 14u;
            item.z = 5u;
        }
        else
        {
            outcome = 1u << 21u;
            item.z = 1u;
            const MeshletRecord meshlet = Meshlets[item.y];
            vertexCount = meshlet.VertexCount;
            primitiveCount = meshlet.PrimitiveCount;
        }
        // Other fields come directly from this unique candidate and are immutable here.
        Candidates[index].z = item.z;
    }

    // The 64-thread group bounds every count to [0,64], even on devices
    // with wider waves. One 7-bit digit per exclusive result cannot carry.
    const uint waveOutcomes = WaveActiveSum(outcome);
    if (WaveIsFirstLane())
    {
        const uint frustum = waveOutcomes & 127u;
        const uint cone = (waveOutcomes >> 7u) & 127u;
        const uint occluded = (waveOutcomes >> 14u) & 127u;
        if (frustum != 0u) Stat(16, frustum);
        if (cone != 0u) Stat(20, cone);
        if (occluded != 0u) Stat(24, occluded);
    }
    const bool visible = outcome == (1u << 21u);
    const uint waveVisibleCount = waveOutcomes >> 21u;
    if (waveVisibleCount != 0u)
    {
        uint waveBase = 0u;
        if (WaveIsFirstLane())
        {
            Statistics.InterlockedAdd(4, waveVisibleCount, waveBase);
        }
        waveBase = WaveReadLaneFirst(waveBase);
        if (visible)
        {
            const uint target = waveBase + WavePrefixCountBits(visible);
            if (target < Capacity)
            {
                Visible[target] = item.xy;
            }
        }
        StatWaveSum(28, vertexCount);
        StatWaveSum(32, primitiveCount);
    }
}
