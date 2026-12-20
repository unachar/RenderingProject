#pragma once

#include "fieldmeshgpuasync.h"
#include "fieldmeshgpuclassifystorage.h"
#include "fieldmeshgpucompact.h"

namespace UnifiedField::FieldMeshGpuTailStorage
{
    namespace Base = FieldMeshGpuStorage;
    namespace Budget = FieldMeshBudget;
    namespace Candidate = FieldMeshGpuClassify;
    namespace Emit = FieldMeshGpuEmit;
    namespace Compact = FieldMeshGpuCompact;
    namespace Proof = FieldMeshDispatch;
    namespace Pipeline = FieldMeshGpuPipeline;
    namespace Async = FieldMeshGpuAsync;

    enum class Status
    {
        Idle, Busy, InvalidInput, BudgetExceeded, AllocationFailed, DescriptorUnavailable, UploadFailed,
        Prepared, Recorded, Pending, Stale, DeviceLost, ReadbackFailed, Unavailable, Rejected, Empty,
        ReadyForCompact, ReadyForDecode
    };

    // Render-thread storage only. Does not perform queue submission, waits,
    // PSO initialization, software fallback or scene publication.
    template<class Backend>
    class Owner
    {
    public:
        using Resource = typename Backend::Buffer;
        using Descriptor = typename Backend::Descriptor;
        using EmitSeed = typename Base::Owner<Backend>::EmitSeed;
        static_assert(std::is_nothrow_move_assignable_v<Resource> && std::is_nothrow_move_assignable_v<Descriptor> &&
                      std::is_nothrow_move_constructible_v<Resource> && std::is_nothrow_move_constructible_v<Descriptor>);

        struct DecodeSeed
        {
            Resource readback;
            std::uint64_t bytes = 0, physicalBytes = 0;
            std::uint32_t triangles = 0;
            Proof::Ticket ticket{};
        };

        explicit Owner(Backend& backend) noexcept : m_Backend(backend) {}
        Owner(const Owner&) = delete;
        Owner& operator=(const Owner&) = delete;
        ~Owner()
        {
            // Never release resources named by an unretired command list.
            if (m_Work && m_Work->stamp.fence)
                std::terminate();
        }

