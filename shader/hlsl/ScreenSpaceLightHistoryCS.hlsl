// Store the frame-end lighting in exactly the layout the next SSGI trace samples.
// No frame constants: a capture is valid even if tracing did not run earlier.
Texture2D<float4> SceneLighting : register(t0);
RWTexture2DArray<float4> OutLighting : register(u2);

[numthreads(8, 8, 1)] void main(uint3 id : SV_DispatchThreadID)
{
    uint2 extent;
    SceneLighting.GetDimensions(extent.x, extent.y);
    if (any(id.xy >= ((extent + 3u) >> 2u)))
    {
        return;
    }
    uint2 pixel = (id.xy << 2u) + uint2(id.z & 3u, id.z >> 2u);
    OutLighting[id] = all(pixel < extent) ? SceneLighting.Load(int3(pixel, 0)) : 0.0f;
}
