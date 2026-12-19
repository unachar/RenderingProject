#ifndef UNIFIED_FIELD_MESH_SCAN_CS_HLSL
#define UNIFIED_FIELD_MESH_SCAN_CS_HLSL

#define UNIFIED_FIELD_MESH_CLASSIFY_LIBRARY
#include "UnifiedFieldMeshClassifyCS.hlsl"
#undef UNIFIED_FIELD_MESH_CLASSIFY_LIBRARY

// A 256-cell block and four adjacent block sums per lane make three dispatches
// sufficient for all 64^3 cells. The scalar workgroup scan needs no WaveOps.
static const uint UnifiedFieldScanThreads = 256u;
static const uint UnifiedFieldScanBlocksPerLane = 4u;
static const uint UnifiedFieldScanMaxTriangles = 12u * UnifiedFieldMeshMaxCells;
static const uint UnifiedFieldScanBadCount = 4u;
static const uint UnifiedFieldScanIncomplete = 8u;
static const uint UnifiedFieldScanOverBudget = 16u;

static const uint UnifiedFieldScanErrors = 0u;
static const uint UnifiedFieldScanScannedBlocks = 4u;
static const uint UnifiedFieldScanTotal = 8u;
static const uint UnifiedFieldScanApproved = 12u;
static const uint UnifiedFieldScanScatteredBlocks = 16u;
static const uint UnifiedFieldScanStatusSize = 20u;

StructuredBuffer<uint2> UnifiedFieldScanWork : register(t0); // (count <= 12, upstream error flags)
RWStructuredBuffer<uint> UnifiedFieldScanLocal : register(u0); // scratch: at least cells elements
RWStructuredBuffer<uint> UnifiedFieldScanBlockTotals : register(u1); // scratch: ceil(cells / 256)
RWStructuredBuffer<uint> UnifiedFieldScanBlockBases : register(u2); // scratch: ceil(cells / 256)
RWStructuredBuffer<uint> UnifiedFieldScanOffsets : register(u3); // final, but private until publication
RWByteAddressBuffer UnifiedFieldScanStatus : register(u4); // five DWORDs in byte-offset order above

cbuffer UnifiedFieldMeshScanConstants : register(b0)
{
    uint UnifiedFieldScanCells;
    uint UnifiedFieldScanTriangleLimit;
    uint2 UnifiedFieldScanPadding;
};

groupshared uint2 UnifiedFieldScanTree[UnifiedFieldScanThreads];
groupshared uint2 UnifiedFieldScanGroupResult;

// Every lane reaches every barrier, including lanes outside the domain.
// Upsweep accumulates (sum, bitwise-OR errors); downsweep needs only the sum.
uint UnifiedFieldScanExclusive(uint lane, uint value, uint errors, out uint2 totals)
{
    UnifiedFieldScanTree[lane] = uint2(value,errors);
    GroupMemoryBarrierWithGroupSync();
    [unroll]
    for (uint step = 1u; step < UnifiedFieldScanThreads; step <<= 1u)
    {
        const uint node = (lane + 1u) * (2u * step) - 1u;
        if (node < UnifiedFieldScanThreads)
        {
            const uint2 left = UnifiedFieldScanTree[node-step];
            const uint2 right = UnifiedFieldScanTree[node];
            UnifiedFieldScanTree[node] = uint2(left.x+right.x, left.y|right.y);
        }
        GroupMemoryBarrierWithGroupSync();
    }
    if (lane == 0u)
    {
        UnifiedFieldScanGroupResult = UnifiedFieldScanTree[UnifiedFieldScanThreads-1u];
        UnifiedFieldScanTree[UnifiedFieldScanThreads-1u].x = 0u;
    }
    GroupMemoryBarrierWithGroupSync();
    [unroll]
    for (uint step = UnifiedFieldScanThreads / 2u; step > 0u; step >>= 1u)
    {
        const uint node = (lane + 1u) * (2u * step) - 1u;
        if (node < UnifiedFieldScanThreads)
        {
            const uint left = UnifiedFieldScanTree[node-step].x;
            const uint prefix = UnifiedFieldScanTree[node].x;
            UnifiedFieldScanTree[node-step].x = prefix;
            UnifiedFieldScanTree[node].x = prefix+left;
        }
        GroupMemoryBarrierWithGroupSync();
    }
    totals = UnifiedFieldScanGroupResult;
    return UnifiedFieldScanTree[lane].x;
}

