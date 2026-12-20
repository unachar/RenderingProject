#pragma once

#include "fieldmeshgpuemit.h"

namespace UnifiedField::FieldMeshGpuCompact
{
    namespace Budget = FieldMeshBudget;
    namespace Pipeline = FieldMeshGpuPipeline;
    namespace Proof = FieldMeshDispatch;
    namespace Candidate = FieldMeshGpuClassify;
    namespace Emit = FieldMeshGpuEmit;

    using Candidate::BufferState;
    using Candidate::StructuredSrv;
    using Candidate::StructuredUav;
    using Candidate::RawUav;

    struct PhaseLayout
    {
        Budget::Layout layout{};
        Budget::Buffer actualWork{}, candidateOffsets{}, actualOffsets{}, sourceTriangles{}, packedTriangles{}, status{};
        // Physical heap overhead, previously retained resources and any later
        // CPU decode or native mesh uploads are separate charges. Includes a
        // borrowed 20 B zero upload, status plus its readback, and a full packed readback.
        std::uint64_t payloadBytes = 0;
    };

    [[nodiscard]] inline bool Describe(Budget::Cells cells, std::uint32_t reserved, std::uint32_t packed,
                                       PhaseLayout& out) noexcept
    {
        Budget::PipelineAllocation input;
        if (!packed || Budget::PlanPipeline(cells, reserved, packed, (std::numeric_limits<std::uint64_t>::max)(),
                                            {}, input) != Budget::Status::Ok)
            return false;
        const auto& base = input.base;
        out = {base.layout, base.actual, base.offsets, input.actualOffsets, base.triangles, input.packedTriangles,
               input.compactionValidation, base.actual.bytes + base.offsets.bytes + input.actualOffsets.bytes +
               base.triangles.bytes + input.packedTriangles.bytes * 2 + input.compactionValidation.bytes * 2 +
               sizeof(Budget::ScanStatusRecord)};
        return true;
    }

    struct EmitCompletion
    {
        // These are the retained outputs and the two distinct readbacks of
        // exactly this Emit submission. Never substitute another job's proof.
        const Emit::Outputs* output = nullptr;
        Proof::Ticket ticket{};
        std::uint64_t requestedRevision = 0, completedFence = 0;
        Budget::ValidationStatus reservations{};
        Budget::ScanStatusRecord scan{};
    };

    struct Job
    {
        EmitCompletion completed{};
        std::uint64_t budgetBytes = 0, otherBytes = 0;
        ID3D12DescriptorHeap* heap = nullptr;
        StructuredSrv actualWork{}, candidateOffsets{}, actualOffsets{}, sourceTriangles{};
        struct { BufferState buffer{}; StructuredUav table{}; } packedTriangles{};
        struct { BufferState buffer{}; RawUav table{}; } status{};
        ID3D12Resource* zeroUpload = nullptr;
        ID3D12Resource* statusReadback = nullptr;
        ID3D12Resource* packedReadback = nullptr;
    };

    struct Outputs
    {
        PhaseLayout layout{};
        std::uint32_t candidateTotal = 0, packedTotal = 0;
        std::uint64_t revision = 0, emittedFence = 0;
        BufferState packedTriangles{}, status{};
        ID3D12Resource* statusReadback = nullptr;
        ID3D12Resource* packedReadback = nullptr;
        ID3D12Device* device = nullptr;
    };

    struct VerifiedReadback
    {
        // Borrowed; keep the job and readback alive while mapped and decoded.
        // Supply a FieldMeshReadback::PackedView for this exact byte range.
        ID3D12Resource* resource = nullptr;
        std::uint64_t bytes = 0;
        std::uint32_t triangles = 0;
        Proof::Ticket ticket{};
    };

    enum class Status
    {
        Recorded, ReadyForDecode, Empty, Pending, Stale, InvalidEmissionProof, InvalidCompactProof,
        InvalidInput, BudgetExceeded, PipelineUnavailable, InvalidResource, InvalidTable
    };

