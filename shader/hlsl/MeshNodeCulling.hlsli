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

// 三角形ごとに頂点を 3 つ持つ（共有しない）mesh node 用の詰め直し（1 スレッド = 三角形 1 枚、最大 128 スレッド）。
// 残す三角形を三角形番号の順（決定的。描画順が変わらない）に詰め、出力の位置 slot と総数 total を返す。
// 群内の全スレッドが一様な制御フローで呼ぶこと（内部でバリアを使う）。wave の並びには依存しない
groupshared uint MeshNodeKeepMask[4];

void MeshNodeCompact(bool keep, uint lane, out uint slot, out uint total)
{
    if (lane < 4)
    {
        MeshNodeKeepMask[lane] = 0;
    }
    GroupMemoryBarrierWithGroupSync();
    if (keep)
    {
        InterlockedOr(MeshNodeKeepMask[lane >> 5], 1u << (lane & 31u));
    }
    GroupMemoryBarrierWithGroupSync();
    const uint word = lane >> 5;
    const uint below = (1u << (lane & 31u)) - 1u;
    slot = countbits(MeshNodeKeepMask[word] & below);
    total = 0;
    [unroll] for (uint index = 0; index < 4; ++index)
    {
        const uint bits = countbits(MeshNodeKeepMask[index]);
        slot += index < word ? bits : 0u;
        total += bits;
    }
}
#endif