        // On failure, the caller still owns its original validated seed.
        // The raw scan record and actual submitted fence come from the
        // classifier owner; do not recreate either from a triangle count.
        [[nodiscard]] Status PrepareEmit(EmitSeed& seed, std::uint64_t revision, Base::Limits limits)
        {
            if (m_Work)
                return Status::Busy;
            if (!m_Backend.Healthy())
                return Status::DeviceLost;
            if (!seed.samples || !seed.candidates || !seed.offsets || !seed.sampleSrv || !seed.candidateSrv ||
                !seed.revision || seed.ticket.revision != seed.revision || !m_Backend.Heap() ||
                seed.completedFence == Max || seed.ticket.fence == Max)
                return Status::InvalidInput;
            std::uint32_t reserved = 0;
            const auto proof = Proof::CheckCandidates(seed.ticket, revision, seed.completedFence,
                seed.cells, seed.scan, seed.triangleLimit, reserved);
            if (proof == Proof::Status::Stale)
                return Status::Stale;
            if (proof == Proof::Status::Pending)
                return Status::Pending;
            if (proof == Proof::Status::BudgetExceeded)
                return Status::BudgetExceeded;
            if (proof == Proof::Status::Empty && !seed.reserved)
                return Status::Empty;
            Emit::PhaseLayout plan;
            if (proof != Proof::Status::Ready || reserved != seed.reserved ||
                !Emit::Describe(seed.cells, reserved, plan))
                return Status::Rejected;

            const std::array<Candidate::Detail::Requirement,3> incoming{{
                {{m_Backend.Get(seed.samples)},plan.samples.bytes,D3D12_HEAP_TYPE_DEFAULT,true},
                {{m_Backend.Get(seed.candidates)},plan.candidates.bytes,D3D12_HEAP_TYPE_DEFAULT,true,true},
                {{m_Backend.Get(seed.offsets)},plan.candidateOffsets.bytes,D3D12_HEAP_TYPE_DEFAULT,true,true}}};
            const std::array incomingViews{m_Backend.Gpu(seed.sampleSrv),m_Backend.Gpu(seed.candidateSrv)};
            if (!Candidate::Detail::CheckResources(m_Backend.Device(),incoming) ||
                !Candidate::Detail::CheckTables(m_Backend.Device(),m_Backend.Heap(),incomingViews))
                return Status::InvalidInput;

            Work fresh;
            const std::array source{Buf(Samples,plan.samples),Buf(Candidates,plan.candidates,true),
                                    Buf(CandidateOffsets,plan.candidateOffsets,true)};
            const auto measured = Measure(source,fresh.bundle);
            if (measured != Status::Prepared)
                return measured;
            if (fresh.bundle.physical != seed.physicalBytes)
                return Status::InvalidInput;
            const std::array emitBuffers{
                Buf(ReservedTriangles,plan.triangles,true), Buf(ActualWork,plan.actualWork,true),
                Buf(ReservationStatus,plan.reservationStatus,true), Buf(ScanLocal,plan.actualScan.local,true),
                Buf(ScanTotals,plan.actualScan.blockTotals,true), Buf(ScanBases,plan.actualScan.blockBases,true),
                Buf(ActualOffsets,plan.actualOffsets,true), Buf(ActualStatus,plan.actualScan.status,true),
                Spec{Zero,{plan.actualScan.status.bytes,D3D12_HEAP_TYPE_UPLOAD,D3D12_RESOURCE_FLAG_NONE}},
                Readback(ReservationReadback,plan.reservationStatus), Readback(ActualReadback,plan.actualScan.status)};
            const std::array emitViews{
                View(CandidateOffsetSrv,CandidateOffsets,Kind::StructuredSrv,plan.candidateOffsets),
                View(ReservedUav,ReservedTriangles,Kind::StructuredUav,plan.triangles),
                View(ActualWorkUav,ActualWork,Kind::StructuredUav,plan.actualWork),
                View(ReservationUav,ReservationStatus,Kind::RawUav,plan.reservationStatus),
                View(ActualWorkSrv,ActualWork,Kind::StructuredSrv,plan.actualWork),
                View(ScanLocalUav,ScanLocal,Kind::StructuredUav,plan.actualScan.local),
                View(ScanTotalsUav,ScanTotals,Kind::StructuredUav,plan.actualScan.blockTotals),
                View(ScanBasesUav,ScanBases,Kind::StructuredUav,plan.actualScan.blockBases),
                View(ActualOffsetsUav,ActualOffsets,Kind::StructuredUav,plan.actualOffsets),
                View(ActualStatusUav,ActualStatus,Kind::RawUav,plan.actualScan.status)};
            Bundle extra;
            const auto prepared = Allocate(extra,emitBuffers,emitViews,seed.physicalBytes,limits,
                [&](BufferSlot) -> const Resource& { return seed.offsets; });
            if (prepared != Status::Prepared)
                return prepared;
            const Budget::ScanStatusRecord zero{};
            if (!m_Backend.Write(extra.buffers[Zero],&zero,sizeof(zero)))
                return Status::UploadFailed;
            fresh.hardBudget = limits.hard;
            fresh.externalBytes = limits.retained;
            fresh.revision = revision;
            fresh.candidateTicket = seed.ticket;
            fresh.candidateCompleted = seed.completedFence;
            fresh.candidateScan = seed.scan;
            if (!Candidate::Describe(seed.cells,fresh.candidate.layout))
                return Status::InvalidInput;
            fresh.candidate.triangleLimit = seed.triangleLimit;
            Merge(fresh.bundle,std::move(extra));
            fresh.bundle.buffers[Samples] = std::move(seed.samples);
            fresh.bundle.buffers[Candidates] = std::move(seed.candidates);
            fresh.bundle.buffers[CandidateOffsets] = std::move(seed.offsets);
            fresh.bundle.views[SampleSrv] = std::move(seed.sampleSrv);
            fresh.bundle.views[CandidateSrv] = std::move(seed.candidateSrv);
            fresh.candidate.samples = {Get(fresh,Samples)};
            fresh.candidate.candidates = {Get(fresh,Candidates)};
            fresh.candidate.offsets = {Get(fresh,CandidateOffsets)};
            seed = {};
            m_Work.emplace(std::move(fresh));
            return Status::Prepared;
        }

