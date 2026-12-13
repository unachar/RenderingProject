// Compile main as cs_6_0. Bind the same sample SRV / request UAV as the renderer,
// a root constant at b0 (Pass = 0 or 1), and 256 bytes at u0. Run once before
// NoiseCacheCS merge and once after. Each uint4.w must be 1 (or 3 for a cache hit).
#include "../shader/hlsl/ProceduralTexture.hlsli"

cbuffer TestFrame : register(b0) { uint Pass; };
RWByteAddressBuffer Result : register(u0);

[numthreads(8, 1, 1)]
void main(uint lane : SV_GroupIndex)
{
    ProceduralTexture::Parameters p = (ProceduralTexture::Parameters)0;
    p.Kind = ProceduralTexture::TextureFractalNoise;
    p.Fractal = lane == 4 ? TextureNoise::FractalBillow : TextureNoise::FractalFBm;
    p.BasisType = lane == 5 ? TextureNoise::BasisWorley : TextureNoise::BasisValue;
    p.Seed = 77;
    p.Frequency = 8;
    p.Lacunarity = 2;
    p.Gain = 0.5;
    p.Octaves = 4;
    p.Contrast = 1;
    p.ColorA = 0;
    p.ColorB = 0.5;
    p.ColorC = 1;
    p.Padding1 = lane == 2 ? 17u : 0u; // Only this lane requests a tile.
    const float2 uv = float2(-0.125, 0.375); // An exact tile vertex at level -3.
    float2 footprint = float2(0.13, 0.02);
    if (lane == 0) footprint.x = 0;
    if (lane == 1) footprint = 0.001.xx;
    if (lane == 6) footprint = footprint.yx;
    if (lane == 7) footprint.x = asfloat(0x7fc00000u);

    float3 cached;
    const bool hit = ProceduralTexture::FindCachedColor(p, uv, footprint, cached);
    const float baseline = ProceduralTexture::Scalar(p, uv);
    const float visible = ProceduralTexture::CachedColor(p, uv, footprint).x;
    const float secondary = ProceduralTexture::CachedColorReadOnly(p, uv, footprint).x;
    const bool filtered = lane == 2 || lane == 3 || lane == 6;
    const float expected = filtered ? 0.5f : baseline;
    const bool ok = abs(visible - expected) < 1e-5f && abs(secondary - expected) < 1e-5f &&
                    (!filtered || abs(baseline - 0.5f) > 1e-4f) && hit == (lane == 2 && Pass == 1);
    Result.Store4((Pass * 8 + lane) * 16, uint4(asuint(baseline), asuint(visible), asuint(secondary),
                                                (ok ? 1u : 0u) | (hit ? 2u : 0u)));
}

