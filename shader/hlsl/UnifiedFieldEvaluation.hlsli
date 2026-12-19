#ifndef UNIFIED_FIELD_EVALUATION_HLSLI
#define UNIFIED_FIELD_EVALUATION_HLSLI

// Scalar surface subset of source/rendering/field/fieldcore.h.
// "Exact" describes the mathematical formula in a shared, local 32-bit
// float metric. It does not certify a rounded result as a no-overshoot step.
static const uint UnifiedFieldSignedSurface = 0u;
static const uint UnifiedFieldInvalidKind = 0xffffffffu; // Internal invalid record, never serialized as a FieldKind.
static const uint UnifiedFieldDistanceNone = 0u;
static const uint UnifiedFieldDistanceConservative = 1u;
static const uint UnifiedFieldDistanceExact = 2u;

static const uint UnifiedFieldSphereOp = 0u;
static const uint UnifiedFieldBoxOp = 1u;
static const uint UnifiedFieldRoundedBoxOp = 2u;
static const uint UnifiedFieldCapsuleOp = 3u;
static const uint UnifiedFieldPlaneOp = 4u;
static const uint UnifiedFieldGyroidOp = 5u;
static const uint UnifiedFieldUnionOp = 6u;
static const uint UnifiedFieldDifferenceOp = 7u;
static const uint UnifiedFieldMaxNodes = 32u;

struct UnifiedFieldSample
{
    float value;   // Negative inside, positive outside.
    uint material;
    uint kind;
    uint quality;
};

// 48-byte StructuredBuffer element. Nodes are topologically sorted per
// contiguous program; child indices in meta.zw are local, not buffer offsets.
// Sphere        a.xyz center, a.w radius.
// Box           a.xyz center, b.xyz half extents.
// RoundedBox    a.xyz center, a.w radius, b.xyz inner half extents.
// Capsule       a.xyz endpoint, b.xyz endpoint, a.w radius.
// Plane         a.xyz anchor, b.xyz outward normal.
// Gyroid        a.xyz center, a.w angular frequency, b.x isovalue.
// meta.x opcode, meta.y primitive material, meta.zw binary operands.
struct UnifiedFieldNode
{
    float4 a;
    float4 b;
    uint4 meta;
};

bool UnifiedFieldFinite(float value)
{
    // A bit check remains explicit in optimized HLSL, even under assumptions
    // that would let arithmetic simplifications erase NaN comparisons.
    return (asuint(value) & 0x7f800000u) != 0x7f800000u;
}

bool UnifiedFieldFinite3(float3 value)
{
    return UnifiedFieldFinite(value.x) && UnifiedFieldFinite(value.y) && UnifiedFieldFinite(value.z);
}

UnifiedFieldSample UnifiedFieldInvalid()
{
    UnifiedFieldSample result = {0.0f, 0u, UnifiedFieldInvalidKind, UnifiedFieldDistanceNone};
    return result;
}

bool UnifiedFieldValid(UnifiedFieldSample sample)
{
    return sample.kind == UnifiedFieldSignedSurface && sample.quality <= UnifiedFieldDistanceExact &&
           UnifiedFieldFinite(sample.value);
}

UnifiedFieldSample UnifiedFieldSigned(float value, uint material, uint quality)
{
    if (!UnifiedFieldFinite(value) || quality > UnifiedFieldDistanceExact)
        return UnifiedFieldInvalid();
    UnifiedFieldSample result = {value, material, UnifiedFieldSignedSurface, quality};
    return result;
}

float UnifiedFieldScaledLength(float3 v)
{
    // Avoid overflow of dot(v,v) for otherwise representable local lengths.
    const float scale = max(max(abs(v.x), abs(v.y)), abs(v.z));
    if (scale == 0.0f)
        return 0.0f;
    return scale * length(v / scale);
}

UnifiedFieldSample UnifiedFieldSphere(float3 p, float3 center, float radius, uint material)
{
    const float3 v = p - center;
    if (!UnifiedFieldFinite3(v) || !UnifiedFieldFinite(radius) || radius <= 0.0f)
        return UnifiedFieldInvalid();
    return UnifiedFieldSigned(UnifiedFieldScaledLength(v) - radius, material, UnifiedFieldDistanceExact);
}

UnifiedFieldSample UnifiedFieldRoundedBox(float3 p, float3 center, float3 halfExtent, float radius, uint material)
{
    const float3 v = p - center;
    if (!UnifiedFieldFinite3(v) || !UnifiedFieldFinite3(halfExtent) || any(halfExtent <= 0.0f) ||
        !UnifiedFieldFinite(radius) || radius < 0.0f)
        return UnifiedFieldInvalid();
    const float3 q = abs(v) - halfExtent;
    const float side = max(max(q.x, q.y), q.z);
    const float distance = UnifiedFieldScaledLength(max(q, 0.0f)) + min(side, 0.0f) - radius;
    return UnifiedFieldSigned(distance, material, UnifiedFieldDistanceExact);
}

