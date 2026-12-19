#ifndef UNIFIED_FIELD_EVALUATION_HLSLI
#define UNIFIED_FIELD_EVALUATION_HLSLI

#include "UnifiedFieldOps.hlsli"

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
