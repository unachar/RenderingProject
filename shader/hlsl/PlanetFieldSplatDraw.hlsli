#ifndef PLANET_FIELD_SPLAT_DRAW_HLSLI
#define PLANET_FIELD_SPLAT_DRAW_HLSLI

struct PlanetFieldSplatVertex
{
    float4 position : SV_Position;
    // Ordinary perspective interpolation preserves the tangent-plane footprint.
    float2 disc : TEXCOORD0;
    nointerpolation uint material : TEXCOORD1;
};

#endif
