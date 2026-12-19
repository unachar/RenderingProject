#include "rendering/field/fieldmeshbudget.h"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <vector>

namespace B = UnifiedField::FieldMeshBudget;
using S = B::Status;

static unsigned checks;
static void Check(bool condition, int line)
{
    ++checks;
    if (!condition)
    {
        std::fprintf(stderr, "field_mesh_budget: failure at line %d\n", line);
        std::exit(EXIT_FAILURE);
    }
}
#define CHECK(condition) Check((condition), __LINE__)

static void CheckFullPipeline()
{
    constexpr std::uint64_t fourGiB = std::uint64_t{1} << 32;
    constexpr auto maxBytes = (std::numeric_limits<std::uint64_t>::max)();
    CHECK(sizeof(B::ScanStatusRecord) == 20 && offsetof(B::ScanStatusRecord, scannedBlocks) == 4);
    CHECK(offsetof(B::ScanStatusRecord, total) == 8 && offsetof(B::ScanStatusRecord, approved) == 12 &&
          offsetof(B::ScanStatusRecord, scatteredBlocks) == 16);

    B::PipelineAllocation plan;
    const B::Reserves resident{101, 202, 303, 404};
    constexpr std::uint64_t exact = 5755446;
    CHECK(B::PlanPipeline({32, 32, 32}, 50000, 45000, exact, resident, plan) == S::Ok);
    CHECK(plan.base.bufferBytes == 3199116 && plan.base.peakBytes == 3200126);
    CHECK(plan.base.offsets.count == 32768 && plan.base.offsets.bytes == 131072);
    CHECK(plan.actualOffsets.count == 32768 && plan.actualOffsets.stride == 4 && plan.actualOffsets.bytes == 131072);
    CHECK(plan.actualOffsets.rowPitchBytes == 128 && plan.actualOffsets.slabPitchBytes == 4096);
    CHECK(plan.base.triangles.stride == 48 && plan.base.triangles.bytes == 2400000);
    CHECK(plan.packedTriangles.stride == 48 && plan.packedTriangles.count == 45000 && plan.packedTriangles.bytes == 2160000);
    CHECK(plan.base.validation.bytes == 8 && plan.compactionValidation.bytes == 16);
    CHECK(plan.compactionValidation.count == 4 && plan.compactionValidation.stride == 4);
    for (const auto* scan : {&plan.candidateScan, &plan.actualScan})
    {
        CHECK(scan->blockCount == 128);
        CHECK(scan->local.count == 32768 && scan->local.stride == 4 && scan->local.bytes == 131072);
        CHECK(scan->local.rowPitchBytes == 128 && scan->local.slabPitchBytes == 4096);
        CHECK(scan->blockTotals.count == 128 && scan->blockTotals.stride == 4 && scan->blockTotals.bytes == 512);
        CHECK(scan->blockBases.count == 128 && scan->blockBases.stride == 4 && scan->blockBases.bytes == 512);
        CHECK(scan->status.count == 5 && scan->status.stride == 4 && scan->status.bytes == 20);
    }
    CHECK(plan.bufferBytes == 5754436 && plan.peakBytes == exact);
    auto over = resident;
    ++over.alignmentBytes;
    CHECK(B::PlanPipeline({32, 32, 32}, 50000, 45000, exact, over, plan) == S::BudgetExceeded);
    CHECK(B::PlanPipeline({32, 32, 32}, 50000, 50001, fourGiB, {}, plan) == S::InvalidReservation);
    CHECK(B::PlanPipeline({0, 1, 1}, 0, 0, fourGiB, {}, plan) == S::InvalidLayout);
    CHECK(plan.peakBytes == exact && plan.base.reserves.alignmentBytes == 404);

    // Two independent scans round the terminal 256-cell block up, never
    // down, and both use complete-sized offset buffers.
    CHECK(B::PlanPipeline({257, 1, 1}, 500, 499, fourGiB, {}, plan) == S::Ok);
    CHECK(plan.candidateScan.blockCount == 2 && plan.actualScan.blockCount == 2);
    CHECK(plan.candidateScan.blockBases.bytes == 8 && plan.actualScan.blockTotals.bytes == 8);
    CHECK(plan.base.offsets.count == 257 && plan.actualOffsets.count == 257);
    CHECK(B::PlanPipeline({1, 1, 1}, 0, 0, 143, {}, plan) == S::BudgetExceeded);
    CHECK(B::PlanPipeline({1, 1, 1}, 0, 0, 144, {}, plan) == S::Ok);
    CHECK(plan.bufferBytes == 144 && plan.base.triangles.bytes == 0 && plan.packedTriangles.bytes == 0);
    CHECK(B::PlanPipeline({1, 1, 1}, 12, 0, 720, {}, plan) == S::Ok);
    CHECK(plan.base.triangles.bytes == 576 && plan.packedTriangles.bytes == 0 && plan.peakBytes == 720);
    CHECK(B::PlanPipeline({1, 1, 1}, 13, 0, fourGiB, {}, plan) == S::InvalidReservation);

    constexpr std::uint64_t maxPayload = 311493444;
    constexpr std::uint64_t maxBasePayload = 157336332;
    const auto available = fourGiB - maxPayload;
    CHECK(B::PlanPipeline({64, 64, 64}, 3145728, 3145728, fourGiB, {available - 3, 1, 1, 1}, plan) == S::Ok);
    CHECK(plan.bufferBytes == maxPayload && plan.peakBytes == fourGiB && plan.base.bufferBytes == maxBasePayload);
    CHECK(plan.candidateScan.blockCount == 1024 && plan.actualScan.blockCount == 1024);
    CHECK(plan.packedTriangles.bytes == 150994944 && plan.base.triangles.bytes == plan.packedTriangles.bytes);
    CHECK(B::PlanPipeline({64, 64, 64}, 3145728, 3145728, fourGiB, {available - 3, 1, 1, 2}, plan) == S::BudgetExceeded);
    // Base alone fits this uint64_t maximum exactly; adding a new stage must
    // reject overflow without replacing the previous valid total.
    CHECK(B::PlanPipeline({64, 64, 64}, 3145728, 3145728, maxBytes,
                          {maxBytes - maxBasePayload, 0, 0, 0}, plan) == S::ByteOverflow);
    CHECK(plan.peakBytes == fourGiB && plan.base.reserves.alignmentBytes == 1);
}

