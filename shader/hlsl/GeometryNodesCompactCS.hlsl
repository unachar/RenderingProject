// 残すと決めた要素だけを、累積和の位置へ詰める（1 要素は float4 が 5 本）
StructuredBuffer<uint> Keep : register(t0);
StructuredBuffer<uint> Offsets : register(t1);
StructuredBuffer<float4> Source : register(t2);
RWStructuredBuffer<float4> Target : register(u0);

cbuffer Constants : register(b0)
{
    uint Count, First, Pad0, Pad1;
};

[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    uint i = id.x + First;
    if (i >= Count || Keep[i] == 0u)
        return;
    for (uint k = 0u; k < 5u; ++k)
        Target[Offsets[i] * 5u + k] = Source[i * 5u + k];
}
