#if !defined(RP_SSGI_LOCAL_ORDER)
Texture2DArray<float> DeinterleavedDepth : register(t0);
Texture2DArray<float4> DeinterleavedNormal : register(t1);
RWStructuredBuffer<uint> RayOrder : register(u0);

cbuffer ScreenSpaceConstants : register(b0)
{
    float4x4 InvViewProjection;
    uint2 FullExtent;
    uint2 DeinterleavedExtent;
    float4 EffectParams;
    uint4 FeatureFlags;
};

#else
// The group consumes its own sorted lane IDs before it exits.
groupshared uint LocalRayOrder[64];
#endif

groupshared uint BinCounts[16];
groupshared uint BinOffsets[16];

uint Part1By1(uint x)
{
    x &= 0x000000ffu;
    x = (x | (x << 4u)) & 0x00000f0fu;
    x = (x | (x << 2u)) & 0x00003333u;
    x = (x | (x << 1u)) & 0x00005555u;
    return x;
}

uint Morton2D(uint2 value)
{
    return Part1By1(value.x) | (Part1By1(value.y) << 1u);
}

float2 OctEncode(float3 n)
{
    n /= max(abs(n.x) + abs(n.y) + abs(n.z), 1.0e-5f);
    float2 oct = n.xy;
    if (n.z < 0.0f)
    {
        float2 signOct = float2(oct.x >= 0.0f ? 1.0f : -1.0f, oct.y >= 0.0f ? 1.0f : -1.0f);
        oct = (1.0f - abs(oct.yx)) * signOct;
    }
    return oct * 0.5f + 0.5f;
}

// The runtime loader requests a distinct entry so old HLSL cannot masquerade as a tiled shader.
#if defined(RP_TILED_DISPATCH)
#define RAY_BINNING_ENTRY main2D
#else
#define RAY_BINNING_ENTRY main
#endif
#if defined(RP_SSGI_LOCAL_ORDER)
void BuildLocalRayOrder(uint2 tile, uint lane)
{
#else
[numthreads(64, 1, 1)] void RAY_BINNING_ENTRY(uint3 groupId : SV_GroupID, uint lane : SV_GroupIndex) {
    uint tilesX = (FullExtent.x + 7u) / 8u;
    uint tileIndex = groupId.y * tilesX + groupId.x;
    uint2 tile = uint2(tileIndex % tilesX, tileIndex / tilesX);
#endif
    uint2 local = uint2(lane & 7u, lane >> 3u);
    uint2 pixel = tile * 8u + local;

#if !defined(RP_SSGI_LOCAL_ORDER)
    if (FeatureFlags.x == 0u)
    {
        RayOrder[tileIndex * 64u + lane] = all(pixel < FullExtent) ? (pixel.y * FullExtent.x + pixel.x) : 0xffffffffu;
        return;
    }
#endif

    if (lane < 16u)
    {
        BinCounts[lane] = 0u;
        BinOffsets[lane] = 0u;
    }
    GroupMemoryBarrierWithGroupSync();

    bool valid = all(pixel < FullExtent);
    uint bin = 0u;
    uint rank = 0u;
    if (valid)
    {
#if defined(RP_SSGI_SOURCE_GEOMETRY)
        float3 normal = normalize(SsgiFullNormal.Load(int3(pixel, 0)).xyz * 2.0f - 1.0f);
        float depth = SsgiFullDepth.Load(int3(pixel, 0));
#else
        uint slice = (pixel.x & 3u) | ((pixel.y & 3u) << 2u);
        uint2 dePixel = pixel >> 2u;
        float3 normal = normalize(DeinterleavedNormal.Load(int4(dePixel, slice, 0)).xyz * 2.0f - 1.0f);
        float depth = DeinterleavedDepth.Load(int4(dePixel, slice, 0));
#endif
        float hash = frac(dot(float2(pixel), float2(0.06711056f, 0.00583715f)) + depth * 7.13f);
        float angle = hash * 6.28318530718f;
        float3 tangent = normalize(abs(normal.y) < 0.98f ? cross(float3(0.0f, 1.0f, 0.0f), normal)
                                                         : cross(float3(1.0f, 0.0f, 0.0f), normal));
        float3 bitangent = cross(normal, tangent);
        float3 ray = normalize(normal * 0.55f + tangent * cos(angle) + bitangent * sin(angle));
        uint2 oct = min((uint2)(saturate(OctEncode(ray)) * 15.0f), 15u);
        bin = (Morton2D(oct) ^ ((uint)(depth * 65535.0f) >> 6u)) & 15u;
        // This histogram increment also assigns a unique rank inside the bin.
        // RayOrder is only a schedule: shading and output addressing use pixel IDs.
        InterlockedAdd(BinCounts[bin], 1u, rank);
    }
    GroupMemoryBarrierWithGroupSync();

#if defined(USE_SM610)
    // SM 6.10: 先頭ウェーブ（GetGroupWaveIndex() == 0）の WavePrefixSum で
    // 16 ビンの累積オフセットを 1 ステップで計算する（WaveSize < 16 時は汎用パスへ退避）。
    if (GetGroupWaveIndex() == 0u && WaveGetLaneCount() >= 16u)
    {
        uint laneCountVal = lane < 16u ? BinCounts[lane] : 0u;
        uint prefix = WavePrefixSum(laneCountVal);
        if (lane < 16u)
        {
            BinOffsets[lane] = prefix;
        }
    }
    else if (WaveGetLaneCount() < 16u)
    {
        if (lane < 16u)
        {
            uint prefix = 0u;
            [unroll] for (uint i = 0u; i < 16u; ++i)
            {
                if (i < lane)
                {
                    prefix += BinCounts[i];
                }
            }
            BinOffsets[lane] = prefix;
        }
    }
#else
    if (lane < 16u)
    {
        uint prefix = 0u;
        [unroll] for (uint i = 0u; i < 16u; ++i)
        {
            if (i < lane)
            {
                prefix += BinCounts[i];
            }
        }
        BinOffsets[lane] = prefix;
    }
#endif
    GroupMemoryBarrierWithGroupSync();

    uint destination;
    if (valid)
    {
        destination = BinOffsets[bin] + rank;
    }
    else
    {
        // Valid lanes form a rectangle at a partial 8x8 tile edge. All padding
        // records are the same sentinel; rank the invalid lanes in row-major order.
        uint2 live = min(8u, FullExtent - tile * 8u);
        uint validBefore = min(local.y, live.y) * live.x + (local.y < live.y ? min(local.x, live.x) : 0u);
        destination = live.x * live.y + lane - validBefore;
    }
#if defined(RP_SSGI_LOCAL_ORDER)
    LocalRayOrder[destination] = valid ? lane : 0xffffffffu;
#else
    RayOrder[tileIndex * 64u + destination] = valid ? (pixel.y * FullExtent.x + pixel.x) : 0xffffffffu;
#endif
}
