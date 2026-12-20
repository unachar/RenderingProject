// Reuse the public optical ABI and the finite-plane fixture's air environment;
// the submerged surface here is a real triangle mesh, not that fixture's plane.
#include "planet_water_d32_query_fixture.hlsl"
#include "PlanetWaterTerrainReceiver.hlsli"
StructuredBuffer<PlanetWaterTerrainVertex> TerrainVertices : register(t1);

[numthreads(64,1,1)]
void DispatchWaterD32Terrain(uint3 id : SV_DispatchThreadID)
{
    if (any(id.yz != 0u) || any(Extent.xy == 0u) || any(Extent.xy > 512u) || any(Extent.zw != 0u))
        return;
    uint count = Extent.x * Extent.y;
    if (id.x >= count) return;
    uint np,sp,nq,sq,no,so;
    PackedOpaque.GetDimensions(np,sp);
    Queries.GetDimensions(nq,sq);
    OriginalPixels.GetDimensions(no,so);
    if (min(np,min(nq,no)) < count || sp!=16u || sq!=176u || so!=32u) return;
    const float4 packed = PackedOpaque[id.x];
    Pixel original;
    original.Surface = float4(-17,-15,-13,-11);
    original.Scene = float4(packed.rgb,1);
    OriginalPixels[id.x] = original;
    const uint2 xy = uint2(id.x%Extent.x,id.x/Extent.x);
    float2 uv = (float2(xy)+.5f)/float2(Extent.xy);
    float3 incident = normalize(float3(2.f*uv.x-1.f-Camera.y,(1.f-2.f*uv.y-Camera.z)*Camera.w,1.f));
    Query q = (Query)0;
    q.Depth = float4(packed.w,Camera.x/5.f,Camera.x/4.f,0);
    q.IncidentAir = float4(incident,1);
    q.NormalWater = float4(0,0,-1,4.f/3.f);
    q.FrontScattering = float4(.1f,.2f,.3f,0);
    q.FrontTransmittance = float4(.97f,.82f,.65f,0);
    if (packed.w < q.Depth.y)
    {
        const float3 hit = incident*(4.f/incident.z);
        float3 mirrorDir = reflect(incident,q.NormalWater.xyz);
        q.Meta.y = 1u;
        q.ReflectedDirection = float4(mirrorDir,0);
        q.ReflectedRadiance = float4(AirEnvironment(mirrorDir),0);
        const float3 refrDir = refract(incident,q.NormalWater.xyz,.75f);
        float3 receiver; float metres;
        if (PlanetWaterTraceTerrain(TerrainVertices,hit,refrDir,24.f,receiver,metres))
        {
            q.Meta.z = 1u;
            q.TransmittedDirection = float4(refrDir,0);
            q.TransmittedRadiance = float4(receiver,0);
            q.AbsorptionLength = float4(.1f,.05f,.01f,metres);
        }
    }
    Queries[id.x] = q;
}
