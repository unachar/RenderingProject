#include "../../source/rendering/lumencachemath.h"

cbuffer LumenParameters : register(b7)
{
    uint4 LumenCounts;
    uint4 LumenGrid;
    float4 LumenSettings;
};

StructuredBuffer<uint> LumenMeshSlots : register(t0, space11);
StructuredBuffer<uint4> LumenWork : register(t1, space11);
RWTexture2D<float4> LumenPosition : register(u0, space11);
RWTexture2D<float4> LumenNormal : register(u1, space11);
RWTexture2D<float4> LumenDiffuse : register(u2, space11);
RWTexture2D<float4> LumenEmission : register(u3, space11);
RWTexture2D<float4> LumenTotalRead : register(u4, space11);
RWTexture2D<float4> LumenTotalWrite : register(u5, space11);
RWTexture2D<float4> LumenIndirectRead : register(u6, space11);
RWTexture2D<float4> LumenIndirectWrite : register(u7, space11);

struct LumenBounds
{
    float4 Minimum;
    float4 Maximum;
};

RWStructuredBuffer<LumenBounds> LumenMeshBounds : register(u8, space11);
RWStructuredBuffer<float4> LumenProbeSignal : register(u9, space11);

struct LumenProbe
{
    float4 Position;
    float4 Normal;
};

RWStructuredBuffer<LumenProbe> LumenProbeGuide : register(u10, space11);

bool LumenFindSurfaceTexel(uint instance, float3 position, float3 normal, out uint2 texel, out float3 total)
{
    texel = 0;
    total = 0;
    if (LumenCounts.x == 0)
    {
        return false;
    }
    uint slot = LumenMeshSlots[instance];
    if (slot >= LumenGrid.w)
    {
        return false;
    }
    LumenBounds bounds = LumenMeshBounds[slot];
    float3 extent = max(bounds.Maximum.xyz - bounds.Minimum.xyz, 0.001f);
    float3 a = abs(normal);
    uint axis = 2;
    if (a.x > a.y && a.x > a.z)
    {
        axis = 0;
    }
    else if (a.y > a.z)
    {
        axis = 1;
    }
    uint face = axis * 2 + (normal[axis] < 0 ? 1 : 0);
    uint u = (axis + 1) % 3;
    uint v = (axis + 2) % 3;
    float3 relative = position - bounds.Minimum.xyz;
    float2 uv = float2(relative[u] / extent[u], relative[v] / extent[v]);
    if (any(uv < 0) || any(uv > 1))
    {
        return false;
    }
    texel = min(uint2(uv * 16), 15u) + uint2(face * 16, slot * 16);
    float4 surface = LumenPosition[texel];
    if (surface.w == 0)
    {
        return false;
    }
    float3 cachedNormal = LumenNormal[texel].xyz;
    float3 delta = surface.xyz - position;
    float normalOffset = dot(delta, normal);
    float plane = abs(normalOffset);
    float tangent = length(delta - normal * normalOffset);
    float texelSize = length(float2(extent[u], extent[v])) * (1.0f / 16.0f);
    if (!AcceptSurfaceSample(plane, tangent, dot(normal, cachedNormal), texelSize))
    {
        return false;
    }
    float4 lighting = LumenTotalRead[texel];
    if (lighting.w < 1 || !all(isfinite(lighting)))
    {
        return false;
    }
    total = max(lighting.rgb, 0);
    return true;
}

bool LumenLookupDiffuse(uint instance, float3 position, float3 normal, out float3 total, out float3 albedo)
{
    albedo = 0;
    uint2 texel;
    if (!LumenFindSurfaceTexel(instance, position, normal, texel, total))
    {
        return false;
    }
    albedo = LumenDiffuse[texel].rgb;
    return true;
}

bool LumenLookupMaterial(uint instance, float3 position, float3 normal, out float3 total, out float3 indirect,
                         out float3 albedo, out float3 emission)
{
    indirect = 0;
    albedo = 0;
    emission = 0;
    uint2 texel;
    if (!LumenFindSurfaceTexel(instance, position, normal, texel, total))
    {
        return false;
    }
    indirect = max(LumenIndirectRead[texel].rgb, 0);
    albedo = LumenDiffuse[texel].rgb;
    emission = LumenEmission[texel].rgb;
    return true;
}

bool LumenLookup(uint instance, float3 position, float3 normal, out float3 total, out float3 indirect)
{
    indirect = 0;
    uint2 texel;
    if (!LumenFindSurfaceTexel(instance, position, normal, texel, total))
    {
        return false;
    }
    indirect = max(LumenIndirectRead[texel].rgb, 0);
    return true;
}

bool LumenGatherIrradiance(float3 position, float3 normal, uint2 pixel, out float3 irradiance, out float distance);