uint UnifiedFieldScanBlocks()
{
    // Valid layouts have a positive bounded cell count.
    return (UnifiedFieldScanCells + UnifiedFieldScanThreads - 1u) / UnifiedFieldScanThreads;
}

bool UnifiedFieldScanViews()
{
    const uint cells = UnifiedFieldScanCells;
    if (cells == 0u || cells > UnifiedFieldMeshMaxCells || UnifiedFieldScanTriangleLimit > UnifiedFieldScanMaxTriangles)
        return false;

    uint work, localCount, totalCount, baseCount, outputCount;
    uint workStride, localStride, totalStride, baseStride, outputStride;
    UnifiedFieldScanWork.GetDimensions(work,workStride);
    UnifiedFieldScanLocal.GetDimensions(localCount,localStride);
    UnifiedFieldScanBlockTotals.GetDimensions(totalCount,totalStride);
    UnifiedFieldScanBlockBases.GetDimensions(baseCount,baseStride);
    UnifiedFieldScanOffsets.GetDimensions(outputCount,outputStride);
    const uint blocks = UnifiedFieldScanBlocks();
    return workStride == 8u && localStride == 4u && totalStride == 4u && baseStride == 4u && outputStride == 4u &&
           work >= cells && localCount >= cells && totalCount >= blocks && baseCount >= blocks && outputCount >= cells;
}

bool UnifiedFieldScanStatusBound()
{
    uint bytes;
    UnifiedFieldScanStatus.GetDimensions(bytes);
    return bytes >= UnifiedFieldScanStatusSize;
}

void UnifiedFieldScanReport(uint flags)
{
    uint ignored;
    UnifiedFieldScanStatus.InterlockedOr(UnifiedFieldScanErrors,flags,ignored);
}

// All writable resources must be distinct and nonaliasing with Work. Keep
// all contents (except shader-owned scratch/status) and views fixed throughout.
// Clear all five status DWORDs and order that clear before the first pass.
// Dispatch ScanCells(ceil(cells/256),1,1) once; UAV barrier; ScanBlockSums
// (1,1,1) once; UAV barrier; ScatterOffsets(ceil(cells/256),1,1) once; UAV
// barrier before consuming. Only publish total/offsets if errors == 0,
// both completion counters == ceil(cells/256), approved == 1, and total
// fits the supplied limit. Do not poll counters concurrently with dispatches.
// An incomplete scatter may leave private partial offsets, never approval
// to consume. No final offset is written at all when count/flag, layout,
// budget, or a prior completion check fails.
[numthreads(256, 1, 1)]
void ScanCells(uint3 group : SV_GroupID, uint lane : SV_GroupIndex)
{
    if (any(group.yz != 0u) || !UnifiedFieldScanStatusBound())
        return;
    if (!UnifiedFieldScanViews())
    {
        if (group.x == 0u && lane == 0u)
            UnifiedFieldScanReport(UnifiedFieldMeshInvalidLayout);
        return;
    }
    if (group.x >= UnifiedFieldScanBlocks())
        return;

    const uint cell = UnifiedFieldScanThreads * group.x + lane;
    uint count = 0u;
    uint errors = 0u;
    [branch]
    if (cell < UnifiedFieldScanCells)
    {
        const uint2 work = UnifiedFieldScanWork[cell];
        errors = work.y | (work.x > 12u ? UnifiedFieldScanBadCount : 0u);
        count = errors == 0u ? work.x : 0u; // Bounds every intermediate sum.
    }

    uint2 total;
    const uint offset = UnifiedFieldScanExclusive(lane,count,errors,total);
    if (total.y == 0u && cell < UnifiedFieldScanCells)
        UnifiedFieldScanLocal[cell] = offset;
    if (lane == 0u)
    {
        if (total.y != 0u)
            UnifiedFieldScanReport(total.y);
        else
            UnifiedFieldScanBlockTotals[group.x] = total.x;
        uint ignored;
        UnifiedFieldScanStatus.InterlockedAdd(UnifiedFieldScanScannedBlocks,1u,ignored);
    }
}

