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

groupshared float s_DepthTile[16][16];
// Ping-pong reductions: another wave may still be reading the source tile.
groupshared float s_HalfTile[8][8];

// Copies full-resolution depth into mip 0 and optionally generates up to 3 additional
// exact 2x2-reduced mips in groupshared memory to avoid intermediate VRAM round-trips.
[numthreads(16, 16, 1)]
void main(uint3 groupId : SV_GroupID, uint3 groupThreadId : SV_GroupThreadID, uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const uint2 pixel = dispatchThreadId.xy;
    float depth = 1.0f;

    if (all(pixel < DestinationExtent))
    {
        depth = SourceDepth.Load(int3(pixel, 0));
        Destination0[pixel] = depth;
    }

    if (BatchMips <= 1u)
    {
        return;
    }

    const uint localX = groupThreadId.x;
    const uint localY = groupThreadId.y;
    s_DepthTile[localY][localX] = depth;
    GroupMemoryBarrierWithGroupSync();

    if (localX < 8u && localY < 8u)
    {
        const uint childX = localX * 2u;
        const uint childY = localY * 2u;
        const float d00 = s_DepthTile[childY][childX];
        const float d10 = s_DepthTile[childY][childX + 1u];
        const float d01 = s_DepthTile[childY + 1u][childX];
        const float d11 = s_DepthTile[childY + 1u][childX + 1u];
        const float reduced = min(min(d00, d10), min(d01, d11));
        const uint2 mip1Pixel = groupId.xy * 8u + uint2(localX, localY);
        const uint2 mip1Extent = DestinationExtent >> 1u;

        if (all(mip1Pixel < mip1Extent))
        {
            Destination1[mip1Pixel] = reduced;
        }
        s_HalfTile[localY][localX] = reduced;
    }

    if (BatchMips <= 2u)
    {
        return;
    }

    GroupMemoryBarrierWithGroupSync();

    if (localX < 4u && localY < 4u)
    {
        const uint childX = localX * 2u;
        const uint childY = localY * 2u;
        const float d00 = s_HalfTile[childY][childX];
        const float d10 = s_HalfTile[childY][childX + 1u];
        const float d01 = s_HalfTile[childY + 1u][childX];
        const float d11 = s_HalfTile[childY + 1u][childX + 1u];
        const float reduced = min(min(d00, d10), min(d01, d11));
        const uint2 mip2Pixel = groupId.xy * 4u + uint2(localX, localY);
        const uint2 mip2Extent = DestinationExtent >> 2u;

        if (all(mip2Pixel < mip2Extent))
        {
            Destination2[mip2Pixel] = reduced;
        }
        s_DepthTile[localY][localX] = reduced;
    }

    if (BatchMips <= 3u)
    {
        return;
    }

    GroupMemoryBarrierWithGroupSync();

    if (localX < 2u && localY < 2u)
    {
        const uint childX = localX * 2u;
        const uint childY = localY * 2u;
        const float d00 = s_DepthTile[childY][childX];
        const float d10 = s_DepthTile[childY][childX + 1u];
        const float d01 = s_DepthTile[childY + 1u][childX];
        const float d11 = s_DepthTile[childY + 1u][childX + 1u];
        const float reduced = min(min(d00, d10), min(d01, d11));
        const uint2 mip3Pixel = groupId.xy * 2u + uint2(localX, localY);
        const uint2 mip3Extent = DestinationExtent >> 3u;

        if (all(mip3Pixel < mip3Extent))
        {
            Destination3[mip3Pixel] = reduced;
        }
    }
}
