#include "VirtualGeometryCommon.hlsli"

StructuredBuffer<VisibleVirtualCluster> InputClusters : register(t0);
ByteAddressBuffer InputCounters : register(t1);
RWStructuredBuffer<uint4> Bins : register(u0); // オフセット、個数、散布カーソル、マテリアル
RWStructuredBuffer<VisibleVirtualCluster> SortedClusters : register(u1);
RWByteAddressBuffer Commands : register(u2);
RWByteAddressBuffer Counters : register(u3);

cbuffer BinningParameters : register(b0)
{
    uint Capacity, ExactMaterialBins, MaterialCount, Padding;
};

// マテリアルごとの専用 PSO（MaterialGraphSpecialization）。表に載ったマテリアル（値 = k + 1）のビンは
// コンパクトなコマンド列に入れず、固定位置（ExactMaterialBins + 1 + k）に 1 つずつ書く。
// CPU はそれを専用 PSO で 1 コマンドずつ ExecuteIndirect する。表の大きさは ExactMaterialBins（0 = 対象外）
ByteAddressBuffer SpecializedTable : register(t2);

int SpecializedBin(uint bin)
{
#ifdef VG_SPECIALIZED_BINNING
    if (bin < ExactMaterialBins)
    {
        return (int)SpecializedTable.Load(bin * 4u) - 1;
    }
#endif
    return -1;
}

uint InputCount()
{
    return min(InputCounters.Load(4), Capacity);
}

uint MaterialBin(uint material)
{
    return material < ExactMaterialBins ? material : ExactMaterialBins;
}

void ResetBins(uint index)
{
    if (index <= ExactMaterialBins)
    {
        Bins[index] = 0;
    }
    if (index < 8)
    {
        Counters.Store(index * 4, 0);
    }
}

[numthreads(64, 1, 1)] void Reset(uint3 id : SV_DispatchThreadID)
{
    ResetBins(id.x);
}

[numthreads(64, 1, 1)] void ResetIndirect(uint3 id : SV_DispatchThreadID)
{
    ResetBins(id.x);
    if (id.x == 0)
    {
        // For this PSO, u2 is dedicated compute dispatch arguments, not the
        // raster command buffer. Capacity <= 4 million keeps X <= 65535.
        Commands.Store3(0, uint3((InputCount() + 63u) / 64u, 1, 1));
    }
}

[numthreads(64, 1, 1)] void Count(uint3 id : SV_DispatchThreadID)
{
    const uint rawCount = InputCounters.Load(4);
    if (id.x == 0 && rawCount > Capacity)
    {
        uint unused;
        Counters.InterlockedAdd(16, rawCount - Capacity, unused);
    }
    const uint clampedCount = min(rawCount, Capacity);
    if (id.x >= clampedCount)
    {
        return;
    }
    const uint material = InputClusters[id.x].MaterialIndex;
    const uint bin = MaterialBin(material);
    // 隣接する可視クラスターは同一マテリアルになりやすいため、Wave 全員が同じビンなら 1 回の加算へ集約する。
    if (WaveActiveAllEqual(bin))
    {
        const uint waveCount = WaveActiveCountBits(true);
        if (WaveIsFirstLane())
        {
            uint unused;
            InterlockedAdd(Bins[bin].y, waveCount, unused);
        }
    }
    else
    {
        uint unused;
        InterlockedAdd(Bins[bin].y, 1, unused);
    }
    const uint overflowCount = WaveActiveCountBits(bin == ExactMaterialBins);
    const uint invalidCount = WaveActiveCountBits(material >= MaterialCount);
    if (WaveIsFirstLane())
    {
        uint unused;
        if (overflowCount != 0u)
        {
            Counters.InterlockedAdd(8, overflowCount, unused);
        }
        if (invalidCount != 0u)
        {
            Counters.InterlockedAdd(12, invalidCount, unused);
        }
    }
}