        // Only five resources from Emit coexist with the new Compact
        // buffers. Zero actual triangles never reaches this entry point.
        [[nodiscard]] Status PrepareCompact(std::uint64_t revision, Base::Limits limits)
        {
            if (!m_Work || m_Work->phase != Phase::Between)
                return Status::InvalidInput;
            auto& w = *m_Work;
            if (revision != w.revision)
                return Status::Stale;
            if (!m_Backend.Healthy())
                return Status::DeviceLost;
            Compact::PhaseLayout plan;
            if (!Compact::Describe(w.emitted.layout.layout.cells,w.emitted.candidateTotal,w.packed,plan))
                return Status::Rejected;
            const std::array compactBuffers{
                Buf(PackedTriangles,plan.packedTriangles,true), Buf(FinalStatus,plan.status,true),
                Readback(FinalReadback,plan.status), Readback(PackedReadback,plan.packedTriangles)};
            const std::array compactViews{
                View(ActualOffsetsSrv,ActualOffsets,Kind::StructuredSrv,plan.actualOffsets),
                View(ReservedSrv,ReservedTriangles,Kind::StructuredSrv,plan.sourceTriangles),
                View(PackedUav,PackedTriangles,Kind::StructuredUav,plan.packedTriangles),
                View(FinalUav,FinalStatus,Kind::RawUav,plan.status)};
            Bundle extra;
            const auto prepared = Allocate(extra,compactBuffers,compactViews,w.bundle.physical,limits,
                [&](BufferSlot slot) -> const Resource& { return w.bundle.buffers[slot]; });
            if (prepared != Status::Prepared)
                return prepared;
            Merge(w.bundle,std::move(extra));
            w.hardBudget = limits.hard;
            w.externalBytes = limits.retained;
            w.phase = Phase::Compact;
            return Status::Prepared;
        }

        [[nodiscard]] Status Record(ID3D12GraphicsCommandList* list, const Pipeline::Cache& cache,
                                    Async::Submission expected) noexcept
        {
            if (!m_Work || m_Work->phase == Phase::Between || m_Work->stamp.fence || !expected.listSerial ||
                !expected.fence || expected.fence == Max)
                return Status::InvalidInput;
            if (!m_Backend.Healthy())
                return Status::DeviceLost;
            auto& w = *m_Work;
            const auto priorCompleted = w.phase == Phase::Emit ? w.candidateCompleted : w.emitCompleted;
            if (expected.fence <= priorCompleted || (w.phase == Phase::Compact && expected.listSerial <= w.emitListSerial))
                return Status::InvalidInput;
            const auto recorded = w.phase == Phase::Emit ? RecordEmit(w,list,cache) : RecordCompact(w,list,cache);
            if (recorded == Status::Recorded)
            {
                w.stamp = expected;
                for (auto& view : w.bundle.views)
                    if (view)
                        m_Backend.MarkReferenced(view);
            }
            return recorded;
        }

        // Never call from a predicted fence or an unrelated list/queue.
        [[nodiscard]] bool Submitted(Async::Submission actual) noexcept
        {
            if (!m_Work || !m_Work->stamp.fence || !(m_Work->stamp == actual) || m_Work->submitted)
                return false;
            m_Work->submitted = true;
            return true;
        }

        [[nodiscard]] Status Poll(std::uint64_t revision, std::uint64_t completed, DecodeSeed& out)
        {
            if (!m_Work)
                return Status::Idle;
            if (!m_Backend.Healthy())
                return Finish(Status::DeviceLost);
            auto& w = *m_Work;
            if (!w.stamp.fence)
                return revision != w.revision ? Finish(Status::Stale) :
                    w.phase == Phase::Between ? Status::ReadyForCompact : Status::Prepared;
            if (!w.submitted || completed == Max || completed < w.stamp.fence)
                return Status::Pending;
            if (w.cancelled || revision != w.revision)
                return Finish(Status::Stale);
            const Proof::Ticket ticket{revision,w.stamp.fence};
            if (w.phase == Phase::Emit)
            {
                const bool read = m_Backend.Read(w.bundle.buffers[ReservationReadback],&w.reservations,sizeof(w.reservations)) &&
                    m_Backend.Read(w.bundle.buffers[ActualReadback],&w.actualScan,sizeof(w.actualScan));
                if (!m_Backend.Healthy())
                    return Finish(Status::DeviceLost);
                if (!read)
                    return Finish(Status::ReadbackFailed);
                const auto proof = Proof::CheckEmitted(ticket,revision,completed,w.emitted.layout.layout.cells,
                    w.reservations,w.actualScan,w.emitted.candidateTotal,w.packed);
                if (proof != Proof::Status::Ready)
                    return Finish(proof == Proof::Status::Empty ? Status::Empty : Status::Rejected);
                w.emitTicket = ticket;
                w.emitCompleted = completed;
                w.emitListSerial = w.stamp.listSerial;
                w.phase = Phase::Between;
                w.stamp = {};
                w.submitted = false;
                RetainCompactInputs(w);
                return Status::ReadyForCompact;
            }

            if (out.readback)
                return Status::Busy;
            Budget::CompactionStatusRecord status;
            const bool read = m_Backend.Read(w.bundle.buffers[FinalReadback],&status,sizeof(status));
            if (!m_Backend.Healthy())
                return Finish(Status::DeviceLost);
            if (!read)
                return Finish(Status::ReadbackFailed);
            Compact::VerifiedReadback verified;
            if (Compact::CheckReadback(m_Backend.Device(),w.compacted,ticket,revision,completed,status,verified) !=
                Compact::Status::ReadyForDecode || verified.resource != Get(w,PackedReadback))
                return Finish(Status::Rejected);
            out = {std::move(w.bundle.buffers[PackedReadback]),verified.bytes,w.bundle.bytes[PackedReadback],
                   verified.triangles,verified.ticket};
            return Finish(Status::ReadyForDecode);
        }

