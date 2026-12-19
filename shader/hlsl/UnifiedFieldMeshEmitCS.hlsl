#ifndef UNIFIED_FIELD_MESH_EMIT_CS_HLSL
#define UNIFIED_FIELD_MESH_EMIT_CS_HLSL
#define UNIFIED_FIELD_MESH_CLASSIFY_LIBRARY
#include "UnifiedFieldMeshClassifyCS.hlsl"
#undef UNIFIED_FIELD_MESH_CLASSIFY_LIBRARY

// Output is nonindexed triangle position data in local lattice units, not a
// Draw vertex layout. All vertices have w=1. Use the same positive affine
// grid transform to map both sampling and positions into field-space units.
// Features that collapse at the float lattice position precision are omitted.
struct UnifiedFieldMeshTriangle
{
    float4 a;
    float4 b;
    float4 c;
};

static const uint UnifiedFieldMeshInvalidReservation = 4u;
static const uint UnifiedFieldMeshMaxCandidates = 12u * UnifiedFieldMeshMaxCells;
static const uint4 UnifiedFieldMeshTets[6] = {
    uint4(0,1,3,7), uint4(0,1,5,7), uint4(0,2,3,7),
    uint4(0,2,6,7), uint4(0,4,5,7), uint4(0,4,6,7)
};

bool UnifiedFieldMeshReservation(uint offset, uint count, uint nextOffset, uint total, bool first)
{
    if (total > UnifiedFieldMeshMaxCandidates || count > 12u || offset > total ||
        (first && offset != 0u))
        return false;
    return count <= total - offset && nextOffset == offset + count;
}

bool UnifiedFieldMeshReservationsReady(uint2 status, uint cells)
{
    return status.x == 0u && status.y == cells && cells != 0u;
}

uint3 UnifiedFieldMeshCornerOffset(uint corner)
{
    return uint3(corner & 1u, (corner >> 1u) & 1u, (corner >> 2u) & 1u);
}

float UnifiedFieldMeshEdgeFraction(uint a, uint b)
{
    const uint magnitudeA = a & 0x7fffffffu, magnitudeB = b & 0x7fffffffu;
    // +/- zero is an exact lattice-corner intersection. The caller supplies a
    // sign-changing edge, so both magnitudes cannot be zero.
    if (magnitudeA == 0u) return 0.0f;
    if (magnitudeB == 0u) return 1.0f;

    // Decompose the IEEE magnitude without float input arithmetic. This also
    // gives a useful ratio for two subnormals on hardware with flush-to-zero,
    // and avoids summing two large input magnitudes before normalizing.
    const int exponentA = int(magnitudeA >> 23u), exponentB = int(magnitudeB >> 23u);
    const uint sigA = (magnitudeA & 0x007fffffu) | (exponentA == 0 ? 0u : 0x00800000u);
    const uint sigB = (magnitudeB & 0x007fffffu) | (exponentB == 0 ? 0u : 0x00800000u);
    const int exponent = max(max(exponentA, exponentB), 1);
    const float fa = ldexp(float(sigA), max(exponentA, 1) - exponent);
    const float fb = ldexp(float(sigB), max(exponentB, 1) - exponent);
    return fa / (fa + fb);
}

float3 UnifiedFieldMeshEdge(uint bits[8], uint3 cell, uint idA, uint idB)
{
    // Corner order is also the order of the lattice node IDs. Adjacent cells
    // use identical endpoints and arithmetic for their shared face crossings.
    const uint a = min(idA, idB), b = max(idA, idB);
    const float3 p = float3(cell + UnifiedFieldMeshCornerOffset(a));
    const float3 q = float3(cell + UnifiedFieldMeshCornerOffset(b));
    return p + (q - p) * UnifiedFieldMeshEdgeFraction(bits[a], bits[b]);
}

bool UnifiedFieldMeshOrientedTriangle(float3 a, float3 b, float3 c, float3 towardAir,
                                      out UnifiedFieldMeshTriangle outputFace)
{
    const float orientation = dot(cross(b - a, c - a), towardAir);
    // Exact zero edges can coalesce. Near a collapsed float result, never
    // emit an exactly zero-area or numerically unoriented triangle.
    outputFace.a = float4(a, 1.0f);
    outputFace.b = float4(orientation < 0.0f ? c : b, 1.0f);
    outputFace.c = float4(orientation < 0.0f ? b : c, 1.0f);
    return orientation != 0.0f;
}