    namespace Detail
    {
        inline constexpr auto Family = Pipeline::Describe(Pipeline::Family::Compact);
        static_assert(Family->viewCount == 6);
        static_assert(Family->views[0].kind == Pipeline::ViewKind::StructuredSrv &&
                      Family->views[1].kind == Pipeline::ViewKind::StructuredSrv &&
                      Family->views[2].kind == Pipeline::ViewKind::StructuredSrv &&
                      Family->views[3].kind == Pipeline::ViewKind::StructuredSrv &&
                      Family->views[4].kind == Pipeline::ViewKind::StructuredUav &&
                      Family->views[5].kind == Pipeline::ViewKind::RawUav);
        inline constexpr auto LostFence = (std::numeric_limits<std::uint64_t>::max)();
    }

    // Caller supplies a fresh OPEN direct list with the shared CBV/SRV/UAV heap
    // already bound. The previous fenced submission's four input buffers have
    // decayed to COMMON and must not have been used elsewhere. Standalone views
    // must match the exact layout, starting at zero, including four R32_TYPELESS
    // RAW status DWORDs. All resources physically nonaliasing and live along
    // with descriptors/PSOs through this phase's submission fence. The 20 B
    // upload is the immutable zero buffer from the prior phase (copy first 16).
    // READBACK stays COPY_DEST. No heap change, allocation, Map, submit, or wait.
    // All failure/empty return paths preserve out and record no commands.
    [[nodiscard]] inline Status Record(ID3D12Device* device, ID3D12GraphicsCommandList* list,
                                       const Pipeline::Cache& cache, const Job& job, Outputs& out) noexcept
    {
        using namespace Candidate::Detail;
        if (!device || FAILED(device->GetDeviceRemovedReason()) || !job.completed.output ||
            job.completed.completedFence == Detail::LostFence || job.completed.ticket.fence == Detail::LostFence)
            return Status::InvalidInput;
        const auto& prior = *job.completed.output;
        const auto cells = prior.layout.layout.cells;
        std::uint32_t packed = 0;
        const auto verified = Proof::CheckEmitted(job.completed.ticket, job.completed.requestedRevision,
            job.completed.completedFence, cells, job.completed.reservations, job.completed.scan,
            prior.candidateTotal, packed);
        switch (verified)
        {
        case Proof::Status::Empty: return Status::Empty;
        case Proof::Status::Pending: return Status::Pending;
        case Proof::Status::Stale: return Status::Stale;
        case Proof::Status::Ready: break;
        default: return Status::InvalidEmissionProof;
        }
        PhaseLayout phase;
        if (!list || list->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT || !SameDevice(list, device) ||
            !Describe(cells, prior.candidateTotal, packed, phase))
            return Status::InvalidInput;
        if (job.otherBytes > job.budgetBytes || phase.payloadBytes > job.budgetBytes - job.otherBytes)
            return Status::BudgetExceeded;
        const auto validate = cache.Get(device, Pipeline::Pass::ValidateCompaction);
        const auto compact = cache.Get(device, Pipeline::Pass::CompactMesh);
        if (!validate || !compact)
            return Status::PipelineUnavailable;

        const std::array<D3D12_GPU_DESCRIPTOR_HANDLE, 6> views{{
            job.actualWork.gpu, job.candidateOffsets.gpu, job.actualOffsets.gpu, job.sourceTriangles.gpu,
            job.packedTriangles.table.gpu, job.status.table.gpu}};
        if (!CheckTables(device, job.heap, views))
            return Status::InvalidTable;
        constexpr auto def = D3D12_HEAP_TYPE_DEFAULT;
        const BufferState actualWork{prior.actualWork.resource}, candidateOffsets{prior.candidateOffsets.resource},
                          actualOffsets{prior.actualOffsets.resource}, sourceTriangles{prior.triangles.resource};
        constexpr std::uint64_t statusBytes = sizeof(Budget::CompactionStatusRecord);
        const std::array<Requirement, 9> resources{{
            {actualWork, phase.actualWork.bytes, def, true}, {candidateOffsets, phase.candidateOffsets.bytes, def, true},
            {actualOffsets, phase.actualOffsets.bytes, def, true}, {sourceTriangles, phase.sourceTriangles.bytes, def, true},
            {job.packedTriangles.buffer, phase.packedTriangles.bytes, def, false, true},
            {job.status.buffer, statusBytes, def, false, true},
            {{job.zeroUpload, D3D12_RESOURCE_STATE_GENERIC_READ}, sizeof(Budget::ScanStatusRecord), D3D12_HEAP_TYPE_UPLOAD},
            {{job.statusReadback, CopyDst}, statusBytes, D3D12_HEAP_TYPE_READBACK},
            {{job.packedReadback, CopyDst}, phase.packedTriangles.bytes, D3D12_HEAP_TYPE_READBACK}}};
        if (!CheckResources(device, resources))
            return Status::InvalidResource;

        Barriers<6> begin;
        begin.To(actualWork, Srv);
        begin.To(candidateOffsets, Srv);
        begin.To(actualOffsets, Srv);
        begin.To(sourceTriangles, Srv);
        begin.To(job.packedTriangles.buffer, Uav);
        begin.To(job.status.buffer, CopyDst);
        begin.Emit(list);
        list->CopyBufferRegion(job.status.buffer.resource, 0, job.zeroUpload, 0, statusBytes);
        Barriers<1> ready;
        ready.To({job.status.buffer.resource, CopyDst}, Uav);
        ready.Emit(list);

        const std::array<std::uint32_t, Pipeline::ConstantsDwords> constants{
            phase.layout.cellCount, prior.candidateTotal, packed, 0};
        DispatchFieldPass(list, validate, *Detail::Family, constants, views, phase.layout.dispatchGroupsX);
        const auto validationBarrier = UavBarrier(job.status.buffer.resource);
        list->ResourceBarrier(1, &validationBarrier);
        DispatchFieldPass(list, compact, *Detail::Family, constants, views, phase.layout.dispatchGroupsX);

        Barriers<2> finish;
        finish.To({job.status.buffer.resource, Uav}, CopySrc);
        finish.To({job.packedTriangles.buffer.resource, Uav}, CopySrc);
        finish.Emit(list);
        list->CopyBufferRegion(job.statusReadback, 0, job.status.buffer.resource, 0, statusBytes);
        list->CopyBufferRegion(job.packedReadback, 0, job.packedTriangles.buffer.resource, 0, phase.packedTriangles.bytes);
        out = {phase, prior.candidateTotal, packed, job.completed.requestedRevision, job.completed.ticket.fence,
            {job.packedTriangles.buffer.resource, CopySrc}, {job.status.buffer.resource, CopySrc},
            job.statusReadback, job.packedReadback, device};
        return Status::Recorded;
    }