UnifiedFieldSample UnifiedFieldCapsule(float3 p, float3 a, float3 b, float radius, uint material)
{
    const float3 axis = b - a;
    const float3 v = p - a;
    if (!UnifiedFieldFinite3(axis) || !UnifiedFieldFinite3(v) || !UnifiedFieldFinite(radius) || radius <= 0.0f)
        return UnifiedFieldInvalid();
    const float axisLength = UnifiedFieldScaledLength(axis);
    if (!UnifiedFieldFinite(axisLength))
        return UnifiedFieldInvalid();
    if (axisLength == 0.0f)
        return UnifiedFieldSphere(p, a, radius, material);
    const float3 unitAxis = axis / axisLength;
    const float along = dot(v, unitAxis);
    if (!UnifiedFieldFinite(along))
        return UnifiedFieldInvalid();
    if (along <= 0.0f)
        return UnifiedFieldSphere(p, a, radius, material);
    if (along >= axisLength)
        return UnifiedFieldSphere(p, b, radius, material);
    const float3 toAxis = v - along * unitAxis;
    if (!UnifiedFieldFinite3(toAxis))
        return UnifiedFieldInvalid();
    return UnifiedFieldSigned(UnifiedFieldScaledLength(toAxis) - radius, material, UnifiedFieldDistanceExact);
}

UnifiedFieldSample UnifiedFieldPlane(float3 p, float3 anchor, float3 normal, uint material)
{
    const float3 v = p - anchor;
    if (!UnifiedFieldFinite3(v) || !UnifiedFieldFinite3(normal))
        return UnifiedFieldInvalid();
    const float scale = max(max(abs(normal.x), abs(normal.y)), abs(normal.z));
    if (scale == 0.0f)
        return UnifiedFieldInvalid();
    return UnifiedFieldSigned(dot(v, normalize(normal / scale)), material, UnifiedFieldDistanceExact);
}

UnifiedFieldSample UnifiedFieldGyroid(float3 p, float3 center, float frequency, float isoValue, uint material)
{
    const float3 phase = (p - center) * frequency;
    if (!UnifiedFieldFinite3(phase) || !UnifiedFieldFinite(frequency) || frequency <= 0.0f || !UnifiedFieldFinite(isoValue))
        return UnifiedFieldInvalid();
    // General signed implicit surface, never a lower bound on distance.
    return UnifiedFieldSigned(dot(sin(phase), cos(phase.yzx)) - isoValue, material, UnifiedFieldDistanceNone);
}

UnifiedFieldSample UnifiedFieldCombine(UnifiedFieldSample a, UnifiedFieldSample b, bool subtract)
{
    if (!UnifiedFieldValid(a) || !UnifiedFieldValid(b))
        return UnifiedFieldInvalid();
    if (subtract)
        b.value = -b.value;
    // Ties take A; difference takes B's material on its exposed cut surface.
    const bool takeA = subtract ? a.value >= b.value : a.value <= b.value;
    UnifiedFieldSample result = a;
    if (!takeA)
        result = b;
    result.quality = a.quality == UnifiedFieldDistanceNone || b.quality == UnifiedFieldDistanceNone
                         ? UnifiedFieldDistanceNone : UnifiedFieldDistanceConservative;
    return result;
}

UnifiedFieldSample UnifiedFieldLeaf(UnifiedFieldNode node, float3 p)
{
    const uint material = node.meta.y;
    switch (node.meta.x)
    {
    case UnifiedFieldSphereOp: return UnifiedFieldSphere(p, node.a.xyz, node.a.w, material);
    case UnifiedFieldBoxOp: return UnifiedFieldRoundedBox(p, node.a.xyz, node.b.xyz, 0.0f, material);
    case UnifiedFieldRoundedBoxOp: return UnifiedFieldRoundedBox(p, node.a.xyz, node.b.xyz, node.a.w, material);
    case UnifiedFieldCapsuleOp: return UnifiedFieldCapsule(p, node.a.xyz, node.b.xyz, node.a.w, material);
    case UnifiedFieldPlaneOp: return UnifiedFieldPlane(p, node.a.xyz, node.b.xyz, material);
    case UnifiedFieldGyroidOp: return UnifiedFieldGyroid(p, node.a.xyz, node.a.w, node.b.x, material);
    default: return UnifiedFieldInvalid();
    }
}

// Reference evaluator for exactly one program. No descriptors/registers are
// reserved by this include. Fixed scratch and bounded reads at any node count.
UnifiedFieldSample UnifiedFieldEvaluate(StructuredBuffer<UnifiedFieldNode> nodes, uint firstNode,
                                        uint nodeCount, float3 p)
{
    uint actualCount, stride;
    nodes.GetDimensions(actualCount, stride);
    if (stride != 48u || nodeCount == 0u || nodeCount > UnifiedFieldMaxNodes ||
        firstNode > actualCount || nodeCount > actualCount - firstNode || !UnifiedFieldFinite3(p))
        return UnifiedFieldInvalid();

    UnifiedFieldSample values[UnifiedFieldMaxNodes];
    [loop]
    for (uint i = 0u; i < nodeCount; ++i)
    {
        const UnifiedFieldNode node = nodes[firstNode + i];
        UnifiedFieldSample value;
        if (node.meta.x == UnifiedFieldUnionOp || node.meta.x == UnifiedFieldDifferenceOp)
        {
            // Only previous entries have been written. No forward edges/cycles.
            if (node.meta.z >= i || node.meta.w >= i)
                return UnifiedFieldInvalid();
            value = UnifiedFieldCombine(values[node.meta.z], values[node.meta.w],
                                        node.meta.x == UnifiedFieldDifferenceOp);
        }
        else
            value = UnifiedFieldLeaf(node, p);
        if (!UnifiedFieldValid(value))
            return UnifiedFieldInvalid();
        values[i] = value;
    }
    return values[nodeCount - 1u];
}

#endif
