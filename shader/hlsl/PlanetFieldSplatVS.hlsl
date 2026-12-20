#include "PlanetFieldSplatDraw.hlsli"

// CPU subtracts the camera origin in FP64 before packing this 32-byte record.
// Vertices 0..3 form an instanced TRIANGLESTRIP (no vertex buffer).
struct PlanetFieldSplatRecord
{
    float4 centerRadius;
    float3 normal;
    uint material;
};
StructuredBuffer<PlanetFieldSplatRecord> Splats : register(t0);

cbuffer PlanetFieldSplatView : register(b0)
{
    row_major float4x4 ViewProjection;
};

PlanetFieldSplatVertex main(uint vertex : SV_VertexID, uint instance : SV_InstanceID)
{
    const PlanetFieldSplatRecord s = Splats[instance];
    // Choose a reference axis provably not parallel to the validated normal.
    const float3 n = normalize(s.normal);
    const float3 reference = abs(n.z) < 0.75 ? float3(0, 0, 1) : float3(0, 1, 0);
    const float3 tangent = normalize(cross(reference, n));
    const float3 bitangent = cross(n, tangent);
    const float2 corner = float2((vertex & 1u) != 0 ? 1.0 : -1.0,
                                 (vertex & 2u) != 0 ? 1.0 : -1.0);
    const float3 offset = (corner.x * tangent + corner.y * bitangent) * s.centerRadius.w;

    PlanetFieldSplatVertex result;
    result.position = mul(float4(s.centerRadius.xyz + offset, 1.0), ViewProjection);
    result.disc = corner;
    result.material = s.material;
    return result;
}
