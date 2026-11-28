// 科学エンジンの GPU 輸送ソルバー：3 次元スカラー場の移流（セミラグランジュ）と拡散（陽解法）。
// CPU 側の参照実装（source/science/gpu/computesolver.cpp の TransportReference）と同じ式・同じ順序で計算する。
// 境界：x, z は周期、y は端の値を延長（移流）／勾配 0（拡散）。

cbuffer TransportConstants : register(b0)
{
    uint3 GridSize;
    uint Mode;           // 0 移流、1 拡散
    float TimeStep;      // s
    float CellMeters;    // m
    float Diffusivity;   // m²/s
    float Padding;
};

StructuredBuffer<float> Source : register(t0);
StructuredBuffer<float3> Velocity : register(t1); // セル中心の速度 [m/s]
RWStructuredBuffer<float> Destination : register(u0);

uint CellIndex(int3 cell)
{
    return (uint(cell.z) * GridSize.y + uint(cell.y)) * GridSize.x + uint(cell.x);
}

int3 WrapCell(int3 cell)
{
    int3 size = int3(GridSize);
    cell.x = (cell.x % size.x + size.x) % size.x;
    cell.z = (cell.z % size.z + size.z) % size.z;
    cell.y = clamp(cell.y, 0, size.y - 1);
    return cell;
}

float SampleSource(float3 position)
{
    float3 base = floor(position);
    float3 t = position - base;
    int3 cell = int3(base);
    float c000 = Source[CellIndex(WrapCell(cell + int3(0, 0, 0)))];
    float c100 = Source[CellIndex(WrapCell(cell + int3(1, 0, 0)))];
    float c010 = Source[CellIndex(WrapCell(cell + int3(0, 1, 0)))];
    float c110 = Source[CellIndex(WrapCell(cell + int3(1, 1, 0)))];
    float c001 = Source[CellIndex(WrapCell(cell + int3(0, 0, 1)))];
    float c101 = Source[CellIndex(WrapCell(cell + int3(1, 0, 1)))];
    float c011 = Source[CellIndex(WrapCell(cell + int3(0, 1, 1)))];
    float c111 = Source[CellIndex(WrapCell(cell + int3(1, 1, 1)))];
    float x00 = lerp(c000, c100, t.x);
    float x10 = lerp(c010, c110, t.x);
    float x01 = lerp(c001, c101, t.x);
    float x11 = lerp(c011, c111, t.x);
    return lerp(lerp(x00, x10, t.y), lerp(x01, x11, t.y), t.z);
}

[numthreads(4, 4, 4)]
void main(uint3 id : SV_DispatchThreadID)
{
    if (any(id >= GridSize))
    {
        return;
    }
    int3 cell = int3(id);
    uint index = CellIndex(cell);
    if (Mode == 0)
    {
        // 出発点をセル中心の速度で 1 段さかのぼる（格子座標、セル中心が整数）。
        float3 departure = float3(cell) - Velocity[index] * (TimeStep / CellMeters);
        departure.y = clamp(departure.y, 0.0, float(GridSize.y - 1));
        Destination[index] = SampleSource(departure);
        return;
    }
    float center = Source[index];
    float weight = Diffusivity * TimeStep / (CellMeters * CellMeters);
    float sum = 0;
    sum += Source[CellIndex(WrapCell(cell + int3(-1, 0, 0)))] - center;
    sum += Source[CellIndex(WrapCell(cell + int3(1, 0, 0)))] - center;
    sum += Source[CellIndex(WrapCell(cell + int3(0, 0, -1)))] - center;
    sum += Source[CellIndex(WrapCell(cell + int3(0, 0, 1)))] - center;
    // y の端は勾配 0（外側のセルを自分と同じ値とみなす）
    sum += Source[CellIndex(WrapCell(cell + int3(0, -1, 0)))] - center;
    sum += Source[CellIndex(WrapCell(cell + int3(0, 1, 0)))] - center;
    Destination[index] = center + weight * sum;
}
