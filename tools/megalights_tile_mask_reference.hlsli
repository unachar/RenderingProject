// Frozen pre-optimization TileSliceMask entry for bitwise A/B.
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
