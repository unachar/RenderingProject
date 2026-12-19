#ifndef UNIFIED_FIELD_TRACE_HLSLI
#define UNIFIED_FIELD_TRACE_HLSLI

#include "UnifiedFieldEvaluation.hlsli"

static const uint UnifiedFieldTraceHit = 0u;
static const uint UnifiedFieldTraceMiss = 1u;
static const uint UnifiedFieldTraceInvalid = 2u;
static const uint UnifiedFieldTraceUnresolved = 3u;
static const uint UnifiedFieldTraceNoProof = 0u;
static const uint UnifiedFieldTraceExactProximity = 1u;
static const uint UnifiedFieldTraceVerifiedBracket = 2u;
static const uint UnifiedFieldTraceMaxEvaluations = 256u;

struct UnifiedFieldTraceQuery
{
    float4 originStart;     // xyz local ray origin, w inclusive minimum parameter
    float4 directionEnd;    // xyz local displacement per parameter, w inclusive maximum
    float4 lowerTolerance;  // xyz local AABB min, w tolerance in field-space units
    float4 upperError;      // xyz local AABB max, w absolute evaluator error in field units
    uint4 programBudget;    // first node, node count, inclusive evaluation budget, reserved
};

struct UnifiedFieldTraceResult
{
    uint status;
    uint proof;
    uint evaluations;
    uint material;
    float t;                // proximity sample or bracket's solid-side parameter
    float lo;               // verified bracket only; t elsewhere
    float hi;
    float padding;
};

// The caller supplies a preclipped, closed interval of the ideal ray
// r(t) = origin + t*direction, inside a finite caller-owned local AABB.
// This helper does not compute slab intersections, normalize the ray, or
// clamp sample positions. It verifies the floating endpoints and all actual
// sample positions against the box. There are no normals or DXR bindings.
//
// The ideal field is continuous, has trustworthy signed values for its own
// zero surface, and is either an exact signed distance or a conservative
// signed lower distance bound in ONE Euclidean metric (including inside).
// upperError.w must bound |float result - ideal signed value at r(t)| for
// all queries, including parameter/position evaluation and backend error.
// A float quality label alone does not supply that bound. The caller must
// establish it for the program, interval, metric and execution backend.
// Use local coordinates and non-reassociating, normal IEEE float operations
// (the reference compiles with DXC -Gis). Proof comparisons pad rounded
// bounds by an outward ULP or rescale by a power of two.
// Collapse/unsupported magnitudes lose the proof instead of making a step.

bool UnifiedFieldTraceSupported(float x)
{
    const uint magnitude = asuint(x) & 0x7fffffffu;
    return magnitude == 0u || (magnitude >= 0x00800000u && magnitude < 0x7f800000u);
}

bool UnifiedFieldTraceSupported3(float3 v)
{
    return UnifiedFieldTraceSupported(v.x) && UnifiedFieldTraceSupported(v.y) && UnifiedFieldTraceSupported(v.z);
}

bool UnifiedFieldTracePoint(UnifiedFieldTraceQuery q, float t, out float3 p)
{
    precise float3 local = q.originStart.xyz + q.directionEnd.xyz * t;
    p = local;
    return UnifiedFieldTraceSupported3(p) && all(p >= q.lowerTolerance.xyz) && all(p <= q.upperError.xyz);
}

bool UnifiedFieldTraceValidate(UnifiedFieldTraceQuery q, out float inverseSpeedLimit)
{
    inverseSpeedLimit = 0.0f;
    if (!UnifiedFieldTraceSupported3(q.originStart.xyz) || !UnifiedFieldTraceSupported3(q.directionEnd.xyz) ||
        !UnifiedFieldTraceSupported3(q.lowerTolerance.xyz) || !UnifiedFieldTraceSupported3(q.upperError.xyz) ||
        !UnifiedFieldTraceSupported(q.originStart.w) || !UnifiedFieldTraceSupported(q.directionEnd.w) ||
        !UnifiedFieldTraceSupported(q.lowerTolerance.w) || !UnifiedFieldTraceSupported(q.upperError.w) ||
        q.originStart.w < 0.0f || q.directionEnd.w < q.originStart.w ||
        q.lowerTolerance.w <= 0.0f || q.upperError.w < 0.0f ||
        q.programBudget.z == 0u || q.programBudget.z > UnifiedFieldTraceMaxEvaluations ||
        any(q.lowerTolerance.xyz > q.upperError.xyz))
        return false;

    const uint3 magnitude = asuint(q.directionEnd.xyz) & 0x7fffffffu;
    const uint largest = max(max(magnitude.x,magnitude.y),magnitude.z);
    if (largest == 0u)
        return false;
    // Each component is < 2^(e+1). Therefore ||direction|| < 2^(e+2).
    // The reciprocal of that upper bound is exactly representable. It
    // avoids approximate normalization, square root and GPU division.
    const int e = int(largest >> 23u) - 127;
    if (e < -124 || e > 124)
        return false;
    inverseSpeedLimit = asfloat(uint(125-e) << 23u);
    float3 first, last;
    return UnifiedFieldTracePoint(q,q.originStart.w,first) && UnifiedFieldTracePoint(q,q.directionEnd.w,last);
}