[numthreads(256, 1, 1)]
void ScanBlockSums(uint3 group : SV_GroupID, uint lane : SV_GroupIndex)
{
    if (any(group != 0u) || !UnifiedFieldScanStatusBound())
        return;
    if (!UnifiedFieldScanViews())
    {
        if (lane == 0u)
            UnifiedFieldScanReport(UnifiedFieldMeshInvalidLayout);
        return;
    }
    const uint blocks = UnifiedFieldScanBlocks();
    const uint2 cellsPass = UnifiedFieldScanStatus.Load2(UnifiedFieldScanErrors);
    if (cellsPass.x != 0u || cellsPass.y != blocks)
    {
        if (lane == 0u && cellsPass.x == 0u)
            UnifiedFieldScanReport(UnifiedFieldScanIncomplete);
        return;
    }

    uint4 counts = 0u;
    uint localSum = 0u;
    uint errors = 0u;
    const uint base = UnifiedFieldScanBlocksPerLane * lane;
    [unroll]
    for (uint i = 0u; i < UnifiedFieldScanBlocksPerLane; ++i)
    {
        const uint block = base + i;
        [branch]
        if (block < blocks)
        {
            const uint realCells = min(UnifiedFieldScanCells-block*UnifiedFieldScanThreads, UnifiedFieldScanThreads);
            const uint count = UnifiedFieldScanBlockTotals[block];
            if (count <= 12u * realCells)
            {
                counts[i] = count;
                localSum += count;
            }
            else
                errors |= UnifiedFieldScanBadCount;
        }
    }

    uint2 total;
    uint offset = UnifiedFieldScanExclusive(lane,localSum,errors,total);
    const uint failure = total.y | (total.x > UnifiedFieldScanTriangleLimit ? UnifiedFieldScanOverBudget : 0u);
    if (failure != 0u)
    {
        if (lane == 0u)
            UnifiedFieldScanReport(failure);
        return;
    }
    [unroll]
    for (uint i = 0u; i < UnifiedFieldScanBlocksPerLane; ++i)
    {
        if (base + i < blocks)
            UnifiedFieldScanBlockBases[base+i] = offset;
        offset += counts[i];
    }
    if (lane == 0u)
    {
        UnifiedFieldScanStatus.Store(UnifiedFieldScanTotal,total.x);
        UnifiedFieldScanStatus.Store(UnifiedFieldScanApproved,1u);
    }
}

[numthreads(256, 1, 1)]
void ScatterOffsets(uint3 group : SV_GroupID, uint lane : SV_GroupIndex)
{
    if (any(group.yz != 0u) || !UnifiedFieldScanStatusBound() || !UnifiedFieldScanViews())
        return;
    const uint blocks = UnifiedFieldScanBlocks();
    const uint4 status = UnifiedFieldScanStatus.Load4(UnifiedFieldScanErrors);
    if (group.x >= blocks || status.x != 0u || status.y != blocks ||
        status.z > UnifiedFieldScanTriangleLimit || status.z > 12u * UnifiedFieldScanCells || status.w != 1u)
        return;

    const uint cell = UnifiedFieldScanThreads * group.x + lane;
    if (cell < UnifiedFieldScanCells)
        UnifiedFieldScanOffsets[cell] = UnifiedFieldScanBlockBases[group.x] + UnifiedFieldScanLocal[cell];
    if (lane == 0u)
    {
        uint ignored;
        UnifiedFieldScanStatus.InterlockedAdd(UnifiedFieldScanScatteredBlocks,1u,ignored);
    }
}

#endif
