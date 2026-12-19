#include "PlanetFieldSplatDraw.hlsli"

// Opaque visibility/material diagnostic. Render over the existing surface with
// its matching depth test, hardware depth writes and no blending. No manual
// depth bias: a nearer opaque mesh must continue to hide these samples.
float4 main(PlanetFieldSplatVertex input) : SV_Target0
{
    clip(1.0 - dot(input.disc, input.disc));
    // Diagnostic RGB encodes the low 24 bits of the ID, not physical albedo.
    const uint m = input.material;
    const uint3 rgb = uint3(m, m >> 8, m >> 16) & 255u;
    return float4(float3(rgb) / 255.0, 1.0);
}