UnifiedFieldTraceResult UnifiedFieldTraceReport(uint status, uint evaluations)
{
    const UnifiedFieldTraceResult result = {status, UnifiedFieldTraceNoProof, evaluations, 0u,
                                            0.0f, 0.0f, 0.0f, 0.0f};
    return result;
}

UnifiedFieldTraceResult UnifiedFieldTraceAccept(uint proof, uint evaluations, uint material,
                                                 float t, float lo, float hi)
{
    const UnifiedFieldTraceResult result = {UnifiedFieldTraceHit, proof, evaluations, material,t,lo,hi,0.0f};
    return result;
}

uint UnifiedFieldTraceRead(StructuredBuffer<UnifiedFieldNode> nodes, UnifiedFieldTraceQuery q, float t,
                           inout uint evaluations, out UnifiedFieldSample value)
{
    value = UnifiedFieldInvalid();
    if (evaluations >= q.programBudget.z)
        return UnifiedFieldTraceUnresolved;
    float3 p;
    if (!UnifiedFieldTracePoint(q,t,p))
        return UnifiedFieldTraceInvalid;
    ++evaluations;
    value = UnifiedFieldEvaluate(nodes,q.programBudget.x,q.programBudget.y,p);
    if (!UnifiedFieldValid(value) || value.quality == UnifiedFieldDistanceNone)
        return UnifiedFieldTraceInvalid;
    // GPU FTZ cannot be used to certify a side or a positive step.
    if (!UnifiedFieldTraceSupported(value.value))
        return UnifiedFieldTraceUnresolved;
    return UnifiedFieldTraceHit; // Internal read success, not a surface hit.
}

float UnifiedFieldTraceUp(float x)
{
    const uint magnitude = asuint(x) & 0x7fffffffu; // Nonnegative, optionally +inf.
    return asfloat(min(magnitude+1u,0x7f800000u));
}

float UnifiedFieldTraceDown(float x)
{
    const uint magnitude = asuint(x) & 0x7fffffffu; // Nonnegative finite.
    return asfloat(max(1u,magnitude)-1u);
}

float UnifiedFieldTraceSafeMagnitude(float field, float error)
{
    if (!(abs(field) > error))
        return 0.0f;
    precise float magnitude = abs(field) - error;
    return UnifiedFieldTraceDown(magnitude);
}

int UnifiedFieldTraceSide(UnifiedFieldSample sample, float error)
{
    if (sample.value > error)
        return 1;
    if (sample.value < -error)
        return -1;
    return 0;
}

bool UnifiedFieldTraceExactClose(UnifiedFieldSample sample, float error, float tolerance)
{
    precise float upper = abs(sample.value) + error;
    return sample.quality == UnifiedFieldDistanceExact && UnifiedFieldTraceUp(upper) <= tolerance;
}

UnifiedFieldTraceResult UnifiedFieldTraceRay(StructuredBuffer<UnifiedFieldNode> nodes, UnifiedFieldTraceQuery q)
{
    float inverseSpeedLimit;
    if (!UnifiedFieldTraceValidate(q,inverseSpeedLimit))
        return UnifiedFieldTraceReport(UnifiedFieldTraceInvalid,0u);

    float t = q.originStart.w;
    uint evaluations = 0u;
    [loop]
    for (uint step = 0u; step < q.programBudget.z; ++step)
    {
        UnifiedFieldSample sample;
        const uint read = UnifiedFieldTraceRead(nodes,q,t,evaluations,sample);
        if (read != UnifiedFieldTraceHit)
            return UnifiedFieldTraceReport(read,evaluations);
        if (UnifiedFieldTraceExactClose(sample,q.upperError.w,q.lowerTolerance.w))
            return UnifiedFieldTraceAccept(UnifiedFieldTraceExactProximity,evaluations,sample.material,t,t,t);

        const float lower = UnifiedFieldTraceSafeMagnitude(sample.value,q.upperError.w);
        // Even on the last point, a small or zero lower bound is not a miss.
        if (t == q.directionEnd.w)
            return UnifiedFieldTraceReport(lower > 0.0f ? UnifiedFieldTraceMiss : UnifiedFieldTraceUnresolved,
                                           evaluations);
        if (!(lower > 0.0f))
            return UnifiedFieldTraceReport(UnifiedFieldTraceUnresolved,evaluations);

        precise float stepInParameters = lower * inverseSpeedLimit;
        if (!(stepInParameters > 0.0f) || !UnifiedFieldTraceSupported(stepInParameters))
            return UnifiedFieldTraceReport(UnifiedFieldTraceUnresolved,evaluations);
        precise float sum = t + stepInParameters;
        if (!UnifiedFieldFinite(sum))
            return UnifiedFieldTraceReport(UnifiedFieldTraceUnresolved,evaluations);
        const float next = min(q.directionEnd.w,UnifiedFieldTraceDown(sum));
        if (!(next > t))
            return UnifiedFieldTraceReport(UnifiedFieldTraceUnresolved,evaluations);
        t = next;
    }
    return UnifiedFieldTraceReport(UnifiedFieldTraceUnresolved,evaluations);
}

