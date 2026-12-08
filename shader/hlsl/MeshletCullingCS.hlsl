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

    uint frustumCulled = 0u;
    uint coneCulled = 0u;
    uint occlusionCulled = 0u;
    bool visible = false;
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
            frustumCulled = 1u;
            item.z = 3u;
            Candidates[index] = item;
        }
        else if (ConeCullCached(bounds, sphere, instance, cullCache))
        {
            coneCulled = 1u;
            item.z = 4u;
            Candidates[index] = item;
        }
        else if (OcclusionCullCached(sphere, cullCache))
        {
            occlusionCulled = 1u;
            item.z = 5u;
            Candidates[index] = item;
        }
        else
        {
            visible = true;
            item.z = 1u;
            Candidates[index] = item;
            const MeshletRecord meshlet = Meshlets[item.y];
            vertexCount = meshlet.VertexCount;
            primitiveCount = meshlet.PrimitiveCount;
        }
    }

    // グローバル統計・可視リスト予約を Wave 単位で集約し、同一キャッシュラインへのアトミック競合を抑える。
    StatWaveSum(16, frustumCulled);
    StatWaveSum(20, coneCulled);
    StatWaveSum(24, occlusionCulled);

    const uint waveVisibleCount = WaveActiveCountBits(visible);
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
