// Work Graph の mesh node 検証用シェーダー（Agility SDK 1.715.0-preview）。
//   MeshNodeSeed : broadcasting ノード。CPU から 1 レコードを受け取り、タイルごとのレコードを mesh ノードへ送る。
//   MeshNodeTile : mesh ノード。レコード 1 つにつき三角形 1 枚を出力する。
//   TilePS       : ピクセルシェーダー（lib ターゲットとは別に ps_6_0 でコンパイルする）。
// ノード側は lib_6_9（MESHNODE_LIB 定義）、ピクセルシェーダー側は ps_6_0 でコンパイルする。

cbuffer MeshNodeParams : register(b0)
{
    float Time;
    float Aspect;
    uint Columns;
    uint Rows;
};

struct SeedRecord
{
    uint Count;
};

struct TileRecord
{
    uint2 Cell;
};

struct MeshVertex
{
    float4 Position : SV_Position;
    float3 Color : COLOR0;
};

#ifdef MESHNODE_LIB

static const uint kMaxTiles = 64;

[Shader("node")]
[NodeLaunch("broadcasting")]
[NodeDispatchGrid(1, 1, 1)]
[NumThreads(kMaxTiles, 1, 1)]
[NodeId("MeshNodeSeed", 0)]
void MeshNodeSeed(DispatchNodeInputRecord<SeedRecord> seed, uint index : SV_GroupIndex,
                  [MaxRecords(kMaxTiles)] [NodeId("MeshNodeTile", 0)] NodeOutput<TileRecord> tiles)
{
    const uint count = min(seed.Get().Count, kMaxTiles);
    const bool active = index < count;
    ThreadNodeOutputRecords<TileRecord> record = tiles.GetThreadNodeOutputRecords(active ? 1 : 0);
    if (active)
    {
        const uint columns = max(Columns, 1u);
        record.Get().Cell = uint2(index % columns, index / columns);
    }
    record.OutputComplete();
}

float3 HueColor(float hue)
{
    const float3 rgb = saturate(abs(frac(hue + float3(0.0, 2.0 / 3.0, 1.0 / 3.0)) * 6.0 - 3.0) - 1.0);
    return rgb;
}

[Shader("node")]
[NodeLaunch("mesh")]
[NodeDispatchGrid(1, 1, 1)]
[NumThreads(3, 1, 1)]
[OutputTopology("triangle")]
[NodeId("MeshNodeTile", 0)]
void MeshNodeTile(uint threadId : SV_GroupThreadID, DispatchNodeInputRecord<TileRecord> input,
                  out indices uint3 triangles[1], out vertices MeshVertex vertices[3])
{
    SetMeshOutputCounts(3, 1);

    const TileRecord tile = input.Get();
    const float2 cellSize = float2(2.0 / max(Columns, 1u), 2.0 / max(Rows, 1u));
    const float2 center = (float2(tile.Cell) + 0.5) * cellSize - 1.0;
    const uint tileIndex = tile.Cell.y * max(Columns, 1u) + tile.Cell.x;

    const float angle = Time + tileIndex * 0.35 + threadId * 2.0943951;
    const float radius = min(cellSize.x, cellSize.y) * 0.4;
    float2 offset = float2(cos(angle), sin(angle)) * radius;
    offset.x /= max(Aspect, 0.001);

    MeshVertex vertex;
    vertex.Position = float4(center + offset, 0.0, 1.0);
    vertex.Color = HueColor(frac(tileIndex * 0.07 + threadId * 0.12));
    vertices[threadId] = vertex;

    if (threadId == 0)
    {
        triangles[0] = uint3(0, 1, 2);
    }
}

// ピクセルシェーダーをライブラリに含めるバリアント（別ライブラリで渡す方式が受理されない場合のフォールバック）。
#ifdef MESHNODE_PS_IN_LIB
[Shader("pixel")]
float4 TilePS(MeshVertex input) : SV_Target
{
    return float4(input.Color, 1.0);
}
#endif

#else

float4 TilePS(MeshVertex input) : SV_Target
{
    return float4(input.Color, 1.0);
}

#endif
