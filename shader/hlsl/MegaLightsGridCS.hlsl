// =============================================================================================
// MegaLights M1 : クラスター（フロクセル）ライトグリッドの構築
//   1. ClearCounters  : 使用量カウンタを 0 に
//   2. TileSliceMask  : 16px タイルごとに「ジオメトリが存在するスライス」の 32bit マスク
//   3. CoarseCull     : 粗セル（4x4 タイル × 4 スライス）ごとに全ライトを判定 → 粗リスト
//   4. FineCull       : 細セル（1 タイル × 1 スライス）ごとに粗リストだけを判定 → 細リスト
//   ・ジオメトリが無いセルは判定しない（深度による 2.5D カリング）
//   ・セル内のライトはインデックス昇順（並びが決定論的になり、加算順も毎フレーム同じ）
//   ・ライトのオクルージョン：不透明面がある細セルに入ったライトを LightVisibleBits に立てる（CPU が読み戻して、
//     見えている面に届かないライトをシャドウマップ・定数バッファの割り当てから外す）
//   実行時に DXC（cs_6_5）でコンパイルする。.vcxproj への追加は不要。
// =============================================================================================
#define MEGALIGHTS_CB_REGISTER b0
#include "MegaLightsCommon.hlsli"

#define ML_MAX_LIGHTS 4096u
#if defined(USE_SM610_LARGE_GSM)
// SM 6.10 Variable GroupShared Memory: [GroupSharedLimit(49152)] により 32KB 上限を超えて
// 最大 2048 ライトの球・ID をグループ共有メモリに常駐させ、2 周目の VRAM 再読み込みとバリアを省く。
#define ML_FINE_CHUNK 2048u
#else
#define ML_FINE_CHUNK 256u
#endif

Texture2D<float> SceneDepth : register(t0);
StructuredBuffer<MegaLightData> Lights : register(t1);

RWStructuredBuffer<uint2> TileSliceMasks
    : register(u0); // x: 判定するスライス（フォグ・半透明用に手前も含む）, y: 不透明面のあるスライス
RWStructuredBuffer<uint2> CoarseCells : register(u1);
RWStructuredBuffer<uint> CoarseIndices : register(u2);
RWStructuredBuffer<uint2> FineCells : register(u3);
RWStructuredBuffer<uint> FineIndices : register(u4);
RWByteAddressBuffer Counters
    : register(u5); // 0: 粗の使用数, 4: 細の使用数, 8: あふれたセル数, 12: セル内の最大ライト数
RWByteAddressBuffer LightVisibleBits : register(u6); // 4096 bit：見えている不透明面に届くライト

uint CoarseCellIndex(uint3 coarse)
{
    return (coarse.z * MLScreen.w + coarse.y) * MLScreen.z + coarse.x;
}

[numthreads(128, 1, 1)] void ClearCounters(uint groupIndex : SV_GroupIndex) {
    if (groupIndex == 0u)
    {
        Counters.Store4(0, uint4(0u, 0u, 0u, 0u));
    }
    LightVisibleBits.Store(groupIndex * 4u, 0u);
}

// --------------------------------------------------------------------------------------------
groupshared uint gs_TileMask;
groupshared uint gs_GeometryMask;

