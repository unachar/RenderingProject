#pragma once
#include "fieldmeshgpuclassify.h"

#include <algorithm>
#include <cmath>
#include <exception>
#include <limits>
#include <new>
#include <optional>
#include <span>
#include <type_traits>
#include <utility>

namespace UnifiedField::FieldMeshGpuStorage
{
    namespace Classify = FieldMeshGpuClassify;
    namespace Budget = FieldMeshBudget;
    namespace Pipeline = FieldMeshGpuPipeline;
    namespace Proof = FieldMeshDispatch;

    enum class Buffer : std::size_t { Samples, Candidates, Local, Totals, Bases, Offsets, Status,
                                      ZeroUpload, SampleUpload, Readback, Count };
    struct BufferSpec { std::uint64_t bytes; D3D12_HEAP_TYPE heap; D3D12_RESOURCE_FLAGS flags; };
    struct ViewSpec { Buffer buffer; Pipeline::ViewKind kind; std::uint32_t count, stride; };
    struct AllocationInfo { std::uint64_t bytes, alignment; };
    struct MemoryWindow { std::uint64_t localHeadroom; bool valid; };
    struct Limits
    {
        std::uint64_t hard = 0, retained = 0; // Other private peak allocations.
        // Only charges not yet included in the current DXGI usage snapshot.
        std::uint64_t pendingLocal = 0;
    };
    struct Request
    {
        Budget::Cells cells{};
        std::uint32_t maxTriangles = 0;
        std::uint64_t revision = 0; // Identity covering graph, settings and scene.
        Limits limits;
        std::span<const float> samples;
    };

    enum class Status
    {
        Idle, Busy, InvalidInput, BudgetExceeded, AllocationFailed, DescriptorUnavailable, UploadFailed,
        Prepared, Pending, Stale, DeviceLost, ReadbackFailed, CandidateRejected, Empty, Ready
    };

    namespace Detail
    {
        constexpr auto Count = static_cast<std::size_t>(Buffer::Count);
        constexpr std::size_t Views = 8;
        constexpr std::size_t Slot(Buffer b) noexcept { return static_cast<std::size_t>(b); }

        constexpr auto BufferSpecs(const Classify::PhaseLayout& p) noexcept
        {
            const auto gpu = [](std::uint64_t bytes, bool uav = false) {
                return BufferSpec{bytes,D3D12_HEAP_TYPE_DEFAULT,
                    uav ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_NONE};
            };
            const auto status = p.scan.status.bytes;
            return std::array<BufferSpec,Count>{{
                gpu(p.samples.bytes), gpu(p.candidates.bytes,true), gpu(p.scan.local.bytes,true),
                gpu(p.scan.blockTotals.bytes,true), gpu(p.scan.blockBases.bytes,true), gpu(p.offsets.bytes,true),
                gpu(status,true), {status,D3D12_HEAP_TYPE_UPLOAD,D3D12_RESOURCE_FLAG_NONE},
                {p.samples.bytes,D3D12_HEAP_TYPE_UPLOAD,D3D12_RESOURCE_FLAG_NONE},
                {status,D3D12_HEAP_TYPE_READBACK,D3D12_RESOURCE_FLAG_NONE}}};
        }

        constexpr auto ViewSpecs(const Classify::PhaseLayout& p) noexcept
        {
            using K = Pipeline::ViewKind;
            return std::array<ViewSpec,Views>{{
                {Buffer::Samples,K::StructuredSrv,p.samples.count,p.samples.stride},
                {Buffer::Candidates,K::StructuredUav,p.candidates.count,p.candidates.stride},
                {Buffer::Candidates,K::StructuredSrv,p.candidates.count,p.candidates.stride},
                {Buffer::Local,K::StructuredUav,p.scan.local.count,p.scan.local.stride},
                {Buffer::Totals,K::StructuredUav,p.scan.blockTotals.count,p.scan.blockTotals.stride},
                {Buffer::Bases,K::StructuredUav,p.scan.blockBases.count,p.scan.blockBases.stride},
                {Buffer::Offsets,K::StructuredUav,p.offsets.count,p.offsets.stride},
                {Buffer::Status,K::RawUav,p.scan.status.count,0}}};
        }

        constexpr bool Fits(std::uint64_t sum, std::uint64_t debt, std::uint64_t limit) noexcept
        {
            return debt <= limit && sum <= limit-debt;
        }
    }