// Same case/order as FieldSurface::detail::polygonizeTet. Call only with
// previously finite-checked bits, a canonical tet, and a bounded cell index.
uint UnifiedFieldMeshEmitTet(uint bits[8], uint3 cell, uint4 corners,
                            out UnifiedFieldMeshTriangle first, out UnifiedFieldMeshTriangle second)
{
    first.a = first.b = first.c = 0.0f;
    second = first;
    uint4 inside = 0u, air = 0u;
    uint ni = 0u, na = 0u;
    [unroll]
    for (uint j = 0u; j < 4u; ++j)
    {
        const uint corner = corners[j];
        if (bits[corner] > 0x80000000u)
            inside[ni++] = corner;
        else
            air[na++] = corner;
    }
    if (ni == 0u || na == 0u)
        return 0u;
    const float3 towardAir = float3(UnifiedFieldMeshCornerOffset(air.x)) - float3(UnifiedFieldMeshCornerOffset(inside.x));
    if (ni == 2u)
    {
        const float3 a = UnifiedFieldMeshEdge(bits, cell, inside.x, air.x);
        const float3 b = UnifiedFieldMeshEdge(bits, cell, inside.x, air.y);
        const float3 c = UnifiedFieldMeshEdge(bits, cell, inside.y, air.y);
        const float3 d = UnifiedFieldMeshEdge(bits, cell, inside.y, air.x);
        const bool goodA = UnifiedFieldMeshOrientedTriangle(a, b, c, towardAir, first);
        const bool goodB = UnifiedFieldMeshOrientedTriangle(a, c, d, towardAir, second);
        if (!goodA && goodB)
            first = second;
        return (goodA ? 1u : 0u) + (goodB ? 1u : 0u);
    }

    const uint pivot = ni == 1u ? inside.x : air.x;
    const uint3 other = ni == 1u ? air.xyz : inside.xyz;
    return UnifiedFieldMeshOrientedTriangle(
        UnifiedFieldMeshEdge(bits, cell, pivot, other.x),
        UnifiedFieldMeshEdge(bits, cell, pivot, other.y),
        UnifiedFieldMeshEdge(bits, cell, pivot, other.z), towardAir, first) ? 1u : 0u;
}

#ifndef UNIFIED_FIELD_MESH_EMIT_LIBRARY
StructuredBuffer<float> UnifiedFieldEmitNodeSamples : register(t0);
StructuredBuffer<uint2> UnifiedFieldCandidates : register(t1);
StructuredBuffer<uint> UnifiedFieldCandidateOffsets : register(t2);
RWStructuredBuffer<UnifiedFieldMeshTriangle> UnifiedFieldTriangles : register(u0);
RWStructuredBuffer<uint2> UnifiedFieldActualWork : register(u1);
RWByteAddressBuffer UnifiedFieldReservationStatus : register(u2);

cbuffer UnifiedFieldMeshEmitConstants : register(b0)
{
    uint3 UnifiedFieldEmitCells;
    uint UnifiedFieldTotalReserved;
};

bool UnifiedFieldMeshEmitBuffers(uint4 layout)
{
    uint nodes, nodeStride, candidates, candidateStride, offsets, offsetStride;
    uint triangles, triangleStride, actual, actualStride;
    UnifiedFieldEmitNodeSamples.GetDimensions(nodes, nodeStride);
    UnifiedFieldCandidates.GetDimensions(candidates, candidateStride);
    UnifiedFieldCandidateOffsets.GetDimensions(offsets, offsetStride);
    UnifiedFieldTriangles.GetDimensions(triangles, triangleStride);
    UnifiedFieldActualWork.GetDimensions(actual, actualStride);
    return layout.x != 0u && nodes >= layout.w && nodeStride == 4u &&
           candidates >= layout.x && candidateStride == 8u && offsets >= layout.x && offsetStride == 4u &&
           triangles >= UnifiedFieldTotalReserved && triangleStride == 48u && actual >= layout.x && actualStride == 8u &&
           UnifiedFieldTotalReserved <= 12u * layout.x;
}

// Clear both status dwords to zero. Dispatch ceil(cellCount/64) groups.
// A valid, disjoint reservation chain is proven by checking every adjacent
// edge plus the endpoints, without duplicating the prefix scan.
[numthreads(64, 1, 1)]
void ValidateReservations(uint3 dispatch : SV_DispatchThreadID)
{
    uint bytes;
    UnifiedFieldReservationStatus.GetDimensions(bytes);
    if (bytes < 8u || any(dispatch.yz != 0u))
        return;
    const uint i = dispatch.x;
    const uint4 layout = UnifiedFieldMeshLayout(UnifiedFieldEmitCells);
    uint ignored;
    if (!UnifiedFieldMeshEmitBuffers(layout))
    {
        if (i == 0u)
            UnifiedFieldReservationStatus.InterlockedOr(0u, UnifiedFieldMeshInvalidLayout, ignored);
        return;
    }
    if (i >= layout.x)
        return;
    const uint2 candidate = UnifiedFieldCandidates[i];
    uint next = UnifiedFieldTotalReserved;
    [branch]
    if (i + 1u < layout.x)
        next = UnifiedFieldCandidateOffsets[i + 1u];
    const bool valid = candidate.y == 0u && UnifiedFieldMeshReservation(UnifiedFieldCandidateOffsets[i],
                                                                       candidate.x, next, UnifiedFieldTotalReserved, i == 0u);
    const uint laneErrors = valid ? 0u : candidate.y | UnifiedFieldMeshInvalidReservation;
#if defined(UNIFIED_FIELD_MESH_VALIDATE_WAVE_OPS)
    // Only select this variant when D3D12_OPTIONS1.WaveOps is supported.
    // Combine active lanes before atomics; this is validation, not a scan.
    const uint errors = WaveActiveBitOr(laneErrors);
    const uint validated = WaveActiveCountBits(valid);
    const bool commitLane = WaveIsFirstLane();
#else
    const uint errors = laneErrors;
    const uint validated = valid ? 1u : 0u;
    const bool commitLane = true;
#endif
    if (commitLane)
    {
        if (errors != 0u)
            UnifiedFieldReservationStatus.InterlockedOr(0u, errors, ignored);
        if (validated != 0u)
            UnifiedFieldReservationStatus.InterlockedAdd(4u, validated, ignored);
    }
}