    // The job owner must supply the ticket of the ACTUAL compaction
    // submission, on the same direct queue timeline, not its predicted fence.
    // Wait/poll outside this helper and read compactStatus only from
    // recorded.statusReadback after confirming that ticket's fence. Successful
    // counters verify writing all packed output but don't replace the fence,
    // geometry/NaN validation by the CPU decoder, or a final publish revision
    // check. No output handle is provided for any proof failure.
    [[nodiscard]] inline Status CheckReadback(ID3D12Device* device, const Outputs& recorded, Proof::Ticket ticket,
                                              std::uint64_t requestedRevision, std::uint64_t completedFence,
                                              Budget::CompactionStatusRecord compactStatus, VerifiedReadback& out) noexcept
    {
        if (!device || device != recorded.device || FAILED(device->GetDeviceRemovedReason()) ||
            !ticket.revision || !ticket.fence || !requestedRevision || !recorded.revision || !recorded.emittedFence ||
            completedFence == Detail::LostFence || ticket.fence == Detail::LostFence || ticket.fence <= recorded.emittedFence)
            return Status::InvalidInput;
        if (ticket.revision != recorded.revision || requestedRevision != recorded.revision)
            return Status::Stale;
        if (completedFence < ticket.fence)
            return Status::Pending;

        PhaseLayout phase;
        if (!recorded.statusReadback || !recorded.packedReadback ||
            recorded.statusReadback == recorded.packedReadback ||
            !Describe(recorded.layout.layout.cells, recorded.candidateTotal, recorded.packedTotal, phase) ||
            recorded.layout.layout.cellCount != phase.layout.cellCount ||
            recorded.layout.packedTriangles.bytes != phase.packedTriangles.bytes)
            return Status::InvalidInput;
        if (!Budget::CompactionComplete(compactStatus, phase.layout.cellCount, recorded.packedTotal))
            return Status::InvalidCompactProof;
        out = {recorded.packedReadback, phase.packedTriangles.bytes, recorded.packedTotal, ticket};
        return Status::ReadyForDecode;
    }
}