int main()
{
    constexpr std::uint64_t fourGiB = std::uint64_t{1} << 32;
    constexpr auto maxBytes = (std::numeric_limits<std::uint64_t>::max)();
    constexpr auto maxCount = (std::numeric_limits<std::uint32_t>::max)();
    // Host record declarations must agree with the shader binding ABI,
    // including the raw validation counter dword order and output float4s.
    CHECK(sizeof(B::WorkRecord) == 8 && offsetof(B::WorkRecord, flags) == 4);
    CHECK(sizeof(B::ValidationStatus) == 8 && offsetof(B::ValidationStatus, validatedCells) == 4);
    CHECK(sizeof(B::CompactionStatusRecord) == 16 && offsetof(B::CompactionStatusRecord, validatedCells) == 4 &&
          offsetof(B::CompactionStatusRecord, completedCells) == 8 &&
          offsetof(B::CompactionStatusRecord, writtenTriangles) == 12);
    CHECK(B::CompactionComplete({0,65,65,12},65,12));
    CHECK(B::CompactionComplete({0,65,65,0},65,0));
    CHECK(!B::CompactionComplete({0,65,0,0},65,0));
    CHECK(!B::CompactionComplete({0,65,64,12},65,12)); // Missing empty tail.
    CHECK(!B::CompactionComplete({0,65,65,11},65,12)); // Missing triangle.
    CHECK(!B::CompactionComplete({0,65,66,12},65,12));
    CHECK(!B::CompactionComplete({0,64,65,12},65,12));
    CHECK(!B::CompactionComplete({0,65,65,13},65,12));
    CHECK(!B::CompactionComplete({1,65,65,12},65,12));
    CHECK(!B::CompactionComplete({},0,0));
    CHECK(!B::CompactionComplete({0,B::MaxCells+1,B::MaxCells+1,0},B::MaxCells+1,0));
    CHECK(!B::CompactionComplete({0,1,1,13},1,13));
    CHECK(sizeof(B::TriangleRecord) == 48 && offsetof(B::TriangleRecord, b) == 16 && offsetof(B::TriangleRecord, c) == 32);

    const B::Cells dims{2, 3, 4};
    const B::Reserves reserves{3, 6, 15, 1};
    B::Allocation allocation;
    CHECK(B::Plan(dims, 17, 1569, reserves, allocation) == S::Ok);
    CHECK(allocation.layout.cellCount == 24 && allocation.layout.cellRow == 2 && allocation.layout.cellSlab == 6);
    CHECK(allocation.layout.nodeCount == 60 && allocation.layout.nodeRow == 3 && allocation.layout.nodeSlab == 12);
    CHECK(allocation.layout.dispatchGroupsX == 1 && allocation.layout.maxTriangles == 288);
    CHECK(allocation.samples.stride == 4 && allocation.samples.count == 60 && allocation.samples.bytes == 240);
    CHECK(allocation.samples.rowPitchBytes == 12 && allocation.samples.slabPitchBytes == 48);
    CHECK(allocation.candidates.stride == 8 && allocation.candidates.count == 24 && allocation.candidates.bytes == 192);
    CHECK(allocation.candidates.rowPitchBytes == 16 && allocation.candidates.slabPitchBytes == 48);
    CHECK(allocation.offsets.stride == 4 && allocation.offsets.count == 24 && allocation.offsets.bytes == 96);
    CHECK(allocation.offsets.rowPitchBytes == 8 && allocation.offsets.slabPitchBytes == 24);
    CHECK(allocation.validation.stride == 4 && allocation.validation.count == 2 && allocation.validation.bytes == 8);
    CHECK(allocation.triangles.stride == 48 && allocation.triangles.count == 17 && allocation.triangles.bytes == 816);
    CHECK(allocation.triangles.rowPitchBytes == 0 && allocation.validation.slabPitchBytes == 0);
    CHECK(allocation.actual.stride == 8 && allocation.actual.count == 24 && allocation.actual.bytes == 192);
    CHECK(allocation.actual.rowPitchBytes == 16 && allocation.actual.slabPitchBytes == 48);
    CHECK(allocation.bufferBytes == 1544 && allocation.peakBytes == 1569);
    CHECK(allocation.reserves.oldResidentBytes == 3 && allocation.reserves.retirementBytes == 6 &&
          allocation.reserves.scratchBytes == 15 && allocation.reserves.alignmentBytes == 1);
    CHECK(B::Plan(dims, 17, 1568, reserves, allocation) == S::BudgetExceeded && allocation.peakBytes == 1569);
    CHECK(B::Plan(dims, 289, fourGiB, {}, allocation) == S::InvalidReservation && allocation.triangles.count == 17);
    CHECK(B::Plan(dims, 17, maxBytes, {maxBytes, 0, 0, 0}, allocation) == S::ByteOverflow);
    CHECK(B::Plan(dims, 17, maxBytes, {0, maxBytes - 1, 8, 4}, allocation) == S::ByteOverflow);
    CHECK(allocation.bufferBytes == 1544);

    B::Layout layout = allocation.layout;
    CHECK(B::Describe({0, 1, 1}, layout) == S::InvalidLayout && layout.cellCount == 24);
    CHECK(B::Describe({maxCount, 2, 2}, layout) == S::InvalidLayout && layout.nodeRow == 3);
    CHECK(B::Describe({B::MaxCells, 2, 1}, layout) == S::InvalidLayout);
    CHECK(B::Describe({65, 64, 64}, layout) == S::InvalidLayout);
    CHECK(B::Plan({0, 0, 0}, 0, fourGiB, {}, allocation) == S::InvalidLayout);
    CHECK(B::Plan({1, 1, 1}, 0, 0, {}, allocation) == S::BudgetExceeded);
    CHECK(B::Plan({1, 1, 1}, 0, 60, {}, allocation) == S::Ok);
    CHECK(allocation.triangles.stride == 48 && allocation.triangles.count == 0 && allocation.triangles.bytes == 0);
    CHECK(allocation.bufferBytes == 60 && allocation.actual.count == 1); // no zero-sized triangle UAV is required

    CHECK(B::Describe({65, 1, 1}, layout) == S::Ok && layout.dispatchGroupsX == 2);
    CHECK(B::Describe({B::MaxCells, 1, 1}, layout) == S::Ok);
    CHECK(layout.nodeCount == 1048580 && layout.nodeRow == 262145 && layout.nodeSlab == 524290);
    CHECK(B::Plan({64, 64, 64}, 3145728, fourGiB, {}, allocation) == S::Ok);
    CHECK(allocation.layout.cellCount == 262144 && allocation.layout.nodeCount == 274625 && allocation.layout.dispatchGroupsX == 4096);
    CHECK(allocation.triangles.bytes == 150994944 && allocation.bufferBytes == 157336332);
    const auto headroom = fourGiB - allocation.bufferBytes;
    CHECK(B::Plan({64, 64, 64}, 3145728, fourGiB, {headroom - 1, 1, 0, 0}, allocation) == S::Ok);
    CHECK(allocation.peakBytes == fourGiB && allocation.peakBytes > maxCount);
    CHECK(B::Plan({64, 64, 64}, 3145728, fourGiB, {headroom - 1, 1, 0, 1}, allocation) == S::BudgetExceeded);
    CHECK(allocation.peakBytes == fourGiB && allocation.reserves.alignmentBytes == 0);

    const B::Cells four{4, 1, 1};
    const B::WorkRecord candidates[4]{{2, 0}, {0, 0}, {6, 0}, {12, 0}};
    B::Offsets scanned;
    CHECK(B::BuildOffsets(four, {candidates, 4}, std::nullopt, scanned) == S::Ok);
    CHECK((scanned.totalReserved == 20 && scanned.perCell == std::vector<std::uint32_t>{0, 2, 2, 8}));
    const auto saved = scanned.perCell;
    CHECK(B::BuildOffsets(four, {candidates, 4}, 19, scanned) == S::InvalidReservation);
    CHECK(B::BuildOffsets(four, {candidates, 4}, 21, scanned) == S::InvalidReservation);
    CHECK(B::BuildOffsets(four, {candidates, 4}, 49, scanned) == S::InvalidReservation);
    CHECK(B::BuildOffsets(four, {candidates, 3}, 20, scanned) == S::InvalidInput);
    CHECK(B::BuildOffsets(four, {candidates, 5}, 20, scanned) == S::InvalidInput);
    CHECK(B::BuildOffsets(four, {nullptr, 4}, 20, scanned) == S::InvalidInput);
    const B::WorkRecord badFlag[4]{{2, 0}, {0, 0}, {6, 0}, {12, maxCount}};
    CHECK(B::BuildOffsets(four, {badFlag, 4}, 20, scanned) == S::InvalidCellWork);
    const B::WorkRecord badCount[4]{{2, 0}, {0, 0}, {13, 0}, {12, 0}};
    CHECK(B::BuildOffsets(four, {badCount, 4}, 27, scanned) == S::InvalidCellWork);
    CHECK(scanned.totalReserved == 20 && scanned.perCell == saved);
    CHECK(B::BuildOffsets(four, {candidates, 4}, 20, scanned) == S::Ok);

    const B::WorkRecord actual[4]{{1, 0}, {0, 0}, {4, 0}, {9, 0}};
    std::uint32_t emitted = 99;
    CHECK(B::ValidateActual(four, {candidates, 4}, {actual, 4}, 20, emitted) == S::Ok && emitted == 14);
    CHECK(B::ValidateActual(four, {candidates, 4}, {actual, 4}, 21, emitted) == S::InvalidReservation);
    const B::WorkRecord tooMany[4]{{1, 0}, {0, 0}, {7, 0}, {9, 0}};
    CHECK(B::ValidateActual(four, {candidates, 4}, {tooMany, 4}, 20, emitted) == S::InvalidCellWork);
    CHECK(B::ValidateActual(four, {candidates, 4}, {badFlag, 4}, 20, emitted) == S::InvalidCellWork);
    CHECK(B::ValidateActual(four, {badFlag, 4}, {actual, 4}, 20, emitted) == S::InvalidCellWork);
    CHECK(B::ValidateActual(four, {candidates, 4}, {actual, 3}, 20, emitted) == S::InvalidInput);
    CHECK(emitted == 14); // Candidate holes are still holes; a compact draw is not implied.

    const B::WorkRecord zero[4]{};
    CHECK(B::BuildOffsets(four, {zero, 4}, 0, scanned) == S::Ok);
    CHECK((scanned.totalReserved == 0 && scanned.perCell == std::vector<std::uint32_t>{0, 0, 0, 0}));
    CHECK(B::ValidateActual(four, {zero, 4}, {zero, 4}, 0, emitted) == S::Ok && emitted == 0);
    const std::vector<B::WorkRecord> maxWork(B::MaxCells, {12, 0});
    CHECK(B::BuildOffsets({64, 64, 64}, {maxWork.data(), maxWork.size()}, 3145728, scanned) == S::Ok);
    CHECK(scanned.totalReserved == 3145728 && scanned.perCell.size() == 262144);
    CHECK(scanned.perCell.front() == 0 && scanned.perCell.back() == 3145716);

    CheckFullPipeline();
    std::printf("field_mesh_budget: %u checks passed\n", checks);
}
