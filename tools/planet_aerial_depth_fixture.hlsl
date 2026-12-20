// Test fixture only. The VS/PS produce real hardware-rasterized depth/color.
// No SV_Depth output or depth value in the color attachment.
#if !PLANET_D32_PACK
cbuffer PlanetRasterFixtureConstants : register(b0)
{
    float4 ForwardNear;
    float4 RightTanX;
    float4 UpTanY;
    float4 Jitter;
};
struct RasterVertex { float4 Position; float4 Color; };
StructuredBuffer<RasterVertex> Mesh : register(t0);
struct RasterVarying { float4 Position : SV_Position; float4 Color : COLOR0; };

RasterVarying TerrainVS(uint id : SV_VertexID)
{
    RasterVarying output;
    const RasterVertex vertex = Mesh[id];
    const float3 p = vertex.Position.xyz;
    const float z = dot(p,ForwardNear.xyz);
    const float2 clipXY = float2(dot(p,RightTanX.xyz)/RightTanX.w,dot(p,UpTanY.xyz)/UpTanY.w)+Jitter.xy*z;
    output.Position = float4(clipXY,ForwardNear.w,z);
    output.Color = vertex.Color;
    return output;
}

float4 TerrainPS(RasterVarying input) : SV_Target
{
    return input.Color;
}

#else
// Test fixture only. Kept as a separate descriptor layout from the actual
// aerial shader. These t0/t1 are D32/linear HDR, not its sun table/metadata.
cbuffer PackFixtureConstants : register(b0) { uint4 PackExtent; };
Texture2D<float> RasterDepth : register(t0);
Texture2D<float4> RasterUnfogged : register(t1);
RWStructuredBuffer<float4> PackedOpaque : register(u0);

[numthreads(8,8,1)]
void PackRasterDepth(uint3 id : SV_DispatchThreadID)
{
    const uint2 extent = PackExtent.xy;
    if (id.z != 0u || any(id.xy >= extent) || any(extent == 0u) ||
        any(extent > 512u) || any(PackExtent.zw != 0u))
        return;
    uint dw, dh, cw, ch, count, stride;
    RasterDepth.GetDimensions(dw,dh);
    RasterUnfogged.GetDimensions(cw,ch);
    PackedOpaque.GetDimensions(count,stride);
    if (any(uint2(dw,dh) != extent) || any(uint2(cw,ch) != extent) || stride != 16u || count < extent.x*extent.y)
        return;
    const int3 pixel = int3(id.xy,0u);
    // Preserve the raw winning depth including exact zero. No filtering,
    // comparison sampler, inverse projection or optical work in this pass.
    PackedOpaque[id.y*extent.x+id.x] = float4(RasterUnfogged.Load(pixel).rgb,RasterDepth.Load(pixel));
}
#endif
