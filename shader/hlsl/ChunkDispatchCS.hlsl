struct Candidate
{
    uint2 ObjectConstants;
    uint Entity;
    uint MeshletBase;
};

struct BatchRange
{
    uint First;
    uint Count;
    uint Meshlets;
    uint Padding;
};

StructuredBuffer<Candidate> Candidates : register(t0);
StructuredBuffer<BatchRange> Batches : register(t1);
StructuredBuffer<uint2> Predicates : register(t2);
RWByteAddressBuffer Commands : register(u0);
cbuffer CommandLayout : register(b0)
{
    uint CountOffset;
    uint PredicateCount;
}

groupshared uint VisibleCount;

[numthreads(64, 1, 1)]
void main(uint group : SV_GroupID, uint lane : SV_GroupIndex)
{
    const BatchRange batch = Batches[group];
    if (lane == 0)
    {
        VisibleCount = 0;
    }
    GroupMemoryBarrierWithGroupSync();

    for (uint i = lane; i < batch.Count; i += 64u)
    {
        const Candidate candidate = Candidates[batch.First + i];
        bool visible = true;
        if (candidate.Entity < PredicateCount)
        {
            visible = Predicates[candidate.Entity].x != 0u;
        }

        // Aggregate LDS increments once per wave instead of per lane.
        const uint waveVisibleCount = WaveActiveCountBits(visible);
        const uint laneOffset = WavePrefixCountBits(visible);
        uint waveBase = 0u;
        if (waveVisibleCount > 0u && WaveIsFirstLane())
        {
            InterlockedAdd(VisibleCount, waveVisibleCount, waveBase);
        }
        waveBase = WaveReadLaneFirst(waveBase);

        if (visible)
        {
            const uint visibleIndex = waveBase + laneOffset;
            // root CBV（8B）、MeshletBase の root 定数（4B）、D3D12_DISPATCH_MESH_ARGUMENTS（12B）
            const uint address = (batch.First + visibleIndex) * 24u;
            Commands.Store4(
                address,
                uint4(candidate.ObjectConstants.x, candidate.ObjectConstants.y, candidate.MeshletBase, batch.Meshlets));
            Commands.Store2(address + 16u, uint2(1u, 1u));
        }
    }
    GroupMemoryBarrierWithGroupSync();
    if (lane == 0)
    {
        Commands.Store(CountOffset + group * 4u, VisibleCount);
    }
}

