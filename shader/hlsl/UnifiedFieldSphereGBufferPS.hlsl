#include "UnifiedFieldAnalyticSphere.hlsli"

// Isolated ordinary GBuffer pixel entry: use postProcessVS.hlsl::main, a
// three-vertex triangle and the exact active internal viewport/depth surface.
// Root inputs are b0 and t0 only; NO scene color/depth SRV. Bind the existing
// six opaque MRTs with no blend and their writable D32 DSV, no clear.
// Reverse-Z GREATER (not GREATER_EQUAL), depth writes enabled, sample count 1.
// Ordinary late SV_Depth is intentional; the fullscreen VS emits proxy z=0.
cbuffer UnifiedFieldSpherePass : register(b0)
{
    // Same default column-major storage and row-vector mul as common.hlsl:
    // the engine uploads transpose(view), transpose(projection), and
    // transpose(inverse(view*projection)) for these logical matrices.
    column_major float4x4 View;
    column_major float4x4 JitteredProjection;
    column_major float4x4 InverseJitteredViewProjection;
    float4 Viewport;         // xy pixel origin, zw actual viewport size; Z range [0,1].
    float4 AlbedoDepthError; // rgb linear material color, w certified absolute depth projection error.
    float4 MaterialAO;      // Metallic, roughness, Fresnel, authored/material AO.
    float4 EmissionAndRange; // rgb local emissive radiance, w finite distance after the near plane.
    float4 ShadowSettings;  // Existing opaque PBR shadow/model fields.
    float4 SphereTolerance; // x bracket width; y ray origin cap and z direction cap (both zero for reference fixtures).
    uint4 SphereProgram;    // x first SRV record, y count = 1 packed Sphere.
};

StructuredBuffer<UnifiedFieldNode> SphereNodes : register(t0);

struct UnifiedFieldSpherePixelOutput
{
    float4 Color : SV_Target0;
    float4 Normal : SV_Target1;
    float4 Depth : SV_Target2;
    float4 Material : SV_Target3;
    float4 Shadow : SV_Target4;
    float4 EmissionAO : SV_Target5;
    float HardwareDepth : SV_Depth;
};

bool UnifiedFieldMakeSphereCameraRay(float4 position,out UnifiedFieldSphereQuery ray,out float2 uv)
{
    ray=(UnifiedFieldSphereQuery)0;
    uv=0.0f;
    if (!UnifiedFieldFinite3(Viewport.xyz) || !UnifiedFieldFinite(Viewport.w) ||
        !(Viewport.z>0.0f && Viewport.w>0.0f) ||
        !UnifiedFieldFinite(position.x) || !UnifiedFieldFinite(position.y))
        return false;
    uv=(position.xy-Viewport.xy)/Viewport.zw;
    if (!all(uv>=0.0f) || !all(uv<=1.0f))
        return false;
    const float2 ndc=uv*float2(2.0f,-2.0f)+float2(-1.0f,1.0f);
    // CameraProjection.hlsli homogeneous camera convention: near z=1;
    // far z=0 can be a direction (w=0) for infinite perspective matrices.
    const float4 nearPoint=mul(float4(ndc,1.0f,1.0f),InverseJitteredViewProjection);
    const float4 farPoint=mul(float4(ndc,0.0f,1.0f),InverseJitteredViewProjection);
    if (!UnifiedFieldFinite3(nearPoint.xyz) || !UnifiedFieldFinite3(farPoint.xyz) ||
        !UnifiedFieldFinite(nearPoint.w) || !UnifiedFieldFinite(farPoint.w) ||
        !(nearPoint.w>0.0f) || !(farPoint.w>=0.0f))
        return false;
    const float3 origin=nearPoint.xyz/nearPoint.w;
    const float3 delta=farPoint.xyz*nearPoint.w-nearPoint.xyz*farPoint.w;
    const float3 magnitudes=abs(delta);
    const float scale=max(magnitudes.x,max(magnitudes.y,magnitudes.z));
    if (!UnifiedFieldFinite3(origin)||!UnifiedFieldFinite3(delta)||!(scale>0.0f))
        return false;
    const float3 direction=normalize(delta/scale);
    if (!UnifiedFieldFinite3(direction) || !(dot(direction,direction)>0.0f))
        return false;
    // The native caller can supply a restricted domain used to derive its
    // depth error bound. Do not issue any fragment outside that domain.
    if (SphereTolerance.y != 0.0f || SphereTolerance.z != 0.0f)
    {
        if (!(SphereTolerance.y > 0.0f && SphereTolerance.y <= 1024.0f &&
              SphereTolerance.z > 0.0f && SphereTolerance.z <= 2.0f) ||
            any(abs(origin) > SphereTolerance.y) || any(abs(direction) > SphereTolerance.z))
            return false;
    }

    ray.originMin=float4(origin,0.0f); // no invisible pre-near-plane hits
    ray.directionMax=float4(direction,EmissionAndRange.w);
    ray.tolerance=SphereTolerance;
    ray.program=SphereProgram;
    return true;
}

UnifiedFieldSpherePixelOutput main(float4 position : SV_Position)
{
    UnifiedFieldSphereQuery ray;
    float2 uv;
    if (!UnifiedFieldMakeSphereCameraRay(position,ray,uv))
        discard;
    const UnifiedFieldSphereResult hit=UnifiedFieldFirstSphere(SphereNodes,ray);
    if (hit.status!=UnifiedFieldSphereHit)
        discard;

    UnifiedFieldGBufferQuery material;
    material.originMin=float4(ray.originMin.xyz,hit.lower);
    material.directionMax=float4(ray.directionMax.xyz,hit.upper);
    material.normalT=hit.normalT;
    material.albedoDepthError=AlbedoDepthError;
    material.materialAO=MaterialAO;
    material.emissionSceneZ=float4(EmissionAndRange.rgb,0.0f); // hardware tests the actual old scene depth
    material.shadow=ShadowSettings;
    material.certificate=SphereTolerance;
    material.proof=uint4(UnifiedFieldGBufferIsolatedFirstBracket,0,0,0);

    UnifiedFieldGBufferPayload payload=(UnifiedFieldGBufferPayload)0;
    float4 projected=0.0f;
    float2 depthBounds=0.0f;
    if (UnifiedFieldTryGBufferWithDepthBounds(material,View,JitteredProjection,payload,projected,depthBounds)
        != UnifiedFieldGBufferWritten)
        discard;
    if (any(abs(projected.xy-uv)*Viewport.zw > 0.25f))
        discard; // reject inconsistent projected/inverse matrices instead of writing the wrong pixel

    // Prove the entire root bracket in front of stored geometry using the
    // farther depth bound, including the caller's projection allowance. If
    // another pixel is nearer or ties, hardware preserves BOTH MRTs and DSV.
    // Store the same conservative depth in R32 and D32. The normal at the
    // bracket representative is approximate within the caller's tolerance.
    const float farDepth=depthBounds.x;
    UnifiedFieldSpherePixelOutput output;
    output.Color=payload.color;
    output.Normal=payload.normal;
    output.Depth=farDepth.xxxx;
    output.Material=payload.material;
    output.Shadow=payload.shadow;
    output.EmissionAO=payload.emissionAO;
    output.HardwareDepth=farDepth;
    return output;
}