// 既定では最大 4096 個の正確なビン。順序付き走査 1 回でコンパクトなコマンドを作り、
// CPU への読み戻しや、シーンの空のマテリアルごとのエントリーを不要にする。
// 大きい表は 1024 スレッドで個数とコマンド数を走査する。各走査は 2 バリア。
#define PREFIX_THREADS 1024
groupshared uint gs_WaveTotals[2][256];

uint ExclusiveScan(uint value, uint thread, uint pass)
{
    const uint wavePrefix = WavePrefixSum(value);
    const uint waveSum = WaveActiveSum(value);
    const uint laneCount = WaveGetLaneCount();
#if defined(USE_SM610)
    const uint waveIndex = GetGroupWaveIndex();
    const uint waveCount = GetGroupWaveCount();
#else
    const uint waveIndex = thread / laneCount;
    const uint waveCount = (PREFIX_THREADS + laneCount - 1u) / laneCount;
#endif
    if (WaveIsFirstLane())
    {
        gs_WaveTotals[pass][waveIndex] = waveSum;
    }
    GroupMemoryBarrierWithGroupSync();

    if (waveIndex == 0u)
    {
        const uint lane = WaveGetLaneIndex();
        uint carry = 0u;
        for (uint base = 0u; base < waveCount; base += laneCount)
        {
            const uint idx = base + lane;
            const uint waveVal = idx < waveCount ? gs_WaveTotals[pass][idx] : 0u;
            const uint localPrefix = WavePrefixSum(waveVal);
            if (idx < waveCount)
            {
                gs_WaveTotals[pass][idx] = carry + localPrefix;
            }
            carry += WaveActiveSum(waveVal);
        }
    }
    GroupMemoryBarrierWithGroupSync();

    // The next scan writes its own bank and cannot race this last read.
    return gs_WaveTotals[pass][waveIndex] + wavePrefix;
}

void StoreBin(uint bin, uint offset, uint count, int specialized, inout uint active)
{
    Bins[bin] = uint4(offset, count, 0u, bin < ExactMaterialBins ? bin : 0xffffffffu);
    if (specialized >= 0)
    {
        // 空のビンも書く（前のフレームのコマンドが残らないように）。X = 0 のディスパッチは何もしない
        const uint address = (ExactMaterialBins + 1u + (uint)specialized) * 20u;
        const uint x = min(count, 65535u);
        Commands.Store2(address, uint2(offset, count));
        Commands.Store3(address + 8u, count != 0u ? uint3(x, (count + x - 1u) / x, 1u) : uint3(0u, 0u, 0u));
    }
    else if (count != 0u)
    {
        const uint address = active * 20u;
        const uint x = min(count, 65535u);
        Commands.Store2(address, uint2(offset, count));
        Commands.Store3(address + 8u, uint3(x, (count + x - 1u) / x, 1u));
        ++active;
    }
}

// A small material table needs only one wave; no cross-wave ordering or LDS
// hand-off is required. Lane indices, not SV_GroupIndex order, own the bins.
void PrefixSmall(uint thread, uint binCount)
{
    if (!WaveActiveAnyTrue(thread == 0u))
    {
        return;
    }
    const uint width = WaveGetLaneCount();
    const uint lane = WaveGetLaneIndex();
    uint rawCarry = 0u;
    uint activeCarry = 0u;
    [loop] for (uint first = 0u; first < binCount; first += width)
    {
        const uint bin = first + lane;
        const bool valid = bin < binCount;
        const uint raw = valid ? Bins[bin].y : 0u;
        const uint running = rawCarry + WavePrefixSum(raw);
        const uint offset = min(running, Capacity);
        const uint count = min(running + raw, Capacity) - offset;
        const int specialized = valid ? SpecializedBin(bin) : -1;
        const bool ordinary = count != 0u && specialized < 0;
        uint active = activeCarry + WavePrefixCountBits(ordinary);
        if (valid)
        {
            StoreBin(bin, offset, count, specialized, active);
            if (bin + 1u == binCount)
            {
                Counters.Store(0, active);
                Counters.Store(4, min(running + raw, Capacity));
            }
        }
        if (first + width < binCount)
        {
            rawCarry += WaveActiveSum(raw);
            activeCarry += WaveActiveCountBits(ordinary);
        }
    }
}

