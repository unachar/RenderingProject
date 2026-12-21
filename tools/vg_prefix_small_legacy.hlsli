// Test-only baseline: full 1024-thread pair of scans before the small-table path.
#define PREFIX_THREADS 1024
groupshared uint gs_WaveTotals[256];

uint ExclusiveScan(uint value, uint thread)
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
        gs_WaveTotals[waveIndex] = waveSum;
    }
    GroupMemoryBarrierWithGroupSync();

    if (waveIndex == 0u)
    {
        const uint lane = WaveGetLaneIndex();
        uint carry = 0u;
        for (uint base = 0u; base < waveCount; base += laneCount)
        {
            const uint idx = base + lane;
            const uint waveVal = idx < waveCount ? gs_WaveTotals[idx] : 0u;
            const uint localPrefix = WavePrefixSum(waveVal);
            if (idx < waveCount)
            {
                gs_WaveTotals[idx] = carry + localPrefix;
            }
            carry += WaveActiveSum(waveVal);
        }
    }
    GroupMemoryBarrierWithGroupSync();

    const uint exclusive = gs_WaveTotals[waveIndex] + wavePrefix;
    // 次のスキャンが共有メモリを再利用する前に、全レーンが読み取りを終える必要がある。
    GroupMemoryBarrierWithGroupSync();
    return exclusive;
}

[numthreads(PREFIX_THREADS, 1, 1)] void Prefix(uint thread : SV_GroupIndex)
{
    const uint binCount = ExactMaterialBins + 1u;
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
    const uint rawOffset = ExclusiveScan(rawSum, thread);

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
    const uint activeOffset = ExclusiveScan(activeLocal, thread);

    // 3) 書き込み（以前と同じ並び・同じ値）
    running = rawOffset;
    uint active = activeOffset;
    for (uint i3 = 0u; i3 < localCount; ++i3)
    {
        const uint bin3 = first + i3;
        const uint raw = useCache ? cachedRaw[i3] : Bins[bin3].y;
        const uint offset = min(running, Capacity);
        const uint count = min(running + raw, Capacity) - offset;
        Bins[bin3] = uint4(offset, count, 0u, bin3 < ExactMaterialBins ? bin3 : 0xffffffffu);
        const int specialized = SpecializedBin(bin3);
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
        running += raw;
    }
    if (thread == PREFIX_THREADS - 1u)
    {
        Counters.Store(0, active);
        Counters.Store(4, min(running, Capacity));
    }
}
