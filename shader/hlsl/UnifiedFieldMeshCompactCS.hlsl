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

// Host must clear both status DWORDs (errors, approved cells), make prior
// EmitMesh and scan writes visible, and bind the same views to both passes.
// Dispatch (ceil(cellCount/64),1,1) once, UAV barrier, then dispatch CompactMesh
// over the same full range. Do not publish or draw from this compute pass.
[numthreads(64, 1, 1)]
void ValidateCompaction(uint3 dispatch : SV_DispatchThreadID)
{
    uint bytes;
    UnifiedFieldCompactStatus.GetDimensions(bytes);
    if (bytes < 8u || any(dispatch.yz != 0u))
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
void CompactMesh(uint3 dispatch : SV_DispatchThreadID)
{
    const uint i = dispatch.x;
    uint bytes;
    UnifiedFieldCompactStatus.GetDimensions(bytes);
    if (bytes < 8u || i >= UnifiedFieldCompactCells || any(dispatch.yz != 0u))
        return;
    if (!UnifiedFieldMeshReservationsReady(UnifiedFieldCompactStatus.Load2(0u), UnifiedFieldCompactCells) ||
        !UnifiedFieldMeshCompactBuffers())
        return;

    const uint2 actual = UnifiedFieldCompactActualWork[i];
    uint sourceBegin, packedBegin;
    if (!UnifiedFieldMeshCompactReadCell(i, actual, sourceBegin, packedBegin))
        return;
    [loop]
    for (uint face = 0u; face < actual.x; ++face)
        UnifiedFieldCompactTriangles[packedBegin + face] = UnifiedFieldCompactSource[sourceBegin + face];
}
#endif
#endif
