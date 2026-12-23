// 排他的な累積和。1 スレッドが 256 要素の塊を受け持つ。
//   Mode 0：塊の合計を Totals へ書く
//   Mode 1：塊の先頭（Bases）から累積和を書く。Bases が無い段では 0 から始める
StructuredBuffer<uint> Values : register(t0);
StructuredBuffer<uint> Bases : register(t1);
RWStructuredBuffer<uint> Output : register(u0);

cbuffer Constants : register(b0)
{
    uint Count, Mode, HasBases, FirstBlock;
};

[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    uint block = id.x + FirstBlock;
    uint begin = block * 256u;
    if (begin >= Count)
        return;
    uint end = min(begin + 256u, Count);
    uint sum = Mode != 0u && HasBases != 0u ? Bases[block] : 0u;
    for (uint i = begin; i < end; ++i)
    {
        uint value = Values[i];
        if (Mode != 0u)
            Output[i] = sum;
        sum += value;
    }
    if (Mode == 0u)
        Output[block] = sum;
}