[numthreads(PREFIX_THREADS, 1, 1)] void Prefix(uint thread : SV_GroupIndex)
{
    const uint binCount = ExactMaterialBins + 1u;
    if (binCount <= 32u)
    {
        PrefixSmall(thread, binCount);
        return;
    }
    const uint perThread = (binCount + PREFIX_THREADS - 1u) / PREFIX_THREADS;
    const uint first = min(thread * perThread, binCount);
    const uint last = min(first + perThread, binCount);
    const uint localCount = last - first;

    // 既定の 4097 ビンではスレッドあたり最大 5 個なので、Bins[bin].y をレジスタへキャッシュして 3 回読みを防ぐ。
    uint cachedRaw[8];
    const bool useCache = localCount <= 8u;

    // 1) 生の個数の累積
    uint rawSum = 0u;
    for (uint i = 0u; i < localCount; ++i)
    {
        const uint count = Bins[first + i].y;
        if (useCache)
        {
            cachedRaw[i] = count;
        }
        rawSum += count;
    }
    const uint rawOffset = ExclusiveScan(rawSum, thread, 0u);

    // 2) クランプ済みの個数と、このスレッドのアクティブ（個数 > 0）なビン数
    uint activeLocal = 0u;
    uint running = rawOffset;
    for (uint i2 = 0u; i2 < localCount; ++i2)
    {
        const uint bin2 = first + i2;
        const uint count = useCache ? cachedRaw[i2] : Bins[bin2].y;
        const uint clamped = min(running + count, Capacity) - min(running, Capacity);
        activeLocal += clamped != 0u && SpecializedBin(bin2) < 0 ? 1u : 0u;
        running += count;
    }
    const uint activeOffset = ExclusiveScan(activeLocal, thread, 1u);

    // 3) 書き込み（以前と同じ並び・同じ値）
    running = rawOffset;
    uint active = activeOffset;
    for (uint i3 = 0u; i3 < localCount; ++i3)
    {
        const uint bin3 = first + i3;
        const uint raw = useCache ? cachedRaw[i3] : Bins[bin3].y;
        const uint offset = min(running, Capacity);
        const uint count = min(running + raw, Capacity) - offset;
        const int specialized = SpecializedBin(bin3);
        StoreBin(bin3, offset, count, specialized, active);
        running += raw;
    }
    if (thread == PREFIX_THREADS - 1u)
    {
        Counters.Store(0, active);
        Counters.Store(4, min(running, Capacity));
    }
}

[numthreads(64, 1, 1)] void Scatter(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= InputCount())
    {
        return;
    }
    const VisibleVirtualCluster record = InputClusters[id.x];
    const uint bin = MaterialBin(record.MaterialIndex);
    uint cursor = 0u;
    if (WaveActiveAllEqual(bin))
    {
        const uint waveCount = WaveActiveCountBits(true);
        uint waveBase = 0u;
        if (WaveIsFirstLane())
        {
            InterlockedAdd(Bins[bin].z, waveCount, waveBase);
        }
        cursor = WaveReadLaneFirst(waveBase) + WavePrefixCountBits(true);
    }
    else
    {
        InterlockedAdd(Bins[bin].z, 1u, cursor);
    }
    const uint2 binRange = Bins[bin].xy;
    const uint destination = binRange.x + cursor;
    if (cursor >= binRange.y || binRange.x >= Capacity || cursor >= Capacity - binRange.x)
    {
        uint unused;
        Counters.InterlockedAdd(24, 1u, unused);
        return;
    }
    SortedClusters[destination] = record;
}
