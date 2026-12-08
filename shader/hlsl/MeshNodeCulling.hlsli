#ifndef MESH_NODE_CULLING_HLSLI
#define MESH_NODE_CULLING_HLSLI
// =====================================================================================================
// Work Graph の mesh node（ラスタノード）で使う三角形単位のカリング
//  ・視錐台：3 頂点ともクリップ空間の同じ平面（左右上下）の外側にある
//  ・背面：固定機能が背面を捨てる PSO（CULL_BACK・時計回りが表）だけ。MESH_NODE_CULL_BACK = 1 で有効
//  ・微小三角形：画素の中心（標本点）を 1 つも覆わない（境界ボックスが画素の中心を含まない）
// どれも固定機能でも描かれない三角形だけを捨てる（見た目は変わらない）。頂点属性の出力とラスタライザーの
// 三角形セットアップを減らすのが目的。近平面をまたぐ三角形（w <= 0 の頂点がある）は固定機能に任せる。
// viewport は描画先の大きさ（画素）。0 なら微小三角形の判定をしない
// =====================================================================================================
#ifndef MESH_NODE_CULL_BACK
#define MESH_NODE_CULL_BACK 0
#endif

// 背面（または真横）を向くか。クリップ座標 (x, y, w) の行列式の符号は、透視投影ではビュー空間の
// dot(cross(b - a, c - a), a)（カメラが面のどちら側か）と同じ符号になる（w <= 0 の頂点があっても正しい）。
// 正射影では画面上の向き（2D の面積）になる。時計回りが表（FrontCounterClockwise = FALSE）
bool MeshNodeBackFacing(float4 a, float4 b, float4 c)
{
    return determinant(float3x3(a.xyw, b.xyw, c.xyw)) >= 0.0f;
}

bool MeshNodeTriangleCulled(float4 a, float4 b, float4 c, float2 viewport, bool cullBack)
{
    if (cullBack && MeshNodeBackFacing(a, b, c))
    {
        return true;
    }
    if ((a.x < -a.w && b.x < -b.w && c.x < -c.w) || (a.x > a.w && b.x > b.w && c.x > c.w) ||
        (a.y < -a.w && b.y < -b.w && c.y < -c.w) || (a.y > a.w && b.y > b.w && c.y > c.w))
    {
        return true;
    }
    if (!(a.w > 0.0f && b.w > 0.0f && c.w > 0.0f))
    {
        return false;
    }
    const float2 pa = a.xy / a.w;
    const float2 pb = b.xy / b.w;
    const float2 pc = c.xy / c.w;
    if (viewport.x > 1.0f && viewport.y > 1.0f)
    {
        // 画素座標（画素の中心は k + 0.5）。ラスタライザーのサブピクセル精度（1/256）より広い余裕を取る。
        // round() は偶数丸めのため境界で外れることがあるので、厳密に [low, high] に k + 0.5 が無いか判定する。
        const float2 sa = float2(pa.x * 0.5f + 0.5f, 0.5f - pa.y * 0.5f) * viewport;
        const float2 sb = float2(pb.x * 0.5f + 0.5f, 0.5f - pb.y * 0.5f) * viewport;
        const float2 sc = float2(pc.x * 0.5f + 0.5f, 0.5f - pc.y * 0.5f) * viewport;
        const float2 low = min(sa, min(sb, sc)) - 1.0f / 64.0f;
        const float2 high = max(sa, max(sb, sc)) + 1.0f / 64.0f;
        if (any(ceil(low - 0.5f) > floor(high - 0.5f)))
        {
            return true;
        }
    }
    return false;
}

// 三角形または可視レコードの詰め直し（1 スレッド = 1 項目、最大 128 スレッド）。
// 残す項目をスレッド番号の順（決定的。描画順が変わらない）に詰め、出力の位置 slot と総数 total を返す。
// 群内の全スレッドが一様な制御フローで呼ぶこと。Wave 組み込み命令で共有メモリへのアトミック競合を排除する。
groupshared uint MeshNodeWaveCounts[16];
groupshared uint MeshNodeSlotMask[3];

void MeshNodeCompactGroup(bool keep, uint lane, uint groupThreads, out uint slot, out uint total)
{
    const uint laneCount = WaveGetLaneCount();
    const uint waveCount = (groupThreads + laneCount - 1u) / laneCount;
    const uint localSlot = WavePrefixCountBits(keep);
    const uint waveTotal = WaveActiveCountBits(keep);
    if (waveCount <= 1u)
    {
        slot = localSlot;
        total = waveTotal;
        return;
    }
    const uint waveIndex = lane / laneCount;
    if (WaveIsFirstLane())
    {
        MeshNodeWaveCounts[waveIndex] = waveTotal;
    }
    GroupMemoryBarrierWithGroupSync();
    uint prefix = 0u;
    total = 0u;
    for (uint wave = 0u; wave < waveCount; ++wave)
    {
        const uint count = MeshNodeWaveCounts[wave];
        if (wave < waveIndex)
        {
            prefix += count;
        }
        total += count;
    }
    slot = prefix + localSlot;
    // ループ内で連続呼び出しされても次回の書き込みが読み取りを追い越さないように同期する。
    GroupMemoryBarrierWithGroupSync();
}

void MeshNodeCompact(bool keep, uint lane, out uint slot, out uint total)
{
    MeshNodeCompactGroup(keep, lane, 128u, slot, total);
}

// グループ内で実際に存在するマテリアル区画（0..95）のビットマスクを収集する。
// 専用 PSO が複数ある場合でも、存在する区画だけ詰め直しループを回せば済む。
void MeshNodeGatherActiveSlots(bool active, uint slot, uint lane, out uint3 mask)
{
    if (lane < 3u)
    {
        MeshNodeSlotMask[lane] = 0u;
    }
    GroupMemoryBarrierWithGroupSync();
    const uint word = slot >> 5u;
    const uint bit = active ? (1u << (slot & 31u)) : 0u;
    const uint mask0 = WaveActiveBitOr(word == 0u ? bit : 0u);
    const uint mask1 = WaveActiveBitOr(word == 1u ? bit : 0u);
    const uint mask2 = WaveActiveBitOr(word == 2u ? bit : 0u);
    if (WaveIsFirstLane())
    {
        if (mask0 != 0u)
        {
            InterlockedOr(MeshNodeSlotMask[0], mask0);
        }
        if (mask1 != 0u)
        {
            InterlockedOr(MeshNodeSlotMask[1], mask1);
        }
        if (mask2 != 0u)
        {
            InterlockedOr(MeshNodeSlotMask[2], mask2);
        }
    }
    GroupMemoryBarrierWithGroupSync();
    mask = uint3(MeshNodeSlotMask[0], MeshNodeSlotMask[1], MeshNodeSlotMask[2]);
}
#endif
