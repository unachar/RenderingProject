#ifndef UNIFIED_FIELD_GBUFFER_HLSLI
#define UNIFIED_FIELD_GBUFFER_HLSLI

#include "UnifiedFieldOps.hlsli"

static const uint UnifiedFieldGBufferNoProof = 0u;
static const uint UnifiedFieldGBufferExactParameter = 1u;
static const uint UnifiedFieldGBufferIsolatedFirstBracket = 2u;
static const uint UnifiedFieldGBufferProximityOnly = 3u;

static const uint UnifiedFieldGBufferWritten = 0u;
static const uint UnifiedFieldGBufferNoGeometry = 1u;
static const uint UnifiedFieldGBufferInvalid = 2u;
static const uint UnifiedFieldGBufferAmbiguous = 3u;
static const uint UnifiedFieldGBufferOccluded = 4u;
static const uint UnifiedFieldGBufferClipped = 5u;

struct UnifiedFieldGBufferQuery
{
    float4 originMin;       // xyz world-space view-ray origin, w minimum parameter.
    float4 directionMax;    // xyz world displacement per parameter, w maximum parameter.
    float4 normalT;         // xyz coherent world-space outward normal, w preview/representative parameter.
    float4 albedoDepthError;// rgb linear opaque albedo, w certified error of projected reverse depth.
    float4 materialAO;      // Metallic, roughness, Fresnel, already-composed material AO.
    float4 emissionSceneZ; // rgb linear emission, w existing scene depth (0 = clear).
    float4 shadow;          // Normalized existing PBR shadow/shading-model payload, with no POM.
    float4 certificate;     // x maximum approved isolating-bracket width in ray parameter units.
    uint4 proof;            // x independently established proof class; not inferred from a Trace result.
};

// Same six records as common.hlsl GBufferOutput; no second shading model.
// A future native PS may attach these records to the existing MRT contract
// and write the same float depth via SV_Depth. SV_DepthLessEqual is valid
// ONLY if the raster proxy is proved in front, not merely because Z is reversed.
struct UnifiedFieldGBufferPayload
{
    float4 color, normal, depth, material, shadow, emissionAO;
};

bool UnifiedFieldGBufferProjection(float3 p, float4x4 view, float4x4 jitteredProjection, out float3 uvDepth)
{
    uvDepth = 0.0f;
    precise float4 projected = mul(mul(float4(p,1.0f),view),jitteredProjection);
    if (!UnifiedFieldFinite3(projected.xyz) || !UnifiedFieldFinite(projected.w) ||
        !(projected.w > 0.0f) || !(projected.z > 0.0f && projected.z <= projected.w) ||
        any(abs(projected.xy) > projected.w))
        return false;
    const float3 ndc = projected.xyz / projected.w;
    if (!UnifiedFieldFinite3(ndc) || !(ndc.z > 0.0f && ndc.z <= 1.0f))
        return false;
    uvDepth = float3(ndc.xy * float2(0.5f,-0.5f) + 0.5f, ndc.z);
    return true;
}

float3 UnifiedFieldGBufferPoint(UnifiedFieldGBufferQuery q, float t)
{
    precise float3 p = q.originMin.xyz + q.directionMax.xyz*t;
    return p;
}