[numthreads(16, 16, 1)] void TileSliceMask(uint3 groupId : SV_GroupID, uint3 pixel : SV_DispatchThreadID,
                                           uint groupIndex : SV_GroupIndex) {
    if (groupIndex == 0u)
    {
        gs_TileMask = 0u;
        gs_GeometryMask = 0u;
    }
    GroupMemoryBarrierWithGroupSync();
    const bool volumetric = (MLGrid.w & ML_GRID_VOLUMETRIC) != 0u;
    uint localTileMask = 0u;
    uint localGeometryMask = 0u;
    if (all(pixel.xy < MLScreen.xy))
    {
        float depth = SceneDepth.Load(int3(pixel.xy, 0));
        if (volumetric && !MLIsGeometryDepth(depth))
        {
            // M6：空のピクセルはフォグが全スライスで見える
            localTileMask = 0xffffffffu;
        }
        else if (MLIsGeometryDepth(depth))
        {
            // ライティング側と同じ式でスライスを求め、境界の丸め誤差に備えて隣のスライスも立てる
            float viewZ = MLViewZFromDepth(depth);
            uint slice = MLSliceFromViewZ(viewZ);
            uint sliceLow = MLSliceFromViewZ(viewZ * 0.999f);
            uint sliceHigh = MLSliceFromViewZ(viewZ * 1.001f);
            uint first = min(slice, sliceLow);
            uint last = max(slice, sliceHigh);
            localGeometryMask = ((2u << (last - first)) - 1u) << first;
            // M6（フォグ用）：カメラから面までのスライスはすべてフォグとして見える
            if (volumetric)
            {
                first = 0u;
            }
            if (last >= 31u && first == 0u)
            {
                localTileMask = 0xffffffffu;
            }
            else
            {
                localTileMask = ((2u << (last - first)) - 1u) << first;
            }
        }
    }
    // 256 スレッド全員の共有メモリアトミック衝突を避けるため、ウェーブ内で集約してから代表レーンのみ OR する。
    const uint waveTileMask = WaveActiveBitOr(localTileMask);
    const uint waveGeometryMask = WaveActiveBitOr(localGeometryMask);
    if (WaveIsFirstLane())
    {
        if (waveTileMask != 0u)
        {
            InterlockedOr(gs_TileMask, waveTileMask);
        }
        if (waveGeometryMask != 0u)
        {
            InterlockedOr(gs_GeometryMask, waveGeometryMask);
        }
    }
    GroupMemoryBarrierWithGroupSync();
    if (groupIndex == 0u)
    {
        TileSliceMasks[groupId.y * MLGrid.x + groupId.x] = uint2(gs_TileMask, gs_GeometryMask);
    }
}

// --------------------------------------------------------------------------------------------
groupshared uint gs_CoarseMask;
groupshared uint gs_HitBits[2];
#if defined(USE_SM610)
groupshared uint gs_HitPair[2][2];
#endif
groupshared uint gs_ListCount;
groupshared uint gs_ListOffset;
groupshared uint gs_List[ML_MAX_LIGHTS];

