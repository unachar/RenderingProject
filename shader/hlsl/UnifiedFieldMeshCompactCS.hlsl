#ifndef UNIFIED_FIELD_MESH_COMPACT_CS_HLSL
#define UNIFIED_FIELD_MESH_COMPACT_CS_HLSL

#define UNIFIED_FIELD_MESH_EMIT_LIBRARY
#include "UnifiedFieldMeshEmitCS.hlsl"
#undef UNIFIED_FIELD_MESH_EMIT_LIBRARY

bool UnifiedFieldMeshCompactLayout(uint cells, uint sourceReserved, uint packedTotal)
{
    if (cells == 0u || cells > UnifiedFieldMeshMaxCells)
        return false;
    return sourceReserved <= 12u * cells && packedTotal <= sourceReserved;
}

bool UnifiedFieldMeshCompactCell(uint2 actual, uint sourceBegin, uint sourceEnd, uint sourceTotal,
                                 uint packedBegin, uint packedEnd, uint packedTotal, bool first)
{
    if (actual.y != 0u || sourceEnd < sourceBegin)
        return false;
    const uint candidateWidth = sourceEnd - sourceBegin;
    return actual.x <= candidateWidth &&
           UnifiedFieldMeshReservation(sourceBegin, candidateWidth, sourceEnd, sourceTotal, first) &&
           UnifiedFieldMeshReservation(packedBegin, actual.x, packedEnd, packedTotal, first);
}

#ifndef UNIFIED_FIELD_MESH_COMPACT_LIBRARY
// Input work and reserved source triangles are the completed output of EmitMesh.
// The caller supplies a separate exclusive prefix of Work.x in cell order.
// Reserve 48-byte structured views. Source and destination must be distinct,
// non-overlapping resources; compacting in-place is not supported.
// b0 and all input views/data must stay immutable across both passes.
StructuredBuffer<uint2> UnifiedFieldCompactActualWork : register(t0);
StructuredBuffer<uint> UnifiedFieldCompactCandidateOffsets : register(t1);
StructuredBuffer<uint> UnifiedFieldCompactActualOffsets : register(t2);
StructuredBuffer<UnifiedFieldMeshTriangle> UnifiedFieldCompactSource : register(t3);
RWStructuredBuffer<UnifiedFieldMeshTriangle> UnifiedFieldCompactTriangles : register(u0);
RWByteAddressBuffer UnifiedFieldCompactStatus : register(u1);

cbuffer UnifiedFieldMeshCompactConstants : register(b0)
{
    uint UnifiedFieldCompactCells;
    uint UnifiedFieldCompactSourceReserved;
    uint UnifiedFieldCompactPackedTotal;
    uint UnifiedFieldCompactPadding;
};

static const uint UnifiedFieldCompactStatusBytes = 16u;
static const uint UnifiedFieldCompactCompletedCells = 8u;
static const uint UnifiedFieldCompactWrittenTriangles = 12u;
// At most 64 cells and 64*12 triangles per group: the 7-bit cell sum
// never carries into the upper (triangle count) bits.
static const uint UnifiedFieldCompactCellBits = 7u;
groupshared uint UnifiedFieldCompactGroupReady;
groupshared uint UnifiedFieldCompactGroupProof;

bool UnifiedFieldMeshCompactBuffers()
{
    uint work, workStride, candidateOffsets, candidateStride, actualOffsets, actualStride;
    uint source, sourceStride, destination, destinationStride;
    UnifiedFieldCompactActualWork.GetDimensions(work, workStride);
    UnifiedFieldCompactCandidateOffsets.GetDimensions(candidateOffsets, candidateStride);
    UnifiedFieldCompactActualOffsets.GetDimensions(actualOffsets, actualStride);
    UnifiedFieldCompactSource.GetDimensions(source, sourceStride);
    UnifiedFieldCompactTriangles.GetDimensions(destination, destinationStride);
    const uint cells = UnifiedFieldCompactCells;
    return UnifiedFieldMeshCompactLayout(cells, UnifiedFieldCompactSourceReserved, UnifiedFieldCompactPackedTotal) &&
           workStride == 8u && candidateStride == 4u && actualStride == 4u &&
           sourceStride == 48u && destinationStride == 48u &&
           work >= cells && candidateOffsets >= cells && actualOffsets >= cells &&
           source >= UnifiedFieldCompactSourceReserved && destination >= UnifiedFieldCompactPackedTotal;
}

