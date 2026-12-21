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
    uint IrregularMips; // one bit per destination mip inside a single 8x8 tail group
};

groupshared float s_DepthTile[8][8];
// Keep producer stores disjoint from other waves' source reads within each stage.
groupshared float s_HalfTile[4][4];

float ReadTile(bool halfTile, uint2 coord)
{
    return halfTile ? s_HalfTile[coord.y][coord.x] : s_DepthTile[coord.y][coord.x];
}

float ReduceTile(bool halfTile, uint2 pixel, uint2 sourceExtent, bool irregular)
{
    const uint2 first = pixel * 2u;
    if (!irregular)
    {
        const float d00 = ReadTile(halfTile, first);
        const float d10 = ReadTile(halfTile, first + uint2(1, 0));
        const float d01 = ReadTile(halfTile, first + uint2(0, 1));
        const float d11 = ReadTile(halfTile, first + uint2(1, 1));
        return min(min(d00, d10), min(d01, d11));
    }

    // Match Mode 0's overlapping 2/3-texel footprint (or 1 texel along a thin axis).
    const uint2 end = min(first + 2u + (sourceExtent & 1u), sourceExtent);
    float depth = 1.0f;
    [loop] for (uint y = first.y; y < end.y; ++y)
    {
        [loop] for (uint x = first.x; x < end.x; ++x)
        {
            depth = min(depth, ReadTile(halfTile, uint2(x, y)));
        }
    }
    return depth;
}

// The first reduction samples the SRV. Later stages read disjoint ping-pong LDS tiles.
[numthreads(8, 8, 1)]
void main(uint3 groupId : SV_GroupID, uint3 groupThreadId : SV_GroupThreadID, uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const uint2 pixel = dispatchThreadId.xy;

    float depth = 1.0f;
    if (all(pixel < DestinationExtent))
    {
        const uint2 first = pixel * 2u;
        if (Mode == 0u)
        {
            // For N -> floor(N/2), the rational footprint starts at 2*i and spans
            // three texels for odd N, two for even N. Clamp a 1 -> 1 axis to one.
            const uint2 end = min(first + 2u + (SourceExtent & 1u), SourceExtent);
            [loop] for (uint y = first.y; y < end.y; ++y)
            {
                [loop] for (uint x = first.x; x < end.x; ++x)
                {
                    depth = min(depth, SourceDepth.Load(int3(x, y, SourceMip)));
                }
            }
        }
        else
        {
            const float d00 = SourceDepth.Load(int3(first, SourceMip));
            const float d10 = SourceDepth.Load(int3(first + uint2(1u, 0u), SourceMip));
            const float d01 = SourceDepth.Load(int3(first + uint2(0u, 1u), SourceMip));
            const float d11 = SourceDepth.Load(int3(first + uint2(1u, 1u), SourceMip));
            depth = min(min(d00, d10), min(d01, d11));
        }
        Destination0[pixel] = depth;
    }

    if (BatchMips > 1u)
    {
        const uint localX = groupThreadId.x;
        const uint localY = groupThreadId.y;
        s_DepthTile[localY][localX] = depth;
        GroupMemoryBarrierWithGroupSync();

        if (localX < 4u && localY < 4u)
        {
            const float reduced = ReduceTile(false, groupThreadId.xy, DestinationExtent, (IrregularMips & 2u) != 0);
            const uint2 mip1Pixel = groupId.xy * 4u + uint2(localX, localY);
            const uint2 mip1Extent = max(DestinationExtent >> 1u, 1u);

            if (all(mip1Pixel < mip1Extent))
            {
                Destination1[mip1Pixel] = reduced;
            }
            s_HalfTile[localY][localX] = reduced;
        }

        if (BatchMips > 2u)
        {
            GroupMemoryBarrierWithGroupSync();

            if (localX < 2u && localY < 2u)
            {
                const uint2 sourceExtent = max(DestinationExtent >> 1u, 1u);
                const float reduced = ReduceTile(true, groupThreadId.xy, sourceExtent, (IrregularMips & 4u) != 0);
                const uint2 mip2Pixel = groupId.xy * 2u + uint2(localX, localY);
                const uint2 mip2Extent = max(DestinationExtent >> 2u, 1u);

                if (all(mip2Pixel < mip2Extent))
                {
                    Destination2[mip2Pixel] = reduced;
                }
                s_DepthTile[localY][localX] = reduced;
            }

            if (BatchMips > 3u)
            {
                GroupMemoryBarrierWithGroupSync();

                if (localX == 0u && localY == 0u)
                {
                    const uint2 sourceExtent = max(DestinationExtent >> 2u, 1u);
                    const float reduced = ReduceTile(false, uint2(0, 0), sourceExtent, (IrregularMips & 8u) != 0);
                    const uint2 mip3Pixel = groupId.xy;
                    const uint2 mip3Extent = max(DestinationExtent >> 3u, 1u);

                    if (all(mip3Pixel < mip3Extent))
                    {
                        Destination3[mip3Pixel] = reduced;
                    }
                }
            }
        }
    }
}