[numthreads(64, 1, 1)] void CoarseCull(uint3 coarse : SV_GroupID, uint groupIndex : SV_GroupIndex) {
    if (groupIndex == 0u)
    {
        gs_CoarseMask = 0u;
        gs_ListCount = 0u;
    }
    GroupMemoryBarrierWithGroupSync();
    if (groupIndex < ML_COARSE_TILES * ML_COARSE_TILES)
    {
        uint2 tile = coarse.xy * ML_COARSE_TILES + uint2(groupIndex % ML_COARSE_TILES, groupIndex / ML_COARSE_TILES);
        if (all(tile < MLGrid.xy))
        {
            InterlockedOr(gs_CoarseMask, TileSliceMasks[tile.y * MLGrid.x + tile.x].x);
        }
    }
    GroupMemoryBarrierWithGroupSync();

    const uint coarseIndex = CoarseCellIndex(coarse);
    const uint sliceBits = (gs_CoarseMask >> (coarse.z * ML_COARSE_SLICES)) & ((1u << ML_COARSE_SLICES) - 1u);
    if (sliceBits == 0u)
    {
        if (groupIndex == 0u)
        {
            CoarseCells[coarseIndex] = uint2(0u, 0u);
        }
        return;
    }

    // ジオメトリのあるスライスだけに絞った範囲で判定する
    const uint sliceMin = coarse.z * ML_COARSE_SLICES + firstbitlow(sliceBits);
    const uint sliceMax = coarse.z * ML_COARSE_SLICES + firstbithigh(sliceBits);
    const uint2 tileMin = coarse.xy * ML_COARSE_TILES;
    const uint2 tileMax = min(tileMin + (ML_COARSE_TILES - 1u), MLGrid.xy - 1u);
    float3 boundsMin, boundsMax;
    MLCellBounds(tileMin, tileMax, sliceMin, sliceMax, boundsMin, boundsMax);

    // 個数は全レーンで同じ。ローカルに保持することで、64 ライトの各まとまりで必要だった
    // レーン 0 の共有値更新と追加のバリアをなくす。
    uint listCount = 0u;
    const uint lightCount = min(MLCounts.x, ML_MAX_LIGHTS);
    // ウェーブサイズはグループ内で一様。64 スレッドが 1 ウェーブに収まる GPU（wave64 以上）では、
    // WaveActiveBallot だけで 64 ビットの命中マスクが得られるため、ループ内のバリアとアトミックが不要になる。
    const uint laneCount = WaveGetLaneCount();
#if defined(USE_SM610)
    uint parity = 0u;
#endif
    for (uint base = 0u; base < lightCount; base += 64u)
    {
        const uint lightIndex = base + groupIndex;
        bool hit = false;
        if (lightIndex < lightCount)
        {
            hit = MLSphereIntersectsAabb(MLLightViewSphere(Lights[lightIndex]), boundsMin, boundsMax);
        }
        uint low, high;
        if (laneCount >= 64u)
        {
            const uint4 ballot = WaveActiveBallot(hit);
            low = ballot.x;
            high = ballot.y;
        }
#if defined(USE_SM610)
        else if (laneCount == 32u)
        {
            // SM 6.10: 2 ウェーブ（wave32）の投票結果を GetGroupWaveIndex() で共有メモリへ置く。
            // 2 面バッファにして、クリア用と読み出し後用のバリアを省く（バリアは 3 回 → 1 回）。
            const uint4 ballot = WaveActiveBallot(hit);
            if (WaveIsFirstLane())
            {
                gs_HitPair[parity][GetGroupWaveIndex()] = ballot.x;
            }
            GroupMemoryBarrierWithGroupSync();
            low = gs_HitPair[parity][0];
            high = gs_HitPair[parity][1];
            parity ^= 1u;
        }
#endif
        else
        {
            if (groupIndex < 2u)
            {
                gs_HitBits[groupIndex] = 0u;
            }
            GroupMemoryBarrierWithGroupSync();
            if (hit)
            {
                InterlockedOr(gs_HitBits[groupIndex >> 5u], 1u << (groupIndex & 31u));
            }
            GroupMemoryBarrierWithGroupSync();
            low = gs_HitBits[0];
            high = gs_HitBits[1];
            // 後続の gs_List 書き込みと次周回の gs_HitBits クリアが競合しないよう、読み出し後に同期する。
            GroupMemoryBarrierWithGroupSync();
        }
        if (hit)
        {
            // インデックス昇順に詰める（アトミックの到着順に依存しない）
            const uint rank = groupIndex < 32u ? countbits(low & ((1u << groupIndex) - 1u))
                                               : countbits(low) + countbits(high & ((1u << (groupIndex - 32u)) - 1u));
            gs_List[listCount + rank] = lightIndex;
        }
        listCount += countbits(low) + countbits(high);
    }

    if (groupIndex == 0u)
    {
        const uint count = listCount;
        uint offset = 0u;
        uint stored = 0u;
        if (count > 0u)
        {
            Counters.InterlockedAdd(0, count, offset);
            const uint capacity = MLCounts.w;
            stored = offset >= capacity ? 0u : min(count, capacity - offset);
            if (stored < count)
            {
                uint ignored;
                Counters.InterlockedAdd(8, 1u, ignored);
            }
        }
        gs_ListOffset = offset;
        gs_ListCount = stored;
        CoarseCells[coarseIndex] = uint2(offset, stored);
    }
    GroupMemoryBarrierWithGroupSync();
    for (uint k = groupIndex; k < gs_ListCount; k += 64u)
    {
        CoarseIndices[gs_ListOffset + k] = gs_List[k];
    }
}