    // Render-thread-only private slot. The backend owns no queue or PSO.
    template<class Backend> class Owner
    {
    public:
        using Resource = typename Backend::Buffer;
        using Lease = typename Backend::Descriptor;
        static_assert(std::is_nothrow_move_constructible_v<Resource> && std::is_nothrow_move_constructible_v<Lease>);

        // New submission: default buffers have decayed to COMMON. Reuse the
        // two SRVs, allocate a separate offsets SRV, and hold through Emit's fence.
        struct EmitSeed
        {
            Resource samples, candidates, offsets;
            Lease sampleSrv, candidateSrv;
            Budget::Cells cells{};
            std::uint32_t reserved = 0;
            std::uint64_t revision = 0, physicalBytes = 0;
            // Preserve the readback and actual fence proven by Poll. The next
            // recorder rechecks this receipt; a reservation count alone is not proof.
            Proof::Ticket ticket{};
            std::uint64_t completedFence = 0;
            Budget::ScanStatusRecord scan{};
            std::uint32_t triangleLimit = 0;
        };

        explicit Owner(Backend& backend) noexcept : m_Backend(backend) {}
        Owner(const Owner&) = delete;
        Owner& operator=(const Owner&) = delete;
        ~Owner()
        {
            // Renderer owns this slot until Poll or a proven-safe teardown.
            // Never let misuse release resources referred to by GPU commands.
            if (m_Job && m_Job->pendingFence)
                std::terminate();
        }

        [[nodiscard]] Status Prepare(const Request& request)
        {
            if (m_Job)
                return Status::Busy;
            if (!m_Backend.Healthy())
                return Status::DeviceLost;
            Work next;
            if (!request.revision || !m_Backend.Heap() || !Classify::Describe(request.cells,next.phase) ||
                request.maxTriangles > next.phase.layout.maxTriangles || request.samples.size() != next.phase.samples.count ||
                !std::all_of(request.samples.begin(),request.samples.end(),[](float x) { return std::isfinite(x); }))
                return Status::InvalidInput;
            const auto buffers = Detail::BufferSpecs(next.phase);
            const auto views = Detail::ViewSpecs(next.phase);
            for (std::size_t i = 0; i < buffers.size(); ++i)
            {
                const auto size = m_Backend.Query(buffers[i]);
                constexpr auto max = (std::numeric_limits<std::uint64_t>::max)();
                if (!size.alignment || (size.alignment & (size.alignment-1)) || size.bytes == max ||
                    size.bytes % size.alignment || size.bytes < buffers[i].bytes)
                    return Status::AllocationFailed;
                if (size.bytes > max-next.physicalBytes)
                    return Status::BudgetExceeded;
                next.bytes[i] = size.bytes;
                next.physicalBytes += size.bytes;
            }
            const auto memory = m_Backend.Memory();
            // Conservative staging accounting also covers UMA. No implicit
            // alignment rounding or assumption about physical residency.
            if (!memory.valid || !Detail::Fits(next.physicalBytes,request.limits.retained,request.limits.hard) ||
                !Detail::Fits(next.physicalBytes,request.limits.pendingLocal,memory.localHeadroom))
                return Status::BudgetExceeded;
            if (m_Backend.DescriptorCapacity() < views.size())
                return Status::DescriptorUnavailable;
            try
            {
                for (std::size_t i = 0; i < buffers.size(); ++i)
                    if (!(next.buffers[i] = m_Backend.MakeBuffer(buffers[i])))
                        return Status::AllocationFailed;
                const Budget::ScanStatusRecord zero{};
                if (!m_Backend.Write(next.buffers[Detail::Slot(Buffer::SampleUpload)],
                                     request.samples.data(),request.samples.size_bytes()) ||
                    !m_Backend.Write(next.buffers[Detail::Slot(Buffer::ZeroUpload)],&zero,sizeof(zero)))
                    return Status::UploadFailed;
                for (std::size_t i = 0; i < views.size(); ++i)
                    if (!(next.views[i] = m_Backend.MakeView(views[i],next.buffers[Detail::Slot(views[i].buffer)])))
                        return Status::DescriptorUnavailable;
            }
            catch (const std::bad_alloc&) { return Status::AllocationFailed; }

            next.revision = request.revision;
            next.native = NativeJob(request,next);
            m_Job.emplace(std::move(next));
            return Status::Prepared;
        }

        [[nodiscard]] Classify::Status Record(ID3D12GraphicsCommandList* list,const Pipeline::Cache& cache,
                                               std::uint64_t pendingFence) noexcept
        {
            if (!m_Job || m_Job->pendingFence || !pendingFence ||
                pendingFence == (std::numeric_limits<std::uint64_t>::max)() || !m_Backend.Healthy())
                return Classify::Status::InvalidInput;
            Classify::Outputs ignored;
            const auto result = Classify::Record(m_Backend.Device(),list,cache,m_Job->native,ignored);
            if (result == Classify::Status::Recorded)
            {
                m_Job->pendingFence = pendingFence;
                for (auto& lease : m_Job->views)
                    m_Backend.MarkReferenced(lease);
            }
            return result;
        }

        // Call only from successful SignalFrame for the very list recorded.
        // A predicted fence, a drain token, and another frame do not qualify.
        [[nodiscard]] bool Submitted(std::uint64_t actualFence) noexcept
        {
            if (!m_Job || !actualFence || m_Job->pendingFence != actualFence || m_Job->submitted)
                return false;
            m_Job->submitted = true;
            return true;
        }

        void Cancel() noexcept
        {
            if (!m_Job)
                return;
            if (m_Job->pendingFence)
                m_Job->cancelled = true;
            else
                m_Job.reset();
        }

        [[nodiscard]] Status Poll(std::uint64_t currentRevision,std::uint64_t completedFence,EmitSeed& out)
        {
            if (!m_Job)
                return Status::Idle;
            if (!m_Backend.Healthy())
                return Finish(Status::DeviceLost);
            auto& work = *m_Job;
            if (!work.pendingFence)
                return Status::Prepared;
            if (!work.submitted || completedFence == (std::numeric_limits<std::uint64_t>::max)() ||
                completedFence < work.pendingFence)
                return Status::Pending;
            if (work.cancelled || currentRevision != work.revision)
                return Finish(Status::Stale);
            // Do not overwrite resources a caller may have handed to Emit.
            if (out.samples || out.candidates || out.offsets || out.sampleSrv || out.candidateSrv)
                return Status::Busy;
            Budget::ScanStatusRecord proof;
            const bool read = m_Backend.Read(work.buffers[Detail::Slot(Buffer::Readback)],&proof,sizeof(proof));
            if (!m_Backend.Healthy())
                return Finish(Status::DeviceLost);
            if (!read)
                return Finish(Status::ReadbackFailed);
            std::uint32_t count = 0;
            const auto result = Proof::CheckCandidates({work.revision,work.pendingFence},currentRevision,completedFence,
                work.native.cells,proof,work.native.triangleLimit,count);
            if (result != Proof::Status::Ready)
                return Finish(result == Proof::Status::Empty ? Status::Empty : Status::CandidateRejected);
            const auto sample = Detail::Slot(Buffer::Samples), cell = Detail::Slot(Buffer::Candidates),
                       offsets = Detail::Slot(Buffer::Offsets);
            out = {std::move(work.buffers[sample]),std::move(work.buffers[cell]),std::move(work.buffers[offsets]),
                   std::move(work.views[0]),std::move(work.views[2]),work.native.cells,count,work.revision,
                   work.bytes[sample]+work.bytes[cell]+work.bytes[offsets],
                   {work.revision,work.pendingFence},completedFence,proof,work.native.triangleLimit};
            return Finish(Status::Ready);
        }

        // Only after the renderer's established idle drain (and irrevocable
        // abandonment of any unsubmitted list) or confirmed device removal.
        [[nodiscard]] bool RetireAfterQueueDrainedOrDeviceLost(bool drainedAndAbandoned) noexcept
        {
            if (m_Job && m_Job->pendingFence && m_Backend.Healthy() && !drainedAndAbandoned)
                return false;
            m_Job.reset();
            return true;
        }
        [[nodiscard]] std::uint64_t AllocatedBytes() const noexcept { return m_Job ? m_Job->physicalBytes : 0; }

    private:
        struct Work
        {
            Classify::PhaseLayout phase;
            std::array<Resource,Detail::Count> buffers{};
            std::array<Lease,Detail::Views> views{};
            std::array<std::uint64_t,Detail::Count> bytes{};
            Classify::Job native;
            std::uint64_t physicalBytes = 0, revision = 0, pendingFence = 0;
            bool submitted = false, cancelled = false;
        };

        Classify::Job NativeJob(const Request& request,const Work& work)
        {
            const auto get = [&](Buffer slot) { return m_Backend.Get(work.buffers[Detail::Slot(slot)]); };
            const auto state = [&](Buffer slot) { return Classify::BufferState{get(slot),D3D12_RESOURCE_STATE_COMMON}; };
            const auto gpu = [&](std::size_t slot) { return m_Backend.Gpu(work.views[slot]); };
            Classify::Job job;
            job.cells = request.cells;
            job.triangleLimit = request.maxTriangles;
            job.budgetBytes = request.limits.hard;
            job.otherBytes = work.physicalBytes - (work.phase.payloadBytes + work.phase.samples.bytes) + request.limits.retained;
            job.heap = m_Backend.Heap();
            job.samples = {state(Buffer::Samples),{gpu(0)}};
            job.candidates = {state(Buffer::Candidates),{gpu(1)},{gpu(2)}};
            job.local = {state(Buffer::Local),{gpu(3)}};
            job.blockTotals = {state(Buffer::Totals),{gpu(4)}};
            job.blockBases = {state(Buffer::Bases),{gpu(5)}};
            job.offsets = {state(Buffer::Offsets),{gpu(6)}};
            job.status = {state(Buffer::Status),{gpu(7)}};
            job.zeroUpload = get(Buffer::ZeroUpload);
            job.sampleUpload = get(Buffer::SampleUpload);
            job.statusReadback = get(Buffer::Readback);
            return job;
        }

        Status Finish(Status status) noexcept { m_Job.reset(); return status; }
        Backend& m_Backend;
        std::optional<Work> m_Job;
    };
}
