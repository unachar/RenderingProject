#ifndef UNIFIED_FIELD_AMBIENT_OCCLUSION_HLSLI
#define UNIFIED_FIELD_AMBIENT_OCCLUSION_HLSLI

#include "UnifiedFieldTrace.hlsli"

static const uint UnifiedFieldAmbientResolved = 0u;
static const uint UnifiedFieldAmbientMaxRays = 64u;
static const uint UnifiedFieldAmbientMaxEvaluations = UnifiedFieldAmbientMaxRays * UnifiedFieldTraceMaxEvaluations + 1u;

struct UnifiedFieldAmbientQuery
{
    float4 positionRadius;  // xyz local receiver position, w finite AO distance in metres.
    float4 normalOffset;    // xyz geometric outward normal, w local metres to offset origin.
    float4 lowerTolerance;  // xyz supplied local AABB min, w Trace surface tolerance.
    float4 upperError;      // xyz supplied local AABB max, w certified Trace error budget.
    uint4 programBudget;   // x program first, y node count, z per-ray field evaluation cap.
    float authoredAO;      // Existing visibility in [0,1].
    uint rays;             // Number of hemisphere samples.
    uint evaluationBudget; // Inclusive total including the receiver's clearance sample.
    uint padding;
};

struct UnifiedFieldAmbientResult
{
    float materialAO;     // Leave this at authoredAO if the result was not resolved.
    uint status;          // Resolved, or TraceInvalid/TraceUnresolved.
    uint evaluations;
    uint completedRays;
};

UnifiedFieldAmbientResult UnifiedFieldAmbientOcclusion(StructuredBuffer<UnifiedFieldNode> nodes,
                                                       UnifiedFieldAmbientQuery input)
{
    UnifiedFieldAmbientResult result = {input.authoredAO, UnifiedFieldTraceInvalid, 0u, 0u};
    if (!UnifiedFieldFinite3(input.positionRadius.xyz) || !UnifiedFieldFinite3(input.normalOffset.xyz) ||
        !(input.authoredAO >= 0.0f && input.authoredAO <= 1.0f) ||
        !UnifiedFieldTraceSupported(input.positionRadius.w) || !UnifiedFieldTraceSupported(input.normalOffset.w) ||
        !(input.positionRadius.w > input.lowerTolerance.w) || !(input.normalOffset.w > input.lowerTolerance.w) ||
        input.rays == 0u || input.rays > UnifiedFieldAmbientMaxRays ||
        input.programBudget.z == 0u || input.programBudget.z > UnifiedFieldTraceMaxEvaluations ||
        input.evaluationBudget == 0u || input.evaluationBudget > UnifiedFieldAmbientMaxEvaluations)
        return result;

    const float3 a = abs(input.normalOffset.xyz);
    const float scale = max(a.x,max(a.y,a.z));
    if (!(scale > 0.0f) || !UnifiedFieldTraceSupported(scale))
        return result;
    const float3 normal = normalize(input.normalOffset.xyz / scale);
    precise float3 origin = input.positionRadius.xyz + normal * input.normalOffset.w;
    if (!UnifiedFieldFinite3(origin) || !UnifiedFieldFinite3(normal) ||
        !(dot(origin - input.positionRadius.xyz, normal) > input.lowerTolerance.w))
    {
        result.status = UnifiedFieldTraceUnresolved;
        return result;
    }

    // The caller supplies a local box containing the whole short-ray footprint
    // and a certified absolute evaluator error over it (including float
    // ray-position arithmetic). No default guessed error. Trace verifies each
    // interval and rejects coordinates outside the box, never clamping them.
    UnifiedFieldTraceQuery trace;
    trace.originStart = float4(origin, 0.0f);
    trace.directionEnd = float4(normal, 0.0f);
    trace.lowerTolerance = input.lowerTolerance;
    trace.upperError = input.upperError;
    trace.programBudget = input.programBudget;
    float inverseSpeedLimit;
    if (!UnifiedFieldTraceValidate(trace, inverseSpeedLimit))
        return result;
    UnifiedFieldSample atStart;
    const uint readStart = UnifiedFieldTraceRead(nodes, trace, 0.0f, result.evaluations, atStart);
    if (readStart != UnifiedFieldTraceHit)
    {
        result.status = readStart;
        return result;
    }
    // A point still inside or indistinguishably close to the receiver boundary
    // is not an occluded hemisphere. The bias/tolerance set the smallest
    // relevant geometry scale and should be chosen accordingly.
    if (UnifiedFieldTraceSide(atStart, trace.upperError.w) <= 0 ||
        UnifiedFieldTraceExactClose(atStart, trace.upperError.w, trace.lowerTolerance.w))
    {
        result.status = UnifiedFieldTraceUnresolved;
        return result;
    }

    const float3 helper = abs(normal.x) < 0.75f ? float3(1,0,0) : float3(0,1,0);
    const float3 tangent = normalize(cross(helper, normal));
    const float3 bitangent = cross(normal, tangent);
    uint visible = 0u;
    [loop] for (uint i = 0; i < input.rays; ++i)
    {
        const uint remaining = input.evaluationBudget - result.evaluations;
        if (remaining == 0u)
        {
            result.status = UnifiedFieldTraceUnresolved;
            return result;
        }

        // Equal weights after cosine-weighted stratification. This is an
        // ambient visibility estimate; no direct light or radiance is written.
        const float u = (float(i) + 0.5f) / float(input.rays);
        const float sinTheta = sqrt(u);
        const float phi = float(i) * 2.399963229728653322f;
        const float3 ray = normal * sqrt(1.0f - u) +
                           (tangent * cos(phi) + bitangent * sin(phi)) * sinTheta;
        trace.directionEnd = float4(ray, input.positionRadius.w);
        trace.programBudget.z = min(remaining, input.programBudget.z);
        const UnifiedFieldTraceResult one = UnifiedFieldTraceRay(nodes, trace);
        result.evaluations += one.evaluations;
        if (one.status != UnifiedFieldTraceHit && one.status != UnifiedFieldTraceMiss)
        {
            result.status = one.status;
            return result;
        }
        visible += one.status == UnifiedFieldTraceMiss ? 1u : 0u;
        ++result.completedRays;
    }

    // Ready for the implicit surface's existing EmissionAO.a path. The shader
    // leaves authored emission (RGB), direct shadows and global GI unmodified.
    result.materialAO = min(input.authoredAO, float(visible) / float(input.rays));
    result.status = UnifiedFieldAmbientResolved;
    return result;
}

#endif
