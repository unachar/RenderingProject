// TEST ONLY. Analytic scene in metres matching WaterD32::Geometry/Resolve:
// fixed +Z camera, flat air/water interface at z=4, two floor materials at
// z=8 separated by a seam, a hole, and a procedural air-side environment.
// This is a direction/path oracle for pipeline wiring, not engine SSR or DXR.
cbuffer WaterD32Camera : register(b0)
{
    float4 Camera;  // reverse-Z near, jitter X, jitter Y, vertical tanHalfFov
    uint4 Extent;   // width, height, reserved=0, reserved=0; horizontal tanHalfFov=1
};

struct Query {
    float4 Depth;
    uint4 Meta;
    float4 IncidentAir, NormalWater;
    float4 ReflectedDirection, ReflectedRadiance;
    float4 TransmittedDirection, TransmittedRadiance, AbsorptionLength;
    float4 FrontScattering, FrontTransmittance;
};
struct Pixel { float4 Surface, Scene; };
StructuredBuffer<float4> PackedOpaque : register(t0);
RWStructuredBuffer<Query> Queries : register(u0);
RWStructuredBuffer<Pixel> OriginalPixels : register(u1);

// No texture lookup from the camera ray: sample the air-side environment in
// the actual mirror direction, and the underwater material at the actual
// second intersection. The latter may hit even for a cleared primary depth,
// or may return no receiver despite the camera ray seeing the opaque floor.
float3 AirEnvironment(float3 mirrorDir)
{
    return float3(.1f + .5f*abs(mirrorDir.x), .75f, 1.125f);
}

bool FloorRadiance(float2 xy, out float3 rgb)
{
    rgb = 0;
    if (abs(xy.x)>7.2f || abs(xy.y)>3.84f || (xy.x>2.25f && xy.x<2.625f))
        return false;
    rgb = xy.x<5.5f ? float3(3.25f,.125f,.45f) : float3(.35f,.5f,4.75f);
    return true;
}

[numthreads(64,1,1)]
void DispatchWaterD32Queries(uint3 id : SV_DispatchThreadID)
{
    // Same maximum dimensions as PackRasterDepth; check before multiplication.
    if (any(id.yz!=0u) || any(Extent.xy==0u) || any(Extent.xy>512u) ||
        any(Extent.zw!=0u)) return;
    const uint count = Extent.x*Extent.y;
    if (id.x>=count) return;
    uint np,sp,nq,sq,no,so;
    PackedOpaque.GetDimensions(np,sp);
    Queries.GetDimensions(nq,sq);
    OriginalPixels.GetDimensions(no,so);
    if (min(np,min(nq,no))<count || sp!=16u || sq!=176u || so!=32u) return;
    const float4 packed = PackedOpaque[id.x];
    Pixel original;
    original.Surface = float4(-17,-15,-13,-11);
    original.Scene = float4(packed.rgb,1);
    OriginalPixels[id.x] = original;

    const uint2 xy = uint2(id.x%Extent.x,id.x/Extent.x);
    const float2 uv = (float2(xy)+.5f)/float2(Extent.xy);
    const float3 incident = normalize(float3(2.f*uv.x-1.f-Camera.y,
        (1.f-2.f*uv.y-Camera.z)*Camera.w,1.f));
    Query q = (Query)0;
    // Conservative interval from z=5 to z=4: at near equality the opaque
    // pixel owns the boundary; at far equality ownership stays ambiguous.
    q.Depth = float4(packed.w,Camera.x/5.f,Camera.x/4.f,0.f);
    q.IncidentAir = float4(incident,1.f);
    q.NormalWater = float4(0.f,0.f,-1.f,4.f/3.f);
    q.FrontScattering = float4(.1f,.2f,.3f,0.f);
    q.FrontTransmittance = float4(.97f,.82f,.65f,0.f);
    if (packed.w < q.Depth.y)
    {
        const float3 hit = incident*(4.f/incident.z);
        const float3 mirrorDir = float3(incident.xy,-incident.z);
        q.Meta.y = 1u;
        q.ReflectedDirection = float4(mirrorDir,0.f);
        q.ReflectedRadiance = float4(AirEnvironment(mirrorDir),0.f);

        // Tangential Snell component for air -> water. Positive normal
        // component points into the floor, so there is no TIR on this side.
        const float2 tangent = .75f*incident.xy;
        const float3 refrDir = float3(tangent,sqrt(1.f-dot(tangent,tangent)));
        const float metres = (8.f-hit.z)/refrDir.z;
        float3 receiver;
        if (FloorRadiance(hit.xy + metres*refrDir.xy,receiver))
        {
            q.Meta.z = 1u;
            q.TransmittedDirection = float4(refrDir,0.f);
            q.TransmittedRadiance = float4(receiver,0.f);
            q.AbsorptionLength = float4(.1f,.05f,.01f,metres);
        }
    }
    Queries[id.x] = q;
}
