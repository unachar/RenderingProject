#ifndef UNIFIED_FIELD_MESH_CLASSIFY_CS_HLSL
#define UNIFIED_FIELD_MESH_CLASSIFY_CS_HLSL

// Uniform node lattice, X-fastest, ordered exactly as FieldSurface::Extract.
// This pass computes allocation *upper bounds*, not emitted counts. Zero
// intersections can coalesce at corners, and geometric degenerates may still
// be discarded by the emitter. Downstream must compact actual emissions (or
// mark and cull unused reserved slots); never draw the prefix of these bounds.
static const uint UnifiedFieldMeshMaxCells = 64u * 64u * 64u;
static const uint UnifiedFieldMeshInvalidSample = 1u;
static const uint UnifiedFieldMeshInvalidLayout = 2u;

uint4 UnifiedFieldMeshLayout(uint3 cells)
{
    // (cell count, node row stride, node slab stride, node count).
    // Check divisors before multiplication and bound allocation to the
    // CPU extractor's default cell budget. Dimensions are CELLS, not nodes.
    if (any(cells == 0u) || any(cells > UnifiedFieldMeshMaxCells))
        return 0u;
    if (cells.x > UnifiedFieldMeshMaxCells / cells.y)
        return 0u;
    const uint cellSlab = cells.x * cells.y;
    if (cellSlab > UnifiedFieldMeshMaxCells / cells.z)
        return 0u;
    const uint3 nodes = cells + 1u;
    if (nodes.x > 0xffffffffu / nodes.y)
        return 0u;
    const uint nodeSlab = nodes.x * nodes.y;
    if (nodeSlab > 0xffffffffu / nodes.z)
        return 0u;
    return uint4(cellSlab * cells.z, nodes.x, nodeSlab, nodeSlab * nodes.z);
}

uint UnifiedFieldMeshCellNodeBase(uint index, uint3 cells, uint4 layout)
{
    // Called only after successful layout and index checks.
    const uint yz = index / cells.x;
    return (yz / cells.y) * layout.z + (yz % cells.y) * layout.y + index % cells.x;
}

uint UnifiedFieldMeshTetCandidates(uint inside, uint tet)
{
    const uint count = countbits(inside & tet);
    return min(count, 4u - count);
}

uint2 UnifiedFieldMeshClassifyCorners(uint bits[8])
{
    uint inside = 0u;
    [unroll]
    for (uint corner = 0u; corner < 8u; ++corner)
    {
        const uint f = bits[corner];
        if ((f & 0x7f800000u) == 0x7f800000u)
            return uint2(0u, UnifiedFieldMeshInvalidSample);
        // The CPU uses strictly negative f < 0. Accept -0 as outside, and
        // classify negative subnormals by their IEEE bits despite shader FTZ.
        inside |= (f > 0x80000000u ? 1u : 0u) << corner;
    }

    // Freudenthal split around the common diagonal corner 0 -> 7:
    // (0,1,3,7) (0,1,5,7) (0,2,3,7) (0,2,6,7) (0,4,5,7) (0,4,6,7).
    // Each tetrahedron contributes 0,1,2,1,0 candidates for 0..4 inside nodes.
    const uint count = UnifiedFieldMeshTetCandidates(inside, 0x8bu) +
                       UnifiedFieldMeshTetCandidates(inside, 0xa3u) +
                       UnifiedFieldMeshTetCandidates(inside, 0x8du) +
                       UnifiedFieldMeshTetCandidates(inside, 0xc5u) +
                       UnifiedFieldMeshTetCandidates(inside, 0xb1u) +
                       UnifiedFieldMeshTetCandidates(inside, 0xd1u);
    return uint2(count, 0u);
}

#ifndef UNIFIED_FIELD_MESH_CLASSIFY_LIBRARY
StructuredBuffer<float> UnifiedFieldNodeSamples : register(t0);
RWStructuredBuffer<uint2> UnifiedFieldCellWork : register(u0);

cbuffer UnifiedFieldMeshClassifyConstants : register(b0)
{
    uint3 UnifiedFieldCells;
    uint UnifiedFieldClassifyPadding;
};

// Dispatch (ceil(cellCount/64), 1, 1). Work is indexed by the same X-fastest
// order as the cell traversal. A nonzero second component rejects a chunk,
// even when other cells have valid counts. Missing/truncated input or output
// bounds mark reachable output records invalid without touching the input.
[numthreads(64, 1, 1)]
void main(uint3 dispatch : SV_DispatchThreadID)
{
    uint results, resultStride;
    UnifiedFieldCellWork.GetDimensions(results, resultStride);
    if (resultStride != 8u || dispatch.x >= results || dispatch.x >= UnifiedFieldMeshMaxCells || any(dispatch.yz != 0u))
        return;

    const uint4 layout = UnifiedFieldMeshLayout(UnifiedFieldCells);
    uint nodes, nodeStride;
    UnifiedFieldNodeSamples.GetDimensions(nodes, nodeStride);
    if (layout.x == 0u || results < layout.x || nodeStride != 4u || nodes < layout.w)
    {
        UnifiedFieldCellWork[dispatch.x] = uint2(0u, UnifiedFieldMeshInvalidLayout);
        return;
    }
    if (dispatch.x >= layout.x)
        return; // Over-dispatch must not touch padding or read past the lattice.

    const uint row = layout.y, slab = layout.z;
    const uint base = UnifiedFieldMeshCellNodeBase(dispatch.x, UnifiedFieldCells, layout);
    const uint bits[8] = {
        asuint(UnifiedFieldNodeSamples[base]),
        asuint(UnifiedFieldNodeSamples[base + 1u]),
        asuint(UnifiedFieldNodeSamples[base + row]),
        asuint(UnifiedFieldNodeSamples[base + row + 1u]),
        asuint(UnifiedFieldNodeSamples[base + slab]),
        asuint(UnifiedFieldNodeSamples[base + slab + 1u]),
        asuint(UnifiedFieldNodeSamples[base + slab + row]),
        asuint(UnifiedFieldNodeSamples[base + slab + row + 1u])
    };
    UnifiedFieldCellWork[dispatch.x] = UnifiedFieldMeshClassifyCorners(bits);
}
#endif
#endif