        void Cancel() noexcept
        {
            if (m_Work && m_Work->stamp.fence)
                m_Work->cancelled = true;
            else
                m_Work.reset();
        }

        // Use only after confirmed device removal or proven irrevocable
        // abandonment of an unsubmitted list / drain of submitted GPU use.
        [[nodiscard]] bool RetireAfterQueueDrainedOrDeviceLost(bool safelyAbandonedOrDrained) noexcept
        {
            if (m_Work && m_Work->stamp.fence && m_Backend.Healthy() && !safelyAbandonedOrDrained)
                return false;
            m_Work.reset();
            return true;
        }

        [[nodiscard]] std::uint64_t AllocatedBytes() const noexcept { return m_Work ? m_Work->bundle.physical : 0; }
        [[nodiscard]] std::uint32_t PackedCount() const noexcept { return m_Work ? m_Work->packed : 0; }

    private:
        static constexpr auto Max = (std::numeric_limits<std::uint64_t>::max)();
        using Kind = Pipeline::ViewKind;
        enum BufferSlot : std::size_t
        {
            Samples,Candidates,CandidateOffsets,ReservedTriangles,ActualWork,ReservationStatus,ScanLocal,ScanTotals,
            ScanBases,ActualOffsets,ActualStatus,Zero,ReservationReadback,ActualReadback,PackedTriangles,FinalStatus,
            FinalReadback,PackedReadback,BufferCount
        };
        enum ViewSlot : std::size_t
        {
            SampleSrv,CandidateSrv,CandidateOffsetSrv,ReservedUav,ActualWorkUav,ReservationUav,ActualWorkSrv,ScanLocalUav,
            ScanTotalsUav,ScanBasesUav,ActualOffsetsUav,ActualStatusUav,ActualOffsetsSrv,ReservedSrv,PackedUav,FinalUav,ViewCount
        };
        enum class Phase { Emit, Between, Compact };
        struct Spec { BufferSlot slot; Base::BufferSpec layout; };
        struct ViewSpec { ViewSlot slot; BufferSlot buffer; Base::ViewSpec layout; };
        struct Bundle
        {
            std::array<Resource,BufferCount> buffers{};
            std::array<Descriptor,ViewCount> views{};
            std::array<std::uint64_t,BufferCount> bytes{};
            std::uint64_t physical = 0;
        };
        struct Work
        {
            Bundle bundle;
            Candidate::Outputs candidate;
            Emit::Outputs emitted;
            Compact::Outputs compacted;
            Proof::Ticket candidateTicket{}, emitTicket{};
            Budget::ScanStatusRecord candidateScan{}, actualScan{};
            Budget::ValidationStatus reservations{};
            std::uint64_t candidateCompleted = 0, emitCompleted = 0, emitListSerial = 0;
            std::uint64_t revision = 0, hardBudget = 0, externalBytes = 0;
            std::uint32_t packed = 0;
            Phase phase = Phase::Emit;
            Async::Submission stamp{};
            bool submitted = false, cancelled = false;
        };