// Insert a UAV barrier after ValidateReservations; do not change the input
// buffers, dimensions, or reservation total between those two dispatches.
// No triangle writes if validation was partial or invalid. ActualWork.x is
// the emitted count in each reservation's prefix; ActualWork.y is an error
// flag. Reject any error before compaction. Never draw candidate holes.
[numthreads(64, 1, 1)]
void EmitMesh(uint3 dispatch : SV_DispatchThreadID)
{
    uint actual, actualStride, statusBytes;
    UnifiedFieldActualWork.GetDimensions(actual, actualStride);
    UnifiedFieldReservationStatus.GetDimensions(statusBytes);
    const uint i = dispatch.x;
    if (actualStride != 8u || i >= actual || i >= UnifiedFieldMeshMaxCells || any(dispatch.yz != 0u))
        return;
    const uint4 layout = UnifiedFieldMeshLayout(UnifiedFieldEmitCells);
    if (statusBytes < 8u || !UnifiedFieldMeshEmitBuffers(layout))
    {
        UnifiedFieldActualWork[i] = uint2(0u, UnifiedFieldMeshInvalidLayout);
        return;
    }
    if (i >= layout.x)
        return;
    const uint2 scanStatus = UnifiedFieldReservationStatus.Load2(0u);
    if (!UnifiedFieldMeshReservationsReady(scanStatus, layout.x))
    {
        UnifiedFieldActualWork[i] = uint2(0u, scanStatus.x | UnifiedFieldMeshInvalidReservation);
        return;
    }

    const uint offset = UnifiedFieldCandidateOffsets[i];
    const uint2 candidate = UnifiedFieldCandidates[i];
    uint next = UnifiedFieldTotalReserved;
    [branch]
    if (i + 1u < layout.x)
        next = UnifiedFieldCandidateOffsets[i + 1u];
    if (candidate.y != 0u ||
        !UnifiedFieldMeshReservation(offset, candidate.x, next, UnifiedFieldTotalReserved, i == 0u))
    {
        UnifiedFieldActualWork[i] = uint2(0u, UnifiedFieldMeshInvalidReservation);
        return;
    }

    const uint row = layout.y, slab = layout.z;
    const uint base = UnifiedFieldMeshCellNodeBase(i, UnifiedFieldEmitCells, layout);
    const uint bits[8] = {
        asuint(UnifiedFieldEmitNodeSamples[base]),
        asuint(UnifiedFieldEmitNodeSamples[base + 1u]),
        asuint(UnifiedFieldEmitNodeSamples[base + row]),
        asuint(UnifiedFieldEmitNodeSamples[base + row + 1u]),
        asuint(UnifiedFieldEmitNodeSamples[base + slab]),
        asuint(UnifiedFieldEmitNodeSamples[base + slab + 1u]),
        asuint(UnifiedFieldEmitNodeSamples[base + slab + row]),
        asuint(UnifiedFieldEmitNodeSamples[base + slab + row + 1u])
    };
    const uint2 verified = UnifiedFieldMeshClassifyCorners(bits);
    if (verified.y != 0u || verified.x != candidate.x)
    {
        UnifiedFieldActualWork[i] = uint2(0u, verified.y | UnifiedFieldMeshInvalidReservation);
        return;
    }
    if (verified.x == 0u)
    {
        UnifiedFieldActualWork[i] = 0u;
        return;
    }

    const uint yz = i / UnifiedFieldEmitCells.x;
    const uint3 cell = uint3(i % UnifiedFieldEmitCells.x, yz % UnifiedFieldEmitCells.y, yz / UnifiedFieldEmitCells.y);
    uint written = 0u;
    [loop]
    for (uint tet = 0u; tet < 6u; ++tet)
    {
        UnifiedFieldMeshTriangle first, second;
        const uint count = UnifiedFieldMeshEmitTet(bits, cell, UnifiedFieldMeshTets[tet], first, second);
        if (count > verified.x - written)
        {
            UnifiedFieldActualWork[i] = uint2(0u, UnifiedFieldMeshInvalidReservation);
            return; // No write can escape even if emission and the classifier disagree.
        }
        if (count >= 1u)
            UnifiedFieldTriangles[offset + written] = first;
        if (count == 2u)
            UnifiedFieldTriangles[offset + written + 1u] = second;
        written += count;
    }
    UnifiedFieldActualWork[i] = uint2(written, 0u);
}
#endif
#endif