bool UnifiedFieldTraceTight(float lo, float hi, float parameterTolerance)
{
    precise float width = hi-lo;
    return width > 0.0f && UnifiedFieldTraceSupported(width) && UnifiedFieldTraceUp(width) <= parameterTolerance;
}

void UnifiedFieldTraceNarrow(float t, UnifiedFieldSample sample, int side, int loSide,
                             inout float lo, inout UnifiedFieldSample a, inout float hi, inout UnifiedFieldSample b)
{
    if (side == loSide)
    {
        lo = t;
        a = sample;
    }
    else
    {
        hi = t;
        b = sample;
    }
}

// Separate proof of SOME crossing in a caller-supplied interval, not the
// first hit of a potentially multiply-crossing segment. It never treats a
// near-zero lower bound or uncertain same-sign endpoints as a proof.
UnifiedFieldTraceResult UnifiedFieldTraceBracket(StructuredBuffer<UnifiedFieldNode> nodes, UnifiedFieldTraceQuery q)
{
    float inverseSpeedLimit;
    float lo = q.originStart.w;
    float hi = q.directionEnd.w;
    if (!UnifiedFieldTraceValidate(q,inverseSpeedLimit) || !(lo < hi))
        return UnifiedFieldTraceReport(UnifiedFieldTraceInvalid,0u);

    uint evaluations = 0u;
    UnifiedFieldSample a,b;
    uint read = UnifiedFieldTraceRead(nodes,q,lo,evaluations,a);
    if (read != UnifiedFieldTraceHit)
        return UnifiedFieldTraceReport(read,evaluations);
    read = UnifiedFieldTraceRead(nodes,q,hi,evaluations,b);
    if (read != UnifiedFieldTraceHit)
        return UnifiedFieldTraceReport(read,evaluations);
    const float error = q.upperError.w;
    const int loSide = UnifiedFieldTraceSide(a,error);
    if (loSide == 0 || UnifiedFieldTraceSide(b,error) != -loSide)
        return UnifiedFieldTraceReport(UnifiedFieldTraceUnresolved,evaluations);

    precise float parameterTolerance = q.lowerTolerance.w * inverseSpeedLimit;
    if (!(parameterTolerance > 0.0f) || !UnifiedFieldTraceSupported(parameterTolerance))
        return UnifiedFieldTraceReport(UnifiedFieldTraceUnresolved,evaluations);

    [loop]
    for (uint step = 0u; step <= q.programBudget.z; ++step)
    {
        if (UnifiedFieldTraceTight(lo,hi,parameterTolerance))
        {
            if (loSide < 0)
                return UnifiedFieldTraceAccept(UnifiedFieldTraceVerifiedBracket,evaluations,a.material,lo,lo,hi);
            return UnifiedFieldTraceAccept(UnifiedFieldTraceVerifiedBracket,evaluations,b.material,hi,lo,hi);
        }

        precise float mid = lo + (hi-lo)*0.5f;
        if (!(mid > lo && mid < hi))
            return UnifiedFieldTraceReport(UnifiedFieldTraceUnresolved,evaluations);
        UnifiedFieldSample sample;
        read = UnifiedFieldTraceRead(nodes,q,mid,evaluations,sample);
        if (read != UnifiedFieldTraceHit)
            return UnifiedFieldTraceReport(read,evaluations);
        int side = UnifiedFieldTraceSide(sample,error);
        if (side != 0)
        {
            UnifiedFieldTraceNarrow(mid,sample,side,loSide,lo,a,hi,b);
            continue;
        }

        // Midpoint may be a whole uncertain band. Probe quarters without
        // advancing either endpoint unless its strict sign is established.
        precise float left = lo + (mid-lo)*0.5f;
        precise float right = mid + (hi-mid)*0.5f;
        if (!(left > lo && right < hi))
            return UnifiedFieldTraceReport(UnifiedFieldTraceUnresolved,evaluations);
        read = UnifiedFieldTraceRead(nodes,q,left,evaluations,sample);
        if (read != UnifiedFieldTraceHit)
            return UnifiedFieldTraceReport(read,evaluations);
        side = UnifiedFieldTraceSide(sample,error);
        if (side != 0)
        {
            UnifiedFieldTraceNarrow(left,sample,side,loSide,lo,a,hi,b);
            continue;
        }
        read = UnifiedFieldTraceRead(nodes,q,right,evaluations,sample);
        if (read != UnifiedFieldTraceHit)
            return UnifiedFieldTraceReport(read,evaluations);
        side = UnifiedFieldTraceSide(sample,error);
        if (side == 0)
            return UnifiedFieldTraceReport(UnifiedFieldTraceUnresolved,evaluations);
        UnifiedFieldTraceNarrow(right,sample,side,loSide,lo,a,hi,b);
    }
    return UnifiedFieldTraceReport(UnifiedFieldTraceUnresolved,evaluations);
}

#endif
