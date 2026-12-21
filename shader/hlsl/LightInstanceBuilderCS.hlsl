struct LightInstanceInput
{
    uint4 TileBounds;
    uint4 Metadata;
};

StructuredBuffer<LightInstanceInput> Instances : register(t0);
RWStructuredBuffer<uint> TileLightIndices : register(u0);
RWStructuredBuffer<uint> VolumetricLightIndices : register(u1);
RWByteAddressBuffer VolumetricCounter : register(u2);

cbuffer BuilderConstants : register(b0)
{
    uint LightCount;
    uint TileCountX;
    uint TileCountY;
    uint SlotsPerTile;
    uint BuildMode;
    uint MaximumVolumetricLights;
    uint TileStride;
    uint Padding;
};

groupshared LightInstanceInput g_Instances[160];

void TryTileLight(uint light, uint2 tile, uint maxSlots, uint tileBase,
                  inout uint written, inout uint physicalCount, inout uint decalCount)
{
    LightInstanceInput instance = g_Instances[light];
    uint slotBegin = instance.Metadata.y;
    uint slotEnd = min(instance.Metadata.z, maxSlots);
    if (slotBegin >= slotEnd)
    {
        return;
    }
    if (any(tile < instance.TileBounds.xy) || any(tile > instance.TileBounds.zw))
    {
        return;
    }
    uint categoryBudget = slotEnd - slotBegin;
    if (slotBegin == 0u)
    {
        if (physicalCount >= categoryBudget)
        {
            return;
        }
        ++physicalCount;
    }
    else
    {
        if (decalCount >= categoryBudget)
        {
            return;
        }
        ++decalCount;
    }
    // 各スレッドは自身のタイルだけを書く。選択順のまま出力して一時配列と再走査を省く。
    TileLightIndices[tileBase + written] = instance.Metadata.x;
    ++written;
}

[numthreads(64, 1, 1)] void main(uint3 dispatchThreadId : SV_DispatchThreadID, uint3 groupId : SV_GroupID) {
    uint index = dispatchThreadId.x;
    uint tileElementCount = TileCountX * TileCountY * TileStride;
    if (BuildMode == 0u)
    {
        if (index < tileElementCount)
        {
            TileLightIndices[index] = 0xffffffffu;
        }
        if (index < MaximumVolumetricLights)
        {
            VolumetricLightIndices[index] = 0xffffffffu;
        }
        if (index == 0u)
        {
            VolumetricCounter.Store(0, 0u);
        }
        return;
    }

    // BuildMode 1：タイル単位で構築する（1 スレッド = 1 タイル）。
    // 以前は 1 スレッド = 1 ライトで、ライトが覆う全タイルを 1 スレッドが直列に埋めていた。
    // 太陽などの画面全体を覆うライトは FHD（16px タイル）で 8,160 タイルを 1 スレッドが処理するため、
    // 解像度に比例して 1.6ms 以上かかっていた。タイル単位なら全タイルが並列に動き、
    // ライトの優先順（配列の順）でスロットが埋まるので結果も毎フレーム決定的になる（アトミック不要）。
    // ライトの入力（最大 160 個）は groupshared に一度だけ読み込んで全スレッドで共有する。
    const uint tileCount = TileCountX * TileCountY;
    // フォグ一覧は最初のグループのみが担当。面に書けるライトがなければ、
    // 他のグループは番兵だけ記入し、ライト一覧の転送・グループ同期を省く。
    if (groupId.x != 0u && (SlotsPerTile == 0u || LightCount == 0u))
    {
        if (index < tileCount && TileStride != 0u)
        {
            TileLightIndices[index * TileStride] = 0xffffffffu;
        }
        return;
    }
    uint groupIndex = dispatchThreadId.x & 63u;
    uint lightCount = min(LightCount, 160u);
    for (uint load = groupIndex; load < lightCount; load += 64u)
    {
        g_Instances[load] = Instances[load];
    }
    GroupMemoryBarrierWithGroupSync();

    // ボリューメトリック対象のライト一覧：先頭スレッドが優先順に詰める（最大 160 回の軽いループ）。
    if (index == 0u)
    {
        uint written = 0u;
        for (uint light = 0u; light < lightCount && written < MaximumVolumetricLights; ++light)
        {
            if (g_Instances[light].Metadata.w != 0u)
            {
                VolumetricLightIndices[written++] = g_Instances[light].Metadata.x;
            }
        }
        for (uint rest = written; rest < MaximumVolumetricLights; ++rest)
        {
            VolumetricLightIndices[rest] = 0xffffffffu;
        }
        VolumetricCounter.Store(0, written);
    }

    if (index >= tileCount)
    {
        return;
    }
    uint2 tile = uint2(index % TileCountX, index / TileCountX);
    const uint maxSlots = min(TileStride, 8u);
    // CPU が求めた上限は探索の終了判定だけに使う。デカール枠の終端は物理枠の後ろにある。
    const uint writeLimit = min(SlotsPerTile, maxSlots);
    const uint tileBase = index * TileStride;
    uint written = 0u;
    uint physicalCount = 0u;
    uint decalCount = 0u;
    // 物理ライトとデカールライトをそれぞれ予算上限まで先頭から連続配置し、空き先頭に番兵 0xffffffffu を書く。
    // これによりシェーダー側は番兵で即 break でき、不要スロットへの VRAM 書き込みも省ける。
#if defined(LIGHT_GRID_BANDS)
    // Two conservative bitsets, in the same 32-byte layout as Instances. Intersect
    // them and visit set bits in ascending order: priority and category budgets stay exact.
    const LightInstanceInput xBand = Instances[160u + tile.x * 32u / TileCountX];
    const LightInstanceInput yBand = Instances[192u + tile.y * 32u / TileCountY];
    const uint4 candidates = xBand.TileBounds & yBand.TileBounds;
    const uint lastWord = xBand.Metadata.x & yBand.Metadata.x;
    [loop] for (uint word = 0u; word < (lightCount + 31u) / 32u && written < writeLimit; ++word)
    {
        uint mask = word == 4u ? lastWord : candidates[word & 3u];
        [loop] while (mask != 0u && written < writeLimit)
        {
            uint light = word * 32u + (uint)firstbitlow(mask);
            mask &= mask - 1u;
            TryTileLight(light, tile, maxSlots, tileBase, written, physicalCount, decalCount);
        }
    }
#else
    [loop] for (uint light = 0u; light < lightCount; ++light)
    {
        if (written >= writeLimit) break;
        TryTileLight(light, tile, maxSlots, tileBase, written, physicalCount, decalCount);
    }
#endif
    if (written < TileStride)
    {
        TileLightIndices[tileBase + written] = 0xffffffffu;
    }
}

