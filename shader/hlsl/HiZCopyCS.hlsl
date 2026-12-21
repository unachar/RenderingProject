Texture2D<float> SourceDepth : register(t0);
RWTexture2D<float> Destination0 : register(u0);
RWTexture2D<float> Destination1 : register(u1);
RWTexture2D<float> Destination2 : register(u2);
RWTexture2D<float> Destination3 : register(u3);

cbuffer HiZConstants : register(b0)
{
    uint2 DestinationExtent;
    uint2 SourceExtent;
    uint SourceMip;
    uint Mode;
    uint BatchMips;
    uint Padding;
};

// One lane owns a 2x2 source quad. The copy and first reduction never spill
// through group memory; higher levels still use a barrier between each writer
// and reader. Dispatch footprint is unchanged at 16x16 source pixels.
groupshared float s_Mip1[8][8];
groupshared float s_Mip2[4][4];

float CopyPixel(uint2 p)
{
    if (all(p < DestinationExtent))
    {
        float d = SourceDepth.Load(int3(p, 0));
        Destination0[p] = d;
        return d;
    }
    return 1.0f;
}

[numthreads(8, 8, 1)]
void main(uint3 group : SV_GroupID, uint3 local : SV_GroupThreadID, uint3 tid : SV_DispatchThreadID)
{
    const uint2 pixel = tid.xy * 2u;
    const float d00 = CopyPixel(pixel);
    const float d10 = CopyPixel(pixel + uint2(1u, 0u));
    const float d01 = CopyPixel(pixel + uint2(0u, 1u));
    const float d11 = CopyPixel(pixel + uint2(1u, 1u));
    if (BatchMips <= 1u) return;

    const float mip1 = min(min(d00, d10), min(d01, d11));
    if (all(tid.xy < (DestinationExtent >> 1u))) Destination1[tid.xy] = mip1;
    if (BatchMips <= 2u) return;
    s_Mip1[local.y][local.x] = mip1;
    GroupMemoryBarrierWithGroupSync();

    if (all(local.xy < 4u))
    {
        const uint2 p = local.xy * 2u;
        const float mip2 = min(min(s_Mip1[p.y][p.x], s_Mip1[p.y][p.x+1u]),
                               min(s_Mip1[p.y+1u][p.x], s_Mip1[p.y+1u][p.x+1u]));
        const uint2 outPixel = group.xy*4u + local.xy;
        if (all(outPixel < (DestinationExtent >> 2u))) Destination2[outPixel] = mip2;
        s_Mip2[local.y][local.x] = mip2;
    }
    if (BatchMips <= 3u) return;
    GroupMemoryBarrierWithGroupSync();

    if (all(local.xy < 2u))
    {
        const uint2 p = local.xy * 2u;
        const float mip3 = min(min(s_Mip2[p.y][p.x], s_Mip2[p.y][p.x+1u]),
                               min(s_Mip2[p.y+1u][p.x], s_Mip2[p.y+1u][p.x+1u]));
        const uint2 outPixel = group.xy*2u + local.xy;
        if (all(outPixel < (DestinationExtent >> 3u))) Destination3[outPixel] = mip3;
    }
}