        static Spec Buf(BufferSlot slot,Budget::Buffer b,bool uav=false) noexcept
        {
            return {slot,{b.bytes,D3D12_HEAP_TYPE_DEFAULT,
                uav ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_NONE}};
        }
        static Spec Readback(BufferSlot slot,Budget::Buffer b) noexcept
        {
            return {slot,{b.bytes,D3D12_HEAP_TYPE_READBACK,D3D12_RESOURCE_FLAG_NONE}};
        }
        static ViewSpec View(ViewSlot slot,BufferSlot b,Kind kind,Budget::Buffer buffer) noexcept
        {
            // The original classifier's slot enum is not a tail-resource ID;
            // the backend creates the view on the explicit resource argument.
            return {slot,b,{Base::Buffer::Count,kind,buffer.count,kind == Kind::RawUav ? 0 : buffer.stride}};
        }

        template<std::size_t N>
        Status Measure(const std::array<Spec,N>& specs, Bundle& out) const noexcept
        {
            for (const auto& spec : specs)
            {
                const auto info = m_Backend.Query(spec.layout);
                if (!spec.layout.bytes || !info.alignment || (info.alignment & (info.alignment-1)) ||
                    info.bytes == Max || info.bytes % info.alignment || info.bytes < spec.layout.bytes)
                    return Status::AllocationFailed;
                if (info.bytes > Max-out.physical)
                    return Status::BudgetExceeded;
                out.bytes[spec.slot] = info.bytes;
                out.physical += info.bytes;
            }
            return Status::Prepared;
        }

        template<std::size_t N, std::size_t M, class RetainedBuffer>
        Status Allocate(Bundle& next, const std::array<Spec,N>& buffers, const std::array<ViewSpec,M>& views,
                        std::uint64_t alreadyOwned, Base::Limits limits, RetainedBuffer retained)
        {
            const auto measured = Measure(buffers,next);
            if (measured != Status::Prepared)
                return measured;
            const auto memory = m_Backend.Memory();
            // alreadyOwned remains charged against the private hard limit.
            // DXGI CurrentUsage already covers those resident allocations.
            if (!memory.valid || !Base::Detail::Fits(alreadyOwned,limits.retained,limits.hard) ||
                next.physical > limits.hard-limits.retained-alreadyOwned ||
                !Base::Detail::Fits(next.physical,limits.pendingLocal,memory.localHeadroom))
                return Status::BudgetExceeded;
            if (m_Backend.DescriptorCapacity() < M)
                return Status::DescriptorUnavailable;
            try
            {
                for (const auto& spec : buffers)
                    if (!(next.buffers[spec.slot] = m_Backend.MakeBuffer(spec.layout)))
                        return Status::AllocationFailed;
                for (const auto& spec : views)
                {
                    const auto& buffer = next.buffers[spec.buffer] ? next.buffers[spec.buffer] : retained(spec.buffer);
                    if (!buffer || !(next.views[spec.slot] = m_Backend.MakeView(spec.layout,buffer)))
                        return Status::DescriptorUnavailable;
                }
            }
            catch (const std::bad_alloc&) { return Status::AllocationFailed; }
            return Status::Prepared;
        }

        static void Merge(Bundle& dst, Bundle&& from) noexcept
        {
            for (std::size_t i=0; i<BufferCount; ++i)
                if (from.buffers[i])
                {
                    dst.buffers[i] = std::move(from.buffers[i]);
                    dst.bytes[i] = from.bytes[i];
                }
            for (std::size_t i=0; i<ViewCount; ++i)
                if (from.views[i])
                    dst.views[i] = std::move(from.views[i]);
            dst.physical += from.physical;
        }

        ID3D12Resource* Get(const Work& w,BufferSlot slot) const noexcept { return m_Backend.Get(w.bundle.buffers[slot]); }
        Candidate::BufferState State(const Work& w,BufferSlot slot) const noexcept { return {Get(w,slot)}; }
        D3D12_GPU_DESCRIPTOR_HANDLE Gpu(const Work& w,ViewSlot slot) const noexcept { return m_Backend.Gpu(w.bundle.views[slot]); }

