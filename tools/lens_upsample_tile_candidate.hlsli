// Software A/B candidate only; not part of the engine shader or build.
// The 2x2 reconstruction footprints of an 8x8 group span at most 6x6
// half-resolution texels (including the one-texel lower/upper borders).
// Keep all four weighted taps; only their immutable input fetches are shared.
groupshared float LensTileDepth[36];
groupshared float4 LensTileColor[36];
[numthreads(8, 8, 1)] void UpsampleLens(uint3 id : SV_DispatchThreadID, uint3 group : SV_GroupID,
                                        uint3 lane : SV_GroupThreadID) {
    const int2 tileOrigin = int2(group.xy * 4u) - 1;
    const int2 halfSize = int2(HalfWidth, HalfHeight);
    const int2 source = tileOrigin + int2(lane.xy);
    if (all(lane.xy < 6u) && all(source >= 0) && all(source < halfSize))
    {
        uint2 full = min(uint2(source) * 2 + 1, uint2(Extent.xy) - 1);
        const uint slot = lane.y * 6u + lane.x;
        LensTileDepth[slot] = SceneDepth[full];
        LensTileColor[slot] = HalfHasDof != 0 ? HalfDofInput.Load(int3(source, 0))
                                             : HalfResolveInput.Load(int3(source, 0));
    }
    // Partial groups must also fill/synchronize before inactive output lanes exit.
    GroupMemoryBarrierWithGroupSync();
    if (any(id.xy >= uint2(Extent.xy)))
    {
        return;
    }
    float depth = SceneDepth[id.xy];
    // In tile coordinates floor((id - 1) / 2) is (lane + 1) / 2.
    // Clamp each axis once; odd full pixels land exactly on a source texel.
    const int2 base = int2((lane.xy + 1u) >> 1u);
    const int2 lo = max(base, -tileOrigin);
    const int2 hi = min(base + 1, halfSize - 1 - tileOrigin);
    const uint2 columns = uint2(lo.x, hi.x);
    const uint2 rows = uint2(lo.y, hi.y) * 6u;
    const float2 fraction = float2(1u - (lane.xy & 1u)) * 0.5f;
    float4 sum = 0;
    float weights = 0;
    [unroll] for (uint y = 0; y < 2; ++y)
    {
        [unroll] for (uint x = 0; x < 2; ++x)
        {
            const uint tap = rows[y] + columns[x];
            float geometry = exp2(-abs(LensTileDepth[tap] - depth) / max(2e-5, abs(depth) * .02));
            float2 spatial = lerp(1 - fraction, fraction, float2(x, y));
            float weight = spatial.x * spatial.y * geometry;
            float4 color = LensTileColor[tap];
            sum += color * weight;
            weights += weight;
        }
    }
    float4 full = PostA.Load(int3(id.xy, 0));
    full.rgb *= CurrentExposure(id.xy, full.rgb);
    float motion = Features.z != 0 ? length(SceneVelocity[id.xy].zw * Extent.xy * MotionBlurParams.x) : 0;
    float coc = HalfHasDof != 0 ? CircleOfConfusion((id.xy + .5) / Extent.xy, depth) : 0;
    float blend = saturate(max(motion, coc) - .5);
    PostBOut[id.xy] = weights > 1e-5 ? lerp(full, sum / weights, blend) : full;
}