// --------------------------------------------------------------------------------------------
// 粗セル 1 つ = 4x4 タイル × 4 スライス = 64 細セル = 64 スレッド
groupshared float4 gs_Spheres[ML_FINE_CHUNK];
groupshared uint gs_Ids[ML_FINE_CHUNK];
groupshared uint gs_Visible[ML_MAX_LIGHTS / 32u];

#if defined(USE_SM610_LARGE_GSM)
[GroupSharedLimit(49152)]
#endif
[numthreads(64, 1, 1)] void FineCull(uint3 coarse : SV_GroupID, uint groupIndex : SV_GroupIndex) {
    const uint2 coarseCell = CoarseCells[CoarseCellIndex(coarse)];
    const uint2 tile = coarse.xy * ML_COARSE_TILES +
                       uint2(groupIndex % ML_COARSE_TILES, (groupIndex / ML_COARSE_TILES) % ML_COARSE_TILES);
    const uint slice = coarse.z * ML_COARSE_SLICES + groupIndex / (ML_COARSE_TILES * ML_COARSE_TILES);
    const bool valid = all(tile < MLGrid.xy) && slice < MLGrid.z;
    // 親セルはグループ全体で共通。空でも前フレームの子セルは必ず無効化する。
    if (coarseCell.y == 0u)
    {
        if (valid)
        {
            FineCells[MLCellIndex(tile, slice)] = uint2(0u, 0u);
        }
        return;
    }

    // 非空なら必ず 1 回はチャンクをロードするので、その同期で初期化も確定する。
    for (uint clearWord = groupIndex; clearWord < ML_MAX_LIGHTS / 32u; clearWord += 64u)
    {
        gs_Visible[clearWord] = 0u;
    }
    bool occupied = false;
    bool geometry = false;
    if (valid)
    {
        const uint2 masks = TileSliceMasks[tile.y * MLGrid.x + tile.x];
        occupied = ((masks.x >> slice) & 1u) != 0u;
        geometry = ((masks.y >> slice) & 1u) != 0u;
    }
    float3 boundsMin = 0.0f;
    float3 boundsMax = 0.0f;
    if (occupied)
    {
        MLCellBounds(tile, tile, slice, slice, boundsMin, boundsMax);
    }

    // 1 周目：数える（粗セルのライト数が 256 以下ならヒットマスクをレジスタに保持し、2 周目の交差判定を省く）
    const bool cacheHitsInMask = coarseCell.y <= 256u;
    // キャッシュ時は必ず 1 チャンク。参照される語は下のループで全ビットを代入する。
    uint hitMask[8];
    uint count = 0u;
    for (uint base = 0u; base < coarseCell.y; base += ML_FINE_CHUNK)
    {
        const uint chunk = min(ML_FINE_CHUNK, coarseCell.y - base);
        for (uint load = groupIndex; load < chunk; load += 64u)
        {
            const uint id = CoarseIndices[coarseCell.x + base + load];
            gs_Ids[load] = id;
            gs_Spheres[load] = MLLightViewSphere(Lights[id]);
        }
        GroupMemoryBarrierWithGroupSync();
        // 32 ライトごとにヒットを 1 語にまとめる。ビットの位置はライト ID ではなくチャンク内の順序。
        for (uint word = 0u; word * 32u < chunk; ++word)
        {
            const uint first = word * 32u;
            const uint tests = min(32u, chunk - first);
            uint hits = 0u;
            if (occupied)
            {
                for (uint bit = 0u; bit < tests; ++bit)
                {
                    hits |= MLSphereIntersectsAabb(gs_Spheres[first + bit], boundsMin, boundsMax) ? (1u << bit) : 0u;
                }
            }
            count += countbits(hits);
            if (cacheHitsInMask)
            {
                hitMask[word] = hits;
            }
            // 霧専用セルは候補に残すが、可視ライトの集約には不透明面だけを使う。
            const uint visible = WaveActiveBitOr(geometry ? hits : 0u);
            if (WaveIsFirstLane())
            {
                uint bits = visible;
                while (bits != 0u)
                {
                    const uint bit = firstbitlow(bits);
                    bits &= bits - 1u;
                    const uint id = gs_Ids[first + bit];
                    InterlockedOr(gs_Visible[id >> 5u], 1u << (id & 31u));
                }
            }
        }
        GroupMemoryBarrierWithGroupSync();
    }

    // グローバルカウンタの確保をウェーブ単位でまとめて発行し、アトミック競合を削減する。
    const uint waveTotal = WaveActiveSum(count);
    const uint waveMax = WaveActiveMax(count);
    uint waveOffset = 0u;
    if (waveTotal > 0u && WaveIsFirstLane())
    {
        Counters.InterlockedAdd(4, waveTotal, waveOffset);
        uint ignoredMax;
        Counters.InterlockedMax(12, waveMax, ignoredMax);
    }
    waveOffset = WaveReadLaneFirst(waveOffset);

    uint offset = 0u;
    uint stored = 0u;
    bool overflowed = false;
    if (count > 0u)
    {
        offset = waveOffset + WavePrefixSum(count);
        const uint capacity = MLCounts.z;
        if (offset < capacity)
        {
            stored = min(count, capacity - offset);
        }
        overflowed = stored < count;
    }
    const uint waveOverflows = WaveActiveCountBits(overflowed);
    if (waveOverflows > 0u && WaveIsFirstLane())
    {
        uint ignoredOverflow;
        Counters.InterlockedAdd(8, waveOverflows, ignoredOverflow);
    }

    // 2 周目：書く（粗リストの順 = インデックス昇順）
    // 粗セル全体が 256 ライト以下なら 1 周目のヒットマスクから即座に書き出し、球×AABB 判定を再実行しない。
    uint written = 0u;
    if (cacheHitsInMask)
    {
        if (occupied && stored > 0u)
        {
            const uint maskWords = (coarseCell.y + 31u) >> 5u;
            for (uint word = 0u; word < maskWords && written < stored; ++word)
            {
                uint bits = hitMask[word];
                while (bits != 0u && written < stored)
                {
                    const uint bit = firstbitlow(bits);
                    bits &= bits - 1u;
                    FineIndices[offset + written] = gs_Ids[(word << 5u) + bit];
                    ++written;
                }
            }
        }
    }
    else if (coarseCell.y <= ML_FINE_CHUNK)
    {
        if (occupied && stored > 0u)
        {
            for (uint k = 0u; k < coarseCell.y && written < stored; ++k)
            {
                if (MLSphereIntersectsAabb(gs_Spheres[k], boundsMin, boundsMax))
                {
                    FineIndices[offset + written] = gs_Ids[k];
                    ++written;
                }
            }
        }
    }
    else
    {
        for (uint base2 = 0u; base2 < coarseCell.y; base2 += ML_FINE_CHUNK)
        {
            const uint chunk = min(ML_FINE_CHUNK, coarseCell.y - base2);
            for (uint load = groupIndex; load < chunk; load += 64u)
            {
                const uint id = CoarseIndices[coarseCell.x + base2 + load];
                gs_Ids[load] = id;
                gs_Spheres[load] = MLLightViewSphere(Lights[id]);
            }
            GroupMemoryBarrierWithGroupSync();
            if (occupied)
            {
                for (uint k = 0u; k < chunk && written < stored; ++k)
                {
                    if (MLSphereIntersectsAabb(gs_Spheres[k], boundsMin, boundsMax))
                    {
                        FineIndices[offset + written] = gs_Ids[k];
                        ++written;
                    }
                }
            }
            GroupMemoryBarrierWithGroupSync();
        }
    }

    if (valid)
    {
        FineCells[MLCellIndex(tile, slice)] = uint2(offset, stored);
    }
    // このグループで見えたライトをまとめて書き出す（アトミックは語ごとに 1 回）
    // gs_Visible への全書き込みは 1 回目の最終チャンク末尾で同期済み。
    for (uint word = groupIndex; word < ML_MAX_LIGHTS / 32u; word += 64u)
    {
        const uint bits = gs_Visible[word];
        if (bits != 0u)
        {
            LightVisibleBits.InterlockedOr(word * 4u, bits);
        }
    }
}