uint UnifiedFieldTryGBufferWithDepthBounds(UnifiedFieldGBufferQuery q,float4x4 view,float4x4 jitteredProjection,
                                          inout UnifiedFieldGBufferPayload output, inout float4 projectionOut,
                                          inout float2 depthBounds)
{
    // Bracket refinement alone proves SOME crossing. Proximity on an exact
    // distance field is also not a proof of a ray hit. The caller must either
    // know the first hit parameter, or supply a certified FIRST-hit isolated
    // interval, and ensure consistent current-pixel rays and camera matrices.
    const uint proof = q.proof.x;
    if (proof == UnifiedFieldGBufferNoProof || proof == UnifiedFieldGBufferProximityOnly)
        return UnifiedFieldGBufferNoGeometry;

    if (!UnifiedFieldFinite3(q.originMin.xyz) || !UnifiedFieldFinite3(q.directionMax.xyz) ||
        !UnifiedFieldFinite3(q.normalT.xyz) || !UnifiedFieldFinite(q.originMin.w) ||
        !UnifiedFieldFinite(q.directionMax.w) || !UnifiedFieldFinite(q.normalT.w) ||
        !any(abs(q.directionMax.xyz) > 0.0f) ||
        !(q.originMin.w >= 0.0f && q.normalT.w >= q.originMin.w && q.normalT.w <= q.directionMax.w) ||
        !all(q.albedoDepthError >= 0.0f) || !all(q.albedoDepthError <= 1.0f) ||
        !all(q.materialAO >= 0.0f) || !all(q.materialAO <= 1.0f) ||
        !all(q.emissionSceneZ.rgb >= 0.0f) || !all(q.emissionSceneZ.rgb <= 65504.0f) ||
        !(q.emissionSceneZ.w >= 0.0f && q.emissionSceneZ.w <= 1.0f) ||
        !all(q.shadow >= 0.0f) || !all(q.shadow <= 1.0f))
        return UnifiedFieldGBufferInvalid;

    if (proof == UnifiedFieldGBufferExactParameter)
    {
        if (q.originMin.w != q.directionMax.w)
            return UnifiedFieldGBufferInvalid;
    }
    else if (proof == UnifiedFieldGBufferIsolatedFirstBracket)
    {
        precise float width = q.directionMax.w - q.originMin.w;
        if (!UnifiedFieldFinite(q.certificate.x) || !(width > 0.0f && q.certificate.x > 0.0f) ||
            !(asfloat(asuint(width) + 1u) <= q.certificate.x))
            return UnifiedFieldGBufferInvalid;
    }
    else
        return UnifiedFieldGBufferInvalid;

    const float3 n = abs(q.normalT.xyz);
    const float normalScale = max(n.x,max(n.y,n.z));
    if (!(normalScale > 0.0f))
        return UnifiedFieldGBufferInvalid;
    const float3 unitNormal = normalize(q.normalT.xyz / normalScale);
    if (!UnifiedFieldFinite3(unitNormal) || !(dot(unitNormal,unitNormal) > 0.0f))
        return UnifiedFieldGBufferInvalid;

    float3 sampleProjected, a, b;
    if (!UnifiedFieldGBufferProjection(UnifiedFieldGBufferPoint(q,q.normalT.w),view,jitteredProjection,sampleProjected) ||
        !UnifiedFieldGBufferProjection(UnifiedFieldGBufferPoint(q,q.originMin.w),view,jitteredProjection,a) ||
        !UnifiedFieldGBufferProjection(UnifiedFieldGBufferPoint(q,q.directionMax.w),view,jitteredProjection,b))
        return UnifiedFieldGBufferClipped;

    // For positive w throughout the interval, clip z/w along a ray is
    // fractional linear and extrema are at the two endpoints. Apply a
    // separate documented absolute projection/depth error supplied by the
    // caller, then round outwards. A tie or uncertain overlap keeps scene MRTs.
    precise float minDepth = min(min(a.z,b.z),sampleProjected.z) - q.albedoDepthError.w;
    precise float maxDepth = max(max(a.z,b.z),sampleProjected.z) + q.albedoDepthError.w;
    const float farther = minDepth > 0.0f ? asfloat(asuint(minDepth)-1u) : minDepth;
    const float nearer = asfloat(asuint(maxDepth)+1u);
    if (nearer <= q.emissionSceneZ.w)
        return UnifiedFieldGBufferOccluded;
    if (!(farther > q.emissionSceneZ.w))
        return UnifiedFieldGBufferAmbiguous;

    output.color = float4(q.albedoDepthError.rgb,1.0f);
    // common.hlsl::MakeGBufferNormal encoding, with DeferredPS's no-POM
    // alpha: a nonnegative zero means the exact submitted point needs no lift.
    output.normal = float4(unitNormal*0.5f+0.5f,0.0f);
    output.depth = sampleProjected.zzzz; // Existing GBuffer depth texture is R32_FLOAT.
    output.material = float4(q.materialAO.xyz,11.0f); // engine opaque PBR class, not SDF/UNORM ID.
    output.shadow = q.shadow;
    output.emissionAO = float4(q.emissionSceneZ.rgb,q.materialAO.w);
    projectionOut = float4(sampleProjected,sampleProjected.z); // UV, GBuffer depth, matching SV_Depth candidate.
    depthBounds = float2(farther,nearer);
    return UnifiedFieldGBufferWritten;
}

uint UnifiedFieldTryGBuffer(UnifiedFieldGBufferQuery q,float4x4 view,float4x4 jitteredProjection,
                           inout UnifiedFieldGBufferPayload output, inout float4 projectionOut)
{
    float2 unused = 0.0f;
    return UnifiedFieldTryGBufferWithDepthBounds(q,view,jitteredProjection,output,projectionOut,unused);
}

#endif
