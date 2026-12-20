#pragma once

#include "fieldmeshgpuclassify.h"

namespace UnifiedField::FieldMeshGpuEmit
{
    namespace Budget = FieldMeshBudget;
    namespace Pipeline = FieldMeshGpuPipeline;
    namespace Proof = FieldMeshDispatch;
    namespace Candidate = FieldMeshGpuClassify;

    using Candidate::BufferState;
    using Candidate::StructuredSrv;
    using Candidate::StructuredUav;
    using Candidate::RawUav;

    struct PhaseLayout
    {
        Budget::Layout layout{};
        Budget::Buffer samples{}, candidates{}, candidateOffsets{}, triangles{}, actualWork{}, actualOffsets{};
        Budget::Buffer reservationStatus{};
        Budget::ScanStorage actualScan{};
        // Includes the three retained classifier inputs, both proofs and their
        // readbacks, and one 20 B immutable zero upload. Caller charges
        // retained candidate scratch/readbacks and physical allocation overhead.
        std::uint64_t payloadBytes = 0;
    };

    [[nodiscard]] inline bool Describe(Budget::Cells cells, std::uint32_t reserved, PhaseLayout& out) noexcept
    {
        Budget::PipelineAllocation input;
        if (!reserved || Budget::PlanPipeline(cells, reserved, 0, (std::numeric_limits<std::uint64_t>::max)(),
                                               {}, input) != Budget::Status::Ok)
            return false;
        const auto& base = input.base;
        const auto& scan = input.actualScan;
        out = {base.layout, base.samples, base.candidates, base.offsets, base.triangles, base.actual,
               input.actualOffsets, base.validation, scan,
               base.samples.bytes + base.candidates.bytes + base.offsets.bytes + base.triangles.bytes +
               base.actual.bytes + input.actualOffsets.bytes + scan.local.bytes + scan.blockTotals.bytes +
               scan.blockBases.bytes + base.validation.bytes * 2 + scan.status.bytes * 3};
        return true;
    }

    struct CandidateCompletion
    {
        // These must all come from the same job and submission, with no
        // rebinding or other GPU use after the candidate scan. The lifecycle
        // owner verifies the actual fence against its own current revision.
        const Candidate::Outputs* output = nullptr;
        Proof::Ticket ticket{};
        std::uint64_t requestedRevision = 0, completedFence = 0;
        Budget::ScanStatusRecord scan{};
    };

    struct Job
    {
        CandidateCompletion completed{};
        std::uint64_t budgetBytes = 0, otherBytes = 0;
        ID3D12DescriptorHeap* heap = nullptr;
        StructuredSrv samples{}, candidates{}, candidateOffsets{};
        struct { BufferState buffer{}; StructuredUav table{}; } triangles{}, local{}, blockTotals{}, blockBases{}, actualOffsets{};
        struct { BufferState buffer{}; StructuredUav emit{}; StructuredSrv scan{}; } actualWork{};
        struct { BufferState buffer{}; RawUav table{}; } reservationStatus{}, scanStatus{};
        ID3D12Resource* zeroUpload = nullptr;
        ID3D12Resource* reservationReadback = nullptr;
        ID3D12Resource* scanReadback = nullptr;
    };

    struct Outputs
    {
        PhaseLayout layout{};
        std::uint32_t candidateTotal = 0;
        BufferState candidateOffsets{}, triangles{}, actualWork{}, actualOffsets{}, local{}, blockTotals{}, blockBases{};
        BufferState reservationStatus{}, scanStatus{};
        ID3D12Resource* reservationReadback = nullptr;
        ID3D12Resource* scanReadback = nullptr;
    };

    enum class Status
    {
        Recorded, Empty, Pending, Stale, InvalidCandidateProof, InvalidInput,
        BudgetExceeded, PipelineUnavailable, InvalidResource, InvalidTable
    };

    namespace Detail
    {
        inline constexpr std::array<Pipeline::Pass, 5> Passes{{
            Pipeline::Pass::ValidateReservations, Pipeline::Pass::EmitMesh, Pipeline::Pass::ScanCells,
            Pipeline::Pass::ScanBlockSums, Pipeline::Pass::ScatterOffsets}};
        inline constexpr auto Family = Pipeline::Describe(Pipeline::Family::Emit);
        static_assert(Family->viewCount == 6);
        static_assert(Family->views[0].kind == Pipeline::ViewKind::StructuredSrv &&
                      Family->views[1].kind == Pipeline::ViewKind::StructuredSrv &&
                      Family->views[2].kind == Pipeline::ViewKind::StructuredSrv &&
                      Family->views[3].kind == Pipeline::ViewKind::StructuredUav &&
                      Family->views[4].kind == Pipeline::ViewKind::StructuredUav &&
                      Family->views[5].kind == Pipeline::ViewKind::RawUav);
    }