// Check both start/end chains. The source widths include holes but never
// overlap, and the destination widths equal actual counts with no gaps.
bool UnifiedFieldMeshCompactReadCell(uint i, uint2 actual, out uint sourceBegin, out uint packedBegin)
{
    sourceBegin = UnifiedFieldCompactCandidateOffsets[i];
    packedBegin = UnifiedFieldCompactActualOffsets[i];
    uint sourceEnd = UnifiedFieldCompactSourceReserved;
    uint packedEnd = UnifiedFieldCompactPackedTotal;
    [branch]
    if (i + 1u < UnifiedFieldCompactCells)
    {
        sourceEnd = UnifiedFieldCompactCandidateOffsets[i + 1u];
        packedEnd = UnifiedFieldCompactActualOffsets[i + 1u];
    }
    return UnifiedFieldMeshCompactCell(actual, sourceBegin, sourceEnd, UnifiedFieldCompactSourceReserved,
                                       packedBegin, packedEnd, UnifiedFieldCompactPackedTotal, i == 0u);
}

// Host must clear all four status DWORDs (errors, validated cells,
// completed cells, written triangles) and make prior EmitMesh/scan/clear
// writes visible. Keep all views and inputs immutable through both passes.
// Use Dispatch(ceil(cellCount/64),1,1) exactly once for ValidateCompaction,
// then a UAV barrier and the same full-range Dispatch for CompactMesh.
// The packed payload stays private until a UAV barrier and state transition
// as needed, and status readback after the job fence confirms both cell counts
// and the written triangle count exactly match the validated layout.
[numthreads(64, 1, 1)]
void ValidateCompaction(uint3 dispatch : SV_DispatchThreadID)
{
    uint bytes;
    UnifiedFieldCompactStatus.GetDimensions(bytes);
    if (bytes < UnifiedFieldCompactStatusBytes || any(dispatch.yz != 0u))
        return;
    const uint i = dispatch.x;
    uint ignored;
    if (!UnifiedFieldMeshCompactBuffers())
    {
        if (i == 0u)
            UnifiedFieldCompactStatus.InterlockedOr(0u, UnifiedFieldMeshInvalidLayout, ignored);
        return;
    }
    if (i >= UnifiedFieldCompactCells)
        return;
    const uint2 actual = UnifiedFieldCompactActualWork[i];
    uint sourceBegin, packedBegin;
    if (UnifiedFieldMeshCompactReadCell(i, actual, sourceBegin, packedBegin))
        UnifiedFieldCompactStatus.InterlockedAdd(4u, 1u, ignored);
    else
        UnifiedFieldCompactStatus.InterlockedOr(0u, actual.y | UnifiedFieldMeshInvalidReservation, ignored);
}

[numthreads(64, 1, 1)]
void CompactMesh(uint3 dispatch : SV_DispatchThreadID, uint lane : SV_GroupIndex)
{
    const uint i = dispatch.x;
    if (lane == 0u)
    {
        UnifiedFieldCompactGroupReady = 0u;
        UnifiedFieldCompactGroupProof = 0u;
        uint bytes;
        UnifiedFieldCompactStatus.GetDimensions(bytes);
        [branch]
        if (bytes >= UnifiedFieldCompactStatusBytes && i < UnifiedFieldCompactCells && all(dispatch.yz == 0u))
        {
            // Only inspect the prior pass's two immutable DWORDs, never
            // the concurrently incremented copy counters at offsets 8/12.
            if (UnifiedFieldMeshReservationsReady(UnifiedFieldCompactStatus.Load2(0u), UnifiedFieldCompactCells) &&
                UnifiedFieldMeshCompactBuffers())
                UnifiedFieldCompactGroupReady = 1u;
        }
    }
    GroupMemoryBarrierWithGroupSync();
    if (UnifiedFieldCompactGroupReady == 0u)
        return;

    // Tail lanes must reach the group sync too. Count an empty valid cell so
    // a missing empty dispatch tail cannot masquerade as full completion.
    uint ignored;
    if (i < UnifiedFieldCompactCells)
    {
        const uint2 actual = UnifiedFieldCompactActualWork[i];
        uint sourceBegin, packedBegin;
        if (UnifiedFieldMeshCompactReadCell(i, actual, sourceBegin, packedBegin))
        {
            [loop]
            for (uint face = 0u; face < actual.x; ++face)
                UnifiedFieldCompactTriangles[packedBegin + face] = UnifiedFieldCompactSource[sourceBegin + face];
            InterlockedAdd(UnifiedFieldCompactGroupProof, 1u | (actual.x << UnifiedFieldCompactCellBits), ignored);
        }
    }
    GroupMemoryBarrierWithGroupSync();
    if (lane == 0u && UnifiedFieldCompactGroupProof != 0u)
    {
        const uint packed = UnifiedFieldCompactGroupProof;
        UnifiedFieldCompactStatus.InterlockedAdd(UnifiedFieldCompactCompletedCells,
            packed & ((1u << UnifiedFieldCompactCellBits) - 1u), ignored);
        const uint triangles = packed >> UnifiedFieldCompactCellBits;
        if (triangles != 0u)
            UnifiedFieldCompactStatus.InterlockedAdd(UnifiedFieldCompactWrittenTriangles, triangles, ignored);
    }
}
#endif
#endif
