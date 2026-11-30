// =====================================================================================================
// マテリアルごとの専用 PSO（MaterialGraphSpecialization）のための振り分け
//  GPU 駆動 / メッシュレットは、全マテリアルの描画コマンド（可視メッシュレット）を 1 本の列で作る。
//  以前は専用 PSO のあるマテリアルごとに同じ列をもう一度描き、形状シェーダーで捨てていた（頂点処理が重複）。
//  ここで列をマテリアルの「区画」に振り分け、各区画を自分の PSO で 1 回だけ描く。
//   区画 0 = 汎用（従来のシェーダー）、区画 n = n 番目の専用 PSO
//   Table[GPU マテリアル番号] = 区画（範囲外 = 0）
//  ・Commands：GPU 駆動の DrawIndexed コマンド（24 バイト）。区画ごとに固定の領域（Capacity 件）へ詰める
//  ・Meshlet*：可視メッシュレット（uint2：インスタンス, メッシュレット）。数える → 区画の先頭を決める → 詰める。
//    区画ごとのレコード（MeshletMS の Statistics と同じ並び：+4 件数、+8 先頭）と DispatchMesh 引数も書く
// =====================================================================================================
#include "GpuSceneCommon.hlsli"

ByteAddressBuffer Input : register(t0);      // コマンド / 可視メッシュレット
ByteAddressBuffer InputCount : register(t1); // 件数（CountOffset の uint）
ByteAddressBuffer Instances : register(t2);  // GPUInstanceData
ByteAddressBuffer Table : register(t3);      // GPU マテリアル番号 → 区画
RWByteAddressBuffer Output : register(u0);
RWByteAddressBuffer Counters : register(u1);

cbuffer PartitionParameters : register(b0)
{
    uint Capacity;    // 入力の最大件数（Commands：区画 1 つの大きさ）
    uint Segments;    // 区画数（汎用を含む。最大 64）
    uint TableSize;   // Table の要素数
    uint CountOffset; // InputCount の件数の位置（バイト）
};

// Counters の配置（バイト）。C++ の MaterialGraphSpecialization::Partition* と一致させる
#define PARTITION_COUNTS 0u     // 区画ごとの件数（uint × 64）
#define PARTITION_CURSORS 256u  // 書き込み位置（uint × 64）
#define PARTITION_RECORDS 512u  // メッシュレットの区画レコード（uint4 × 64）
#define PARTITION_ARGUMENTS 1536u // DispatchMesh 引数（uint3 × 64）

uint SegmentOf(uint instance)
{
    const uint material = Instances.Load(instance * GPU_SCENE_INSTANCE_STRIDE + GPU_SCENE_INSTANCE_MATERIAL_OFFSET);
    const uint segment = material < TableSize ? Table.Load(material * 4u) : 0u;
    return segment < Segments ? segment : 0u;
}

[numthreads(64, 1, 1)] void ClearCS(uint3 id : SV_DispatchThreadID)
{
    if (id.x < 64u)
    {
        Counters.Store(PARTITION_COUNTS + id.x * 4u, 0u);
        Counters.Store(PARTITION_CURSORS + id.x * 4u, 0u);
    }
}

[numthreads(64, 1, 1)] void CommandsCS(uint3 id : SV_DispatchThreadID)
{
    const uint count = min(InputCount.Load(CountOffset), Capacity);
    if (id.x >= count)
    {
        return;
    }
    const uint address = id.x * 24u;
    const uint3 first = Input.Load3(address);
    const uint3 second = Input.Load3(address + 12u);
    const uint segment = SegmentOf(first.x);
    uint slot;
    Counters.InterlockedAdd(PARTITION_COUNTS + segment * 4u, 1u, slot);
    if (slot < Capacity)
    {
        const uint target = (segment * Capacity + slot) * 24u;
        Output.Store3(target, first);
        Output.Store3(target + 12u, second);
    }
}

[numthreads(64, 1, 1)] void MeshletCountCS(uint3 id : SV_DispatchThreadID)
{
    const uint count = min(InputCount.Load(CountOffset), Capacity);
    if (id.x >= count)
    {
        return;
    }
    const uint segment = SegmentOf(Input.Load(id.x * 8u));
    Counters.InterlockedAdd(PARTITION_COUNTS + segment * 4u, 1u);
}

[numthreads(1, 1, 1)] void MeshletPrefixCS(uint3 id : SV_DispatchThreadID)
{
    uint base = 0u;
    for (uint segment = 0u; segment < Segments; ++segment)
    {
        const uint count = Counters.Load(PARTITION_COUNTS + segment * 4u);
        Counters.Store(PARTITION_CURSORS + segment * 4u, base);
        Counters.Store4(PARTITION_RECORDS + segment * 16u, uint4(0u, count, base, 0u));
        const uint x = min(count, 65535u);
        Counters.Store3(PARTITION_ARGUMENTS + segment * 12u,
                        count != 0u ? uint3(x, (count + x - 1u) / x, 1u) : uint3(0u, 0u, 0u));
        base += count;
    }
}

[numthreads(64, 1, 1)] void MeshletScatterCS(uint3 id : SV_DispatchThreadID)
{
    const uint count = min(InputCount.Load(CountOffset), Capacity);
    if (id.x >= count)
    {
        return;
    }
    const uint2 item = Input.Load2(id.x * 8u);
    const uint segment = SegmentOf(item.x);
    uint slot;
    Counters.InterlockedAdd(PARTITION_CURSORS + segment * 4u, 1u, slot);
    Output.Store2(slot * 8u, item);
}