    // Same command-list and heap contract as the classifier. This is a later
    // ExecuteCommandLists submission, after the classifier's graphics fence.
    // Its three retained DEFAULT buffers have decayed to COMMON. Do not
    // substitute another list in the prior submission or mutate those inputs.
    // Use distinct nonaliasing resources, correctly populated standalone view
    // leases for the exact PhaseLayout, and keep them live through the fence.
    // The raw statuses are 2 and 5 R32_TYPELESS RAW DWORDs without UAV counters.
    // The first 20 bytes of the upload buffer must be zero. Its first 8 bytes
    // also clear reservation status. The two readbacks are always COPY_DEST.
    //
    // A zero validated candidate allocation returns Empty without binding or
    // allocating any output and preserves out; malformed, pending and stale
    // proof also record nothing. Recorded does not authorize the next stage:
    // verify the actual job fence and both readbacks with CheckEmitted first.
    // Only published state transitions within THIS submission are reflected
    // by Outputs; legacy DEFAULT buffer decay applies after the submission.
    [[nodiscard]] inline Status Record(ID3D12Device* device, ID3D12GraphicsCommandList* list,
                                       const Pipeline::Cache& cache, const Job& job, Outputs& out) noexcept
    {
        using namespace Candidate::Detail;
        if (!device || FAILED(device->GetDeviceRemovedReason()) || !job.completed.output)
            return Status::InvalidInput;
        const auto& prior = *job.completed.output;
        const auto cells = prior.layout.layout.cells;
        std::uint32_t reserved = 0;
        const auto verified = Proof::CheckCandidates(job.completed.ticket, job.completed.requestedRevision,
            job.completed.completedFence, cells, job.completed.scan, prior.triangleLimit, reserved);
        switch (verified)
        {
        case Proof::Status::Empty: return Status::Empty;
        case Proof::Status::Pending: return Status::Pending;
        case Proof::Status::Stale: return Status::Stale;
        case Proof::Status::BudgetExceeded: return Status::BudgetExceeded;
        case Proof::Status::Ready: break;
        default: return Status::InvalidCandidateProof;
        }

        PhaseLayout phase;
        if (!list || list->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT || !SameDevice(list, device) ||
            !Describe(cells, reserved, phase))
            return Status::InvalidInput;
        if (job.otherBytes > job.budgetBytes || phase.payloadBytes > job.budgetBytes - job.otherBytes)
            return Status::BudgetExceeded;

        std::array<Pipeline::NativePass, Detail::Passes.size()> native{};
        for (std::size_t i = 0; i < native.size(); ++i)
        {
            native[i] = cache.Get(device, Detail::Passes[i]);
            if (!native[i])
                return Status::PipelineUnavailable;
        }
        const std::array<D3D12_GPU_DESCRIPTOR_HANDLE, 6> emit{{
            job.samples.gpu, job.candidates.gpu, job.candidateOffsets.gpu, job.triangles.table.gpu,
            job.actualWork.emit.gpu, job.reservationStatus.table.gpu}};
        const std::array<D3D12_GPU_DESCRIPTOR_HANDLE, 6> scan{{
            job.actualWork.scan.gpu, job.local.table.gpu, job.blockTotals.table.gpu,
            job.blockBases.table.gpu, job.actualOffsets.table.gpu, job.scanStatus.table.gpu}};
        const std::array<D3D12_GPU_DESCRIPTOR_HANDLE, 12> views{{
            emit[0], emit[1], emit[2], emit[3], emit[4], emit[5], scan[0], scan[1], scan[2], scan[3], scan[4], scan[5]}};
        if (!CheckTables(device, job.heap, views))
            return Status::InvalidTable;

        const BufferState samples{prior.samples.resource}, candidates{prior.candidates.resource},
                          candidateOffsets{prior.offsets.resource};
        constexpr auto def = D3D12_HEAP_TYPE_DEFAULT;
        constexpr std::uint64_t reservationBytes = sizeof(Budget::ValidationStatus);
        constexpr std::uint64_t scanBytes = sizeof(Budget::ScanStatusRecord);
        const std::array<Requirement, 14> buffers{{
            {samples, phase.samples.bytes, def, true}, {candidates, phase.candidates.bytes, def, true},
            {candidateOffsets, phase.candidateOffsets.bytes, def, true},
            {job.triangles.buffer, phase.triangles.bytes, def, true, true},
            {job.actualWork.buffer, phase.actualWork.bytes, def, true, true},
            {job.reservationStatus.buffer, reservationBytes, def, false, true},
            {job.local.buffer, phase.actualScan.local.bytes, def, false, true},
            {job.blockTotals.buffer, phase.actualScan.blockTotals.bytes, def, false, true},
            {job.blockBases.buffer, phase.actualScan.blockBases.bytes, def, false, true},
            {job.actualOffsets.buffer, phase.actualOffsets.bytes, def, true, true},
            {job.scanStatus.buffer, scanBytes, def, false, true},
            {{job.zeroUpload, D3D12_RESOURCE_STATE_GENERIC_READ}, scanBytes, D3D12_HEAP_TYPE_UPLOAD},
            {{job.reservationReadback, CopyDst}, reservationBytes, D3D12_HEAP_TYPE_READBACK},
            {{job.scanReadback, CopyDst}, scanBytes, D3D12_HEAP_TYPE_READBACK}}};
        if (!CheckResources(device, buffers))
            return Status::InvalidResource;

        Barriers<7> begin;
        begin.To(samples, Srv);
        begin.To(candidates, Srv);
        begin.To(candidateOffsets, Srv);
        begin.To(job.triangles.buffer, Uav);
        begin.To(job.actualWork.buffer, Uav);
        begin.To(job.reservationStatus.buffer, CopyDst);
        begin.To(job.scanStatus.buffer, CopyDst);
        begin.Emit(list);
        list->CopyBufferRegion(job.reservationStatus.buffer.resource, 0, job.zeroUpload, 0, reservationBytes);
        list->CopyBufferRegion(job.scanStatus.buffer.resource, 0, job.zeroUpload, 0, scanBytes);
        Barriers<1> ready;
        ready.To({job.reservationStatus.buffer.resource, CopyDst}, Uav);
        ready.Emit(list);

        const std::array<std::uint32_t, Pipeline::ConstantsDwords> constants{
            cells[0], cells[1], cells[2], reserved};
        DispatchFieldPass(list, native[0], *Detail::Family, constants, emit, phase.layout.dispatchGroupsX);
        const auto reservationBarrier = UavBarrier(job.reservationStatus.buffer.resource);
        list->ResourceBarrier(1, &reservationBarrier);
        DispatchFieldPass(list, native[1], *Detail::Family, constants, emit, phase.layout.dispatchGroupsX);

        RecordScan(list, native.data() + 2, {{job.actualWork.buffer.resource, Uav}, {job.scanStatus.buffer.resource, CopyDst},
            job.local.buffer, job.blockTotals.buffer, job.blockBases.buffer, job.actualOffsets.buffer,
            phase.layout.cellCount, reserved, phase.actualScan.blockCount, scan});

        Barriers<4> finish;
        finish.To({job.triangles.buffer.resource, Uav}, Srv);
        finish.To({job.actualOffsets.buffer.resource, Uav}, Srv);
        finish.To({job.reservationStatus.buffer.resource, Uav}, CopySrc);
        finish.To({job.scanStatus.buffer.resource, Uav}, CopySrc);
        finish.Emit(list);
        list->CopyBufferRegion(job.reservationReadback, 0, job.reservationStatus.buffer.resource, 0, reservationBytes);
        list->CopyBufferRegion(job.scanReadback, 0, job.scanStatus.buffer.resource, 0, scanBytes);

        out = {phase, reserved, {candidateOffsets.resource, Srv}, {job.triangles.buffer.resource, Srv},
            {job.actualWork.buffer.resource, Srv}, {job.actualOffsets.buffer.resource, Srv}, {job.local.buffer.resource, Uav},
            {job.blockTotals.buffer.resource, Uav}, {job.blockBases.buffer.resource, Uav},
            {job.reservationStatus.buffer.resource, CopySrc}, {job.scanStatus.buffer.resource, CopySrc},
            job.reservationReadback, job.scanReadback};
        return Status::Recorded;
    }
}
