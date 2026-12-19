// Procedural spacetime Gaussian in chunk-relative metres and epoch-relative seconds.
// For D=diag(spatialSigma^2), a=sigmaT^2, v=velocity, the joint covariance is
// [ D + a*v*v^T, a*v ; a*v^T, a ]. Its slice at t has covariance D and mean
// center + v*(t-timeCenter). Keep the temporal marginal as a peak-extinction
// multiplier, not as view opacity; no projection, blending or unit conversion here.
struct SpacetimeGaussian
{
    float4 CenterRel_TimeRel;
    float4 Velocity_SigmaT;
    float4 SpatialSigma_Extinction;
    float4 Color;
};
struct GaussianSlice
{
    float4 Center_WeightedExtinction;
    float4 ConditionalSigma;
    float4 Color;
};

cbuffer SliceRequest : register(b0)
{
    float TimeRelative;
    uint RecordCount;
    uint2 Padding;
};
StructuredBuffer<SpacetimeGaussian> Gaussians : register(t0);
RWStructuredBuffer<GaussianSlice> Slices : register(u0);

// Bit tests also reject nonfinite inputs under ordinary optimized compilation.
bool Finite1(float v) { return (asuint(v) & 0x7fffffffu) < 0x7f800000u; }
bool Finite3(float3 v) { return all((asuint(v) & 0x7fffffffu) < 0x7f800000u); }

GaussianSlice SliceAt(SpacetimeGaussian g, float t)
{
    const GaussianSlice empty = (GaussianSlice)0;
    const float st = g.Velocity_SigmaT.w;
    const float3 sx = g.SpatialSigma_Extinction.xyz;
    const float peak = g.SpatialSigma_Extinction.w;
    if (!Finite1(t) || !Finite1(g.CenterRel_TimeRel.w) || !Finite3(g.CenterRel_TimeRel.xyz) ||
        !Finite1(st) || st <= 0 || !Finite3(sx) || any(sx <= 0) || !Finite1(peak) || peak <= 0 ||
        !Finite3(g.Velocity_SigmaT.xyz) || !Finite3(g.Color.rgb) || any(g.Color.rgb < 0))
        return empty;

    const float dt = t - g.CenterRel_TimeRel.w;
    const float z = abs(dt / st);
    if (!Finite1(z) || z >= 4.0) return empty;

    // C1 taper over [3,4] sigma. The factored form remains nonnegative near 4.
    const float q = saturate(4.0 - z);
    const float extinction = peak * exp(-0.5 * z * z) * (q * q * (3.0 - 2.0 * q));
    const float3 center = g.CenterRel_TimeRel.xyz + g.Velocity_SigmaT.xyz * dt;
    if (!Finite3(center) || !Finite1(extinction) || extinction <= 0) return empty;

    GaussianSlice o;
    o.Center_WeightedExtinction = float4(center, extinction);
    o.ConditionalSigma = float4(sx, 0);
    o.Color = float4(g.Color.rgb, 0);
    return o;
}

// Active prefix = min(requested count, both bound capacities, 65536).
// Invalid/inactive records inside that prefix produce zeros; all tail bytes
// remain untouched. The consumer must not draw stale slots outside the prefix.
[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    if (id.y != 0 || id.z != 0) return;
    uint inputCount, inputStride, outputCount, outputStride;
    Gaussians.GetDimensions(inputCount, inputStride);
    Slices.GetDimensions(outputCount, outputStride);
    if (inputStride != 64u || outputStride != 48u ||
        id.x >= min(min(RecordCount, 65536u), min(inputCount, outputCount))) return;
    Slices[id.x] = SliceAt(Gaussians[id.x], TimeRelative);
}