        Status RecordEmit(Work& w,ID3D12GraphicsCommandList* list,const Pipeline::Cache& cache) noexcept
        {
            Emit::PhaseLayout plan;
            if (!Emit::Describe(w.candidate.layout.layout.cells,w.candidateScan.total,plan) ||
                w.bundle.physical < plan.payloadBytes)
                return Status::InvalidInput;
            Emit::Job job;
            job.completed = {&w.candidate,w.candidateTicket,w.revision,w.candidateCompleted,w.candidateScan};
            job.budgetBytes = w.hardBudget;
            job.otherBytes = w.bundle.physical-plan.payloadBytes+w.externalBytes;
            job.heap = m_Backend.Heap();
            job.samples = {Gpu(w,SampleSrv)}; job.candidates = {Gpu(w,CandidateSrv)};
            job.candidateOffsets = {Gpu(w,CandidateOffsetSrv)};
            job.triangles = {State(w,ReservedTriangles),{Gpu(w,ReservedUav)}};
            job.actualWork = {State(w,ActualWork),{Gpu(w,ActualWorkUav)},{Gpu(w,ActualWorkSrv)}};
            job.reservationStatus = {State(w,ReservationStatus),{Gpu(w,ReservationUav)}};
            job.local = {State(w,ScanLocal),{Gpu(w,ScanLocalUav)}};
            job.blockTotals = {State(w,ScanTotals),{Gpu(w,ScanTotalsUav)}};
            job.blockBases = {State(w,ScanBases),{Gpu(w,ScanBasesUav)}};
            job.actualOffsets = {State(w,ActualOffsets),{Gpu(w,ActualOffsetsUav)}};
            job.scanStatus = {State(w,ActualStatus),{Gpu(w,ActualStatusUav)}};
            job.zeroUpload = Get(w,Zero);
            job.reservationReadback = Get(w,ReservationReadback);
            job.scanReadback = Get(w,ActualReadback);
            return Translate(Emit::Record(m_Backend.Device(),list,cache,job,w.emitted));
        }

        Status RecordCompact(Work& w,ID3D12GraphicsCommandList* list,const Pipeline::Cache& cache) noexcept
        {
            Compact::PhaseLayout plan;
            if (!Compact::Describe(w.emitted.layout.layout.cells,w.emitted.candidateTotal,w.packed,plan) ||
                w.bundle.physical < plan.payloadBytes)
                return Status::InvalidInput;
            Compact::Job job;
            job.completed = {&w.emitted,w.emitTicket,w.revision,w.emitCompleted,w.reservations,w.actualScan};
            job.budgetBytes = w.hardBudget;
            job.otherBytes = w.bundle.physical-plan.payloadBytes+w.externalBytes;
            job.heap = m_Backend.Heap();
            job.actualWork = {Gpu(w,ActualWorkSrv)}; job.candidateOffsets = {Gpu(w,CandidateOffsetSrv)};
            job.actualOffsets = {Gpu(w,ActualOffsetsSrv)}; job.sourceTriangles = {Gpu(w,ReservedSrv)};
            job.packedTriangles = {State(w,PackedTriangles),{Gpu(w,PackedUav)}};
            job.status = {State(w,FinalStatus),{Gpu(w,FinalUav)}};
            job.zeroUpload = Get(w,Zero);
            job.statusReadback = Get(w,FinalReadback);
            job.packedReadback = Get(w,PackedReadback);
            return Translate(Compact::Record(m_Backend.Device(),list,cache,job,w.compacted));
        }

        static void RetainCompactInputs(Work& w) noexcept
        {
            for (std::size_t i=0;i<ViewCount;++i)
                if (i != CandidateOffsetSrv && i != ActualWorkSrv)
                    w.bundle.views[i] = {};
            for (std::size_t i=0;i<BufferCount;++i)
                if (i != CandidateOffsets && i != ReservedTriangles && i != ActualWork && i != ActualOffsets && i != Zero)
                {
                    w.bundle.buffers[i] = Resource{};
                    w.bundle.physical -= w.bundle.bytes[i];
                    w.bundle.bytes[i] = 0;
                }
            // Only keep pointers still backed by the surviving resource set.
            w.candidate = {};
            w.emitted.local = w.emitted.blockTotals = w.emitted.blockBases = w.emitted.reservationStatus = w.emitted.scanStatus = {};
            w.emitted.reservationReadback = w.emitted.scanReadback = nullptr;
        }

        template<class StageStatus>
        static Status Translate(StageStatus status) noexcept
        {
            switch (status)
            {
            case StageStatus::Recorded: return Status::Recorded;
            case StageStatus::Empty: return Status::Empty;
            case StageStatus::Pending: return Status::Pending;
            case StageStatus::Stale: return Status::Stale;
            case StageStatus::BudgetExceeded: return Status::BudgetExceeded;
            case StageStatus::PipelineUnavailable: return Status::Unavailable;
            case StageStatus::InvalidInput: return Status::InvalidInput;
            default: return Status::Rejected;
            }
        }

        Status Finish(Status status) noexcept { m_Work.reset(); return status; }
        Backend& m_Backend;
        std::optional<Work> m_Work;
    };
}
