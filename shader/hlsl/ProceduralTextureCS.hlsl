#include "ProceduralTexture.hlsli"

// Pixel-independent procedural work. Escape fractals retain the CPU double-precision path.
cbuffer TextureParameters : register(b0)
{
    ProceduralTexture::Parameters Params;
};

RWStructuredBuffer<float4> Generated : register(u0);
StructuredBuffer<float4> ImagePixels : register(t0);
RWByteAddressBuffer PreviewPixels : register(u1);
float HeightAt(int2 pixel)
{
    int2 wrapped = int2(TextureNoise::Wrap(pixel.x, Params.Width), TextureNoise::Wrap(pixel.y, Params.Height));
    return ImagePixels[wrapped.y * Params.Width + wrapped.x].x;
}

groupshared float TileHeights[10][10];

[numthreads(8, 8, 1)]
void Generate(uint3 thread : SV_DispatchThreadID)
{
    if (thread.x >= Params.Width || thread.y >= Params.Height)
    {
        return;
    }
    float value = 0.0f;
    if (Params.Kind == ProceduralTexture::TextureChecker)
    {
        // Integer cell addressing avoids reciprocal rounding at hard checker boundaries.
        const uint cellX = ((thread.x * 2u + 1u) * (uint) Params.BricksX) / (Params.Width * 2u);
        const uint cellY = ((thread.y * 2u + 1u) * (uint) Params.BricksX) / (Params.Height * 2u);
        value = saturate((((cellX + cellY) & 1u) - 0.5f) * Params.Contrast + 0.5f + Params.Bias);
    }
    else
    {
        value = ProceduralTexture::Scalar(Params, (thread.xy + 0.5f) / float2(Params.Width, Params.Height));
    }
    float3 color = value.xxx;
    if (Params.Output == ProceduralTexture::OutputColor)
    {
        color = ProceduralTexture::Color(Params, value);
    }
    Generated[thread.y * Params.Width + thread.x] = float4(color, 1.0f);
}

[numthreads(8, 8, 1)]
void Normals(uint3 thread : SV_DispatchThreadID, uint3 groupId : SV_GroupID, uint3 groupThreadId : SV_GroupThreadID,
             uint groupIndex : SV_GroupIndex)
{
    // 8x8 タイル + 1px の縁（計 100 テクセル）を LDS に協調ロードしてグローバル読み込みを 2.5 倍削減する。
    const int2 groupOrigin = int2(groupId.xy) * 8 - int2(1, 1);
    const uint tileY0 = groupIndex / 10u;
    const uint tileX0 = groupIndex - tileY0 * 10u;
    TileHeights[tileY0][tileX0] = HeightAt(groupOrigin + int2((int) tileX0, (int) tileY0));
    if (groupIndex < 36u)
    {
        const uint loadIndex1 = groupIndex + 64u;
        const uint tileY1 = loadIndex1 / 10u;
        const uint tileX1 = loadIndex1 - tileY1 * 10u;
        TileHeights[tileY1][tileX1] = HeightAt(groupOrigin + int2((int) tileX1, (int) tileY1));
    }
    GroupMemoryBarrierWithGroupSync();

    if (thread.x >= Params.Width || thread.y >= Params.Height)
    {
        return;
    }
    const uint tx = groupThreadId.x + 1u;
    const uint ty = groupThreadId.y + 1u;
    const float dx = (TileHeights[ty][tx + 1u] - TileHeights[ty][tx - 1u]) * Params.NormalStrength;
    const float dy = (TileHeights[ty + 1u][tx] - TileHeights[ty - 1u][tx]) * Params.NormalStrength;
    const float3 normal = normalize(float3(-dx, dy, 1.0f));
    Generated[thread.y * Params.Width + thread.x] = float4(normal * 0.5f + 0.5f, 1.0f);
}

float4 Pixel(int2 pixel)
{
    return ImagePixels[TextureNoise::Wrap(pixel.y, Params.Height) * Params.Width + TextureNoise::Wrap(pixel.x, Params.Width)];
}

[numthreads(8, 8, 1)]
void Preview(uint3 thread : SV_DispatchThreadID)
{
    if (thread.x >= Params.PreviewSize || thread.y >= Params.PreviewSize)
    {
        return;
    }
    const float invPreview = 1.0f / (float) Params.PreviewSize;
    const float2 uv = (thread.xy + 0.5f) * (invPreview * Params.Tiles);
    const float2 pixel = frac(uv) * float2(Params.Width, Params.Height) - 0.5f;
    const int2 start = (int2) floor(pixel);
    const float2 blend = frac(pixel);
    float3 color = lerp(lerp(Pixel(start), Pixel(start + int2(1, 0)), blend.x),
                        lerp(Pixel(start + int2(0, 1)), Pixel(start + int2(1, 1)), blend.x), blend.y).rgb;
    if (Params.Output == ProceduralTexture::OutputColor)
    {
        color = saturate(color);
        const float3 linearPart = color * 12.92f;
        const float3 gammaPart = 1.055f * pow(max(color, 1e-12f), 1.0f / 2.4f) - 0.055f;
        color = lerp(gammaPart, linearPart, step(color, 0.0031308f));
    }
    const uint3 packed = (uint3) (saturate(color) * 255.0f + 0.5f);
    const uint rowPitch = (Params.PreviewSize * 4u + 255u) & ~255u;
    PreviewPixels.Store(thread.y * rowPitch + thread.x * 4u, packed.x | (packed.y << 8u) | (packed.z << 16u) | 0xff000000u);
}
