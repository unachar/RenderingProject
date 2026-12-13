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

groupshared float s_DepthTile[8][8];
// Keep producer stores disjoint from other waves' source reads within each stage.
groupshared float s_HalfTile[4][4];

// Mode applies only to the first reduction; subsequent steps always halve exactly.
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
            const uint childX = localX * 2u;
            const uint childY = localY * 2u;
            const float d00 = s_DepthTile[childY][childX];
            const float d10 = s_DepthTile[childY][childX + 1u];
            const float d01 = s_DepthTile[childY + 1u][childX];
            const float d11 = s_DepthTile[childY + 1u][childX + 1u];
            const float reduced = min(min(d00, d10), min(d01, d11));
            const uint2 mip1Pixel = groupId.xy * 4u + uint2(localX, localY);
            const uint2 mip1Extent = DestinationExtent >> 1u;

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
                const uint childX = localX * 2u;
                const uint childY = localY * 2u;
                const float d00 = s_HalfTile[childY][childX];
                const float d10 = s_HalfTile[childY][childX + 1u];
                const float d01 = s_HalfTile[childY + 1u][childX];
                const float d11 = s_HalfTile[childY + 1u][childX + 1u];
                const float reduced = min(min(d00, d10), min(d01, d11));
                const uint2 mip2Pixel = groupId.xy * 2u + uint2(localX, localY);
                const uint2 mip2Extent = DestinationExtent >> 2u;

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
                    const float d00 = s_DepthTile[0][0];
                    const float d10 = s_DepthTile[0][1];
                    const float d01 = s_DepthTile[1][0];
                    const float d11 = s_DepthTile[1][1];
                    const float reduced = min(min(d00, d10), min(d01, d11));
                    const uint2 mip3Pixel = groupId.xy;
                    const uint2 mip3Extent = DestinationExtent >> 3u;

                    if (all(mip3Pixel < mip3Extent))
                    {
                        Destination3[mip3Pixel] = reduced;
                    }
                }
            }
        }
    }
}
