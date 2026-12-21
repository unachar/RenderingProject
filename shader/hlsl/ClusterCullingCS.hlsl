#include "MeshletCullingCommon.hlsli"
groupshared uint Allocation;
groupshared uint Accepted;

void WriteFallbackCommand(uint offset, bool disabled)
{
    uint4 args = OriginalCommands.Load4(offset);
    args.y = disabled ? 0u : args.y;
    FallbackCommands.Store4(offset, args);
    FallbackCommands.Store2(offset + 16, OriginalCommands.Load2(offset + 16));
}

[numthreads(64, 1, 1)] void main(uint3 group : SV_GroupID, uint lane : SV_GroupIndex) {
    uint object = group.x + group.y * 65535u;
    if (object >= min(ObjectCount.Load(0), ObjectCapacity))
    {
        return;
    }
    uint commandOffset = object * 24;
    // 先行する仮想ジオメトリの結果は、このグループ全体で同じ。採用済みなら
    // フォールバックの描画数だけをゼロにし、範囲の読み出しや同期を行わない。
    if (NativeSuccess[object] != 0)
    {
        if (lane == 0)
        {
            WriteFallbackCommand(commandOffset, true);
        }
        return;
    }
    uint4 selected = Objects[object];
    uint4 range = selected.y < MeshCount ? Ranges[selected.y] : uint4(0, 0, 0, 0);
    if (lane == 0)
    {
        Accepted = 0;
        if (range.y != 0 && range.w != 0)
        {
            uint first = Statistics.Load(0), observed;
            [allow_uav_condition] while (true)
            {
                if (range.y > Capacity || first > Capacity - range.y)
                {
                    Stat(36);
                    break;
                }
                Statistics.InterlockedCompareExchange(0, first, first + range.y, observed);
                if (first == observed)
                {
                    Accepted = 1;
                    Allocation = first;
                    break;
                }
                first = observed;
            }
        }
        WriteFallbackCommand(commandOffset, Accepted != 0);
    }
    GroupMemoryBarrierWithGroupSync();
    if (Accepted == 0)
    {
        return;
    }
    // Allocation was shared above. These lanes own no cluster and would contribute
    // only zeroes to the statistics (there is no later group barrier).
    if (lane >= range.w)
    {
        return;
    }
    GPUInstanceData instance = Instances[selected.x];
    // 1 グループ = 1 インスタンスのため、カリング用の不変属性をループ前に 1 回だけ計算する。
    InstanceCullCache cullCache = BuildInstanceCullCache(instance);
    uint testedClusters = 0u;
    uint passedClusters = 0u;
    uint passedMeshlets = 0u;
    uint culledMeshlets = 0u;
    [loop] for (uint clusterIndex = lane; clusterIndex < range.w; clusterIndex += 64)
    {
        ClusterRecord cluster = Clusters[range.z + clusterIndex];
        ++testedClusters;
        float4 sphere = SphereWorldCached(cluster.Bounds, instance, cullCache);
        bool culled = EnableClusters != 0 && ((EnableFrustum != 0 && FrustumCull(sphere)) ||
                                              ConeCullCached(cluster.Bounds, sphere, instance, cullCache) ||
                                              OcclusionCullCached(sphere, cullCache));
        if (!culled)
        {
            ++passedClusters;
            passedMeshlets += cluster.Count;
        }
        else
        {
            culledMeshlets += cluster.Count;
        }
        [loop] for (uint child = 0; child < cluster.Count; ++child)
        {
            uint meshlet = cluster.Offset + child;
            // カリング済みクラスターは子を調べず、番兵値を初期化する。
            Candidates[Allocation + meshlet - range.x] =
                uint4(selected.x, meshlet, culled ? 2u : 0u, range.z + clusterIndex);
        }
    }
    StatWaveSum(8, testedClusters);
    StatWaveSum(12, passedClusters);
    StatWaveSum(44, passedMeshlets);
    StatWaveSum(40, culledMeshlets);
}
