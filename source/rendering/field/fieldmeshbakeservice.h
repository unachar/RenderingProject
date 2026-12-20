#pragma once

#include "fieldmeshgputailstorage.h"
#include "fieldmeshreadback.h"

#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace UnifiedField::FieldMeshBake
{
    namespace Surface = FieldSurface;
    namespace Async = FieldMeshGpuAsync;
    namespace Initial = FieldMeshGpuStorage;
    namespace Tail = FieldMeshGpuTailStorage;
    namespace Pipeline = FieldMeshGpuPipeline;
    namespace Readback = FieldMeshReadback;

    using Evaluator = std::function<double(Surface::Vec3)>;
    inline constexpr std::uint32_t MaxAxisCells = 32;
    inline constexpr std::uint32_t MaxTriangles = 48u * 1024u;

    struct BakeRequest
    {
        std::uint64_t revision = 0;
        Surface::Grid grid{};
        // Fully immutable, deterministic signed field in local units. Must
        // be safe on the host worker and valid through a one-cell halo.
        std::shared_ptr<const Evaluator> evaluator;
        Initial::Limits gpuLimits{};
        std::uint32_t maxTriangles = MaxTriangles;
    };

    enum class Source { Gpu, Cpu };
    struct Result
    {
        std::uint64_t revision = 0;
        Surface::Mesh mesh;
        Source via = Source::Cpu;
        bool empty = false;
    };

    namespace Detail
    {
        // This does not acquire or re-map GPU memory. Both attempts use the
        // same authenticated, tightly packed result under the same limits.
        // Bad data are never "repaired" by a retry; the service's normal CPU
        // fallback is the only way to recover from them.
        template<class Sample>
        [[nodiscard]] Readback::Status DecodeCompletedReadback(const Surface::Grid& grid, Readback::PackedView packed,
              Sample&& sample, Surface::Mesh& mesh, Readback::Limits limits)
        {
            Readback::IndexedStatistics indexed;
            const auto status=Readback::DecodeIndexed(grid,packed,sample,mesh,indexed,limits);
            if (status!=Readback::Status::LimitExceeded)
                return status;
            Readback::Statistics legacy;
            return Readback::Decode(grid,packed,sample,mesh,legacy,limits);
        }
    }

    // Render-thread service. The host owns the CPU scheduler, queue, PSO
    // cache, revisions and actual scene replacement. A CPU task owns its
    // complete snapshot; its Run() never reads service/scene state.
    template<class Backend>
    class Service
    {
    private:
        using TailOwner = Tail::Owner<Backend>;
        using Grid = Surface::Grid;

        static std::array<std::uint32_t,3> Cells(const Grid& g) noexcept { return {g.cellsX,g.cellsY,g.cellsZ}; }

        static bool Axes(const Grid& g, std::array<std::array<double,MaxAxisCells+1>,3>* out = nullptr) noexcept
        {
            const auto n=Cells(g);
            const std::array lo{g.min.x,g.min.y,g.min.z}, hi{g.max.x,g.max.y,g.max.z};
            for (std::size_t k=0;k<n.size();++k)
            {
                if (!n[k] || n[k]>MaxAxisCells || !std::isfinite(lo[k]) || !std::isfinite(hi[k]) ||
                    !std::isfinite(hi[k]-lo[k]) || !(hi[k]>lo[k]))
                    return false;
                double prev=lo[k];
                for (std::uint32_t i=0;i<=n[k];++i)
                {
                    const double next=Surface::detail::axis(lo[k],hi[k],i,n[k]);
                    if (i && !(next>prev))
                        return false;
                    if (out)
                        (*out)[k][i]=next;
                    prev=next;
                }
            }
            return true;
        }

    public:
        class Completion
        {
            friend class Service;
            Async::Token token{};
            Async::CpuResult state=Async::CpuResult::Failed;
            std::vector<float> lattice;
            Surface::Mesh mesh;
        public:
            Completion()=default;
            Completion(Completion&& other) noexcept
                : token(std::exchange(other.token,{})),state(other.state),
                  lattice(std::move(other.lattice)),mesh(std::move(other.mesh)) {}
            // Assigning over an unreported result would strand its job.
            Completion& operator=(Completion&&)=delete;
        };

        class Task
        {
            friend class Service;
            Task(Async::Token id,BakeRequest input,typename TailOwner::DecodeSeed decoded)
                : token(id),request(std::move(input)),packed(std::move(decoded)) {}
            Async::Token token{};
            BakeRequest request;
            typename TailOwner::DecodeSeed packed;
        public:
            Task(Task&& other) noexcept
                : token(std::exchange(other.token,{})),request(std::move(other.request)),packed(std::move(other.packed)) {}
            Task& operator=(Task&&)=delete;
            [[nodiscard]] Async::Token Id() const noexcept { return token; }

            [[nodiscard]] Completion Run() && noexcept
            {
                Completion done;
                done.token=std::exchange(token,{});
                if (!done.token.owner || !request.evaluator)
                    return done;
                auto decodeInput=std::move(packed);
                try
                {
                    const auto sample=[&](Surface::Vec3 p){ return (*request.evaluator)(p); };
                    if (done.token.stage==Async::Stage::Sample)
                    {
                        std::array<std::array<double,MaxAxisCells+1>,3> axes{};
                        if (!Axes(request.grid,&axes))
                            return done;
                        const auto n=Cells(request.grid);
                        done.lattice.reserve(std::size_t(n[0]+1)*(n[1]+1)*(n[2]+1));
                        for (std::uint32_t z=0;z<=n[2];++z)
                            for (std::uint32_t y=0;y<=n[1];++y)
                                for (std::uint32_t x=0;x<=n[0];++x)
                                {
                                    const double v=sample({axes[0][x],axes[1][y],axes[2][z]});
                                    if (!std::isfinite(v))
                                        return done;
                                    // Do not let binary32 silently change the solid mask.
                                    if (std::abs(v)>(std::numeric_limits<float>::max)() ||
                                        (v<0 && !(static_cast<float>(v)<0)))
                                    {
                                        done.state=Async::CpuResult::CpuFallback;
                                        return done;
                                    }
                                    done.lattice.push_back(static_cast<float>(v));
                                }
                        done.state=Async::CpuResult::GpuReady;
                    }
                    else if (done.token.stage==Async::Stage::Fallback)
                    {
                        const Surface::Limits limits{MaxAxisCells*MaxAxisCells*MaxAxisCells,
                            request.maxTriangles*3u, request.maxTriangles};
                        if (Surface::Extract(request.grid,sample,done.mesh,limits)==Surface::Status::Ok)
                            done.state=done.mesh.indices.empty()?Async::CpuResult::Empty:Async::CpuResult::Mesh;
                    }
                    else if (done.token.stage==Async::Stage::Decode && decodeInput.ticket.revision==done.token.revision)
                    {
                        auto decoded=Readback::Status::InvalidReadback;
                        const bool mapped=Backend::WithPacked(decodeInput.readback,static_cast<std::size_t>(decodeInput.bytes),
                            [&](const void* bytes)
                            {
                                decoded=Detail::DecodeCompletedReadback(request.grid,
                                    {bytes,static_cast<std::size_t>(decodeInput.bytes),
                                     sizeof(FieldMeshBudget::TriangleRecord),decodeInput.triangles},sample,done.mesh,
                                    {request.maxTriangles,Readback::Limits{}.maxPeakBytes});
                            });
                        if (mapped && decoded==Readback::Status::Ok)
                            done.state=Async::CpuResult::Mesh;
                    }
                }
                catch (...) { done.state=Async::CpuResult::Failed; }
                return done;
            }
        };

        explicit Service(Backend& backend) noexcept : m_Backend(backend), m_Classify(backend), m_Tail(backend) {}
        Service(const Service&)=delete;
        Service& operator=(const Service&)=delete;

        [[nodiscard]] Async::RequestResult Queue(BakeRequest request) noexcept
        {
            const bool valid=request.evaluator && *request.evaluator && request.maxTriangles &&
                request.maxTriangles<=MaxTriangles && Axes(request.grid);
            const auto outcome=m_State.Request(request.revision, valid?request.maxTriangles:
                (std::numeric_limits<std::uint32_t>::max)());
            if (outcome==Async::RequestResult::Accepted || outcome==Async::RequestResult::InvalidRequest)
            {
                m_Requested=request.revision;
                m_Queued=std::move(request);
                CancelNative();
                Reconcile();
            }
            return outcome;
        }

        [[nodiscard]] Async::Notice Next() const noexcept { return m_State.Next(); }
        [[nodiscard]] Async::Publication Displayed() const noexcept { return m_State.Displayed(); }
        [[nodiscard]] bool Drained() const noexcept { return m_State.Drained() && !m_Flight; }

        [[nodiscard]] std::optional<Task> TakeCpuWork()
        {
            const auto step=m_State.Next();
            if (!m_Active || m_Active->revision!=step.token.revision)
                return {};
            if (step.action!=Async::Action::StartSamples && step.action!=Async::Action::Decode &&
                step.action!=Async::Action::CpuFallback)
                return {};
            if (!m_State.BeginCpu(step.token))
                return {};
            typename TailOwner::DecodeSeed packed;
            if (step.action==Async::Action::Decode)
                packed=std::move(m_Decode);
            return Task(step.token,*m_Active,std::move(packed));
        }

        [[nodiscard]] bool CompleteCpu(Completion done) noexcept
        {
            if (!m_State.EndCpu(done.token,done.state))
                return false;
            const auto step=m_State.Next();
            if (step.action==Async::Action::RecordClassify)
                m_Samples=std::move(done.lattice);
            if (step.action==Async::Action::PublishMesh || step.action==Async::Action::PublishEmpty)
                m_Result={done.token.revision,std::move(done.mesh),
                    done.token.stage==Async::Stage::Decode?Source::Gpu:Source::Cpu,
                    step.action==Async::Action::PublishEmpty};
            Reconcile();
            return true;
        }

        // Call only when the host could not start a worker, or that worker is
        // known to have ended without a completion. Never abandon live work.
        [[nodiscard]] bool FailCpu(Async::Token token) noexcept
        {
            Completion failed;
            failed.token=token;
            return CompleteCpu(std::move(failed));
        }

        // Only native recorders that fully preflight can reach Recorded.
        // The borrowed cache must already be initialized for this device.
        [[nodiscard]] bool Record(ID3D12GraphicsCommandList* list,const Pipeline::Cache& cache,Async::Submission expected)
        {
            const auto step=m_State.Next();
            if (!m_Active || m_Flight || m_Active->revision!=step.token.revision ||
                !m_State.BeginRecord(step.token,expected))
                return false;
            bool recorded=false;
            try
            {
                if (step.action==Async::Action::RecordClassify && Ready(cache,Pipeline::Pass::Classify))
                {
                    FieldMeshBudget::Layout layout;
                    const auto cells=Cells(m_Active->grid);
                    if (FieldMeshBudget::Describe(cells,layout)==FieldMeshBudget::Status::Ok &&
                        m_Classify.Prepare({cells,(std::min)(layout.maxTriangles,m_Active->maxTriangles),m_Active->revision,
                                            m_Active->gpuLimits,m_Samples})==Initial::Status::Prepared)
                        recorded=m_Classify.Record(list,cache,expected.fence)==FieldMeshGpuClassify::Status::Recorded;
                }
                else if (step.action==Async::Action::RecordEmit && Ready(cache,Pipeline::Pass::EmitMesh))
                {
                    if (m_Tail.PrepareEmit(m_EmitSeed,m_Active->revision,m_Active->gpuLimits)==Tail::Status::Prepared)
                        recorded=m_Tail.Record(list,cache,expected)==Tail::Status::Recorded;
                }
                else if (step.action==Async::Action::RecordCompact && Ready(cache,Pipeline::Pass::CompactMesh))
                {
                    if (m_Tail.PrepareCompact(m_Active->revision,m_Active->gpuLimits)==Tail::Status::Prepared)
                        recorded=m_Tail.Record(list,cache,expected)==Tail::Status::Recorded;
                }
            }
            catch (...) { recorded=false; } // Exceptions only occur before native recorders' noexcept command phase.
            m_Samples=std::vector<float>{};
            if (recorded)
                m_Flight=Flight{step.token,expected};
            const bool advanced=m_State.EndRecord(step.token,recorded?Async::RecordResult::Recorded:Async::RecordResult::Unavailable);
            if (!advanced)
                std::terminate(); // An untracked recorded list must never free resources.
            if (!recorded)
                DiscardUnrecorded();
            Reconcile();
            return recorded;
        }

        // Call immediately after ExecuteCommandLists, before Present or
        // Signal can fail. Once executed, abandonment is not legal even if
        // the queue did not provide a completion fence for this list.
        [[nodiscard]] bool Executed(Async::Submission exact) noexcept
        {
            if (!m_Flight || !(m_Flight->stamp==exact) || m_Flight->executed ||
                m_State.Next().wait!=Async::Wait::ActualSubmit)
                return false;
            m_Flight->executed=true;
            return true;
        }

        // Forward this from the actual successful submission/signal for the
        // exact list. Passing its predicted number before the signal is wrong.
        [[nodiscard]] bool Submitted(Async::Submission actual) noexcept
        {
            if (!m_Flight || !m_Flight->executed || !(m_Flight->stamp==actual) || m_State.Next().wait!=Async::Wait::ActualSubmit ||
                !(m_State.Next().token==m_Flight->token))
                return false;
            const bool confirmed=m_Flight->token.stage==Async::Stage::Classify ?
                m_Classify.Submitted(actual.fence):m_Tail.Submitted(actual);
            return confirmed && m_State.MarkSubmitted(m_Flight->token,actual);
        }

        // Healthy actual completion only; on genuine device removal a
        // separately verified health check allows retiring pending work.
        [[nodiscard]] bool Completed(std::uint64_t completed,bool healthy)
        {
            if (!m_Flight)
                return false;
            const auto token=m_Flight->token;
            if (!m_Backend.Healthy())
            {
                const bool first=m_Classify.RetireAfterQueueDrainedOrDeviceLost(false);
                const bool tail=m_Tail.RetireAfterQueueDrainedOrDeviceLost(false);
                if (!first || !tail || !m_State.ConfirmDeviceLost(token))
                    return false;
                m_Flight.reset();
                Reconcile();
                return true;
            }
            if (!healthy || !m_State.ObserveFence(token,completed,healthy))
                return false;

            const bool discarded=m_State.Next().action==Async::Action::Retire;
            const auto revision=discarded ? 0 : token.revision;
            Async::ProofResult proof=Async::ProofResult::Rejected;
            std::uint32_t count=0;
            if (token.stage==Async::Stage::Classify)
            {
                switch (m_Classify.Poll(revision,completed,m_EmitSeed))
                {
                case Initial::Status::Ready: proof=Async::ProofResult::Verified; count=m_EmitSeed.reserved; break;
                case Initial::Status::Empty: proof=Async::ProofResult::Empty; break;
                case Initial::Status::Pending: case Initial::Status::Busy: std::terminate(); // Owner and state must share one exact fence.
                default: break;
                }
            }
            else
            {
                switch (m_Tail.Poll(revision,completed,m_Decode))
                {
                case Tail::Status::ReadyForCompact: proof=Async::ProofResult::Verified; count=m_Tail.PackedCount(); break;
                case Tail::Status::ReadyForDecode: proof=Async::ProofResult::Verified; count=m_Decode.triangles; break;
                case Tail::Status::Empty: proof=Async::ProofResult::Empty; break;
                case Tail::Status::Pending: case Tail::Status::Busy: std::terminate();
                default: break;
                }
            }
            m_Flight.reset();
            if (!discarded)
            {
                if (!m_State.EndProof(token,proof,count))
                    std::terminate();
                if (m_State.Next().action==Async::Action::PublishEmpty)
                    m_Result={token.revision,{},Source::Gpu,true};
                else if (m_State.Next().action==Async::Action::CpuFallback)
                    DiscardUnrecorded();
            }
            Reconcile();
            return true;
        }

        template<class Publisher>
        [[nodiscard]] Async::PublishResult Publish(std::uint64_t revision,Publisher&& replace)
        {
            const auto step=m_State.Next();
            if (!revision || revision!=step.token.revision || m_Result.revision!=revision)
                return Async::PublishResult::Rejected;
            const auto out=m_State.Publish(step.token,[&](bool)
            {
                return std::forward<Publisher>(replace)(std::as_const(m_Result));
            });
            Reconcile();
            return out;
        }

        [[nodiscard]] bool AcknowledgeFailure(std::uint64_t revision) noexcept
        {
            const auto step=m_State.Next();
            if (!revision || step.token.revision!=revision || !m_State.AcknowledgeFailure(step.token))
                return false;
            Reconcile();
            return true;
        }

        [[nodiscard]] bool Cancel(std::uint64_t revision) noexcept
        {
            if (!m_State.Cancel(revision))
                return false;
            m_Requested=0;
            m_Queued.reset();
            CancelNative();
            Reconcile();
            return true;
        }

        void Shutdown() noexcept
        {
            m_State.Shutdown();
            m_Requested=0;
            m_Queued.reset();
            CancelNative();
            Reconcile();
        }

        // The host must have irrevocably abandoned the exact unsubmitted
        // list. Never call after ExecuteCommandLists, even if Signal failed.
        [[nodiscard]] bool AbandonNeverSubmitted(Async::Submission abandoned) noexcept
        {
            if (!m_Flight || m_Flight->executed || !(m_Flight->stamp==abandoned) ||
                !m_State.AbandonNeverSubmitted(m_Flight->token,abandoned))
                return false;
            if (!m_Classify.RetireAfterQueueDrainedOrDeviceLost(true) || !m_Tail.RetireAfterQueueDrainedOrDeviceLost(true))
                std::terminate();
            m_Flight.reset();
            Reconcile();
            return true;
        }

        // For teardown of an already executed list if the signal failed.
        // Host has canceled permanently or called Shutdown and separately
        // proved that the whole queue drained, and abandoned unsent lists.
        [[nodiscard]] bool RetireAfterConfirmedDrain() noexcept
        {
            if (m_Requested)
                return false;
            if (!m_Classify.RetireAfterQueueDrainedOrDeviceLost(true) || !m_Tail.RetireAfterQueueDrainedOrDeviceLost(true))
                return false;
            if (m_Flight)
            {
                // Same logical 'abandon result' transition after an actual
                // safe drain; no readback or publication of that work.
                if (!m_State.ConfirmDeviceLost(m_Flight->token))
                    return false;
                m_Flight.reset();
            }
            Reconcile();
            return true;
        }

    private:
        struct Flight { Async::Token token; Async::Submission stamp; bool executed=false; };
        bool Ready(const Pipeline::Cache& cache,Pipeline::Pass pass) const noexcept
        {
            return m_Backend.Healthy() && bool(cache.Get(m_Backend.Device(),pass));
        }
        void CancelNative() noexcept { m_Classify.Cancel(); m_Tail.Cancel(); }
        void DiscardUnrecorded() noexcept
        {
            CancelNative();
            m_EmitSeed={};
            m_Decode={};
        }
        void Reconcile() noexcept
        {
            if (m_State.Next().action==Async::Action::Retire && !m_Flight)
            {
                const auto token=m_State.Next().token;
                DiscardUnrecorded();
                m_Samples=std::vector<float>{};
                m_Result={};
                m_Active.reset();
                if (!m_State.Retired(token))
                    std::terminate();
            }
            if (!m_Active && m_Queued && m_State.Next().token.revision==m_Queued->revision)
            {
                m_Active=std::move(*m_Queued);
                m_Queued.reset();
            }
        }

        Backend& m_Backend;
        Async::Coordinator m_State;
        Initial::Owner<Backend> m_Classify;
        TailOwner m_Tail;
        typename TailOwner::EmitSeed m_EmitSeed;
        typename TailOwner::DecodeSeed m_Decode;
        std::optional<Flight> m_Flight;
        std::optional<BakeRequest> m_Active,m_Queued;
        std::uint64_t m_Requested=0;
        std::vector<float> m_Samples;
        Result m_Result;
    };
}

#if defined(_WIN32)
#include "fieldmeshgpuclassifynative.h"

namespace UnifiedField::FieldMeshBake
{
    class NativeBackend final : public Initial::NativeBackend
    {
    public:
        using Visitor = void (*)(void*,const void*);
        [[nodiscard]] static bool VisitPacked(const Buffer& readback,std::size_t bytes,void* context,Visitor visitor);

        template<class F>
        static bool WithPacked(const Buffer& readback,std::size_t bytes,F visitor)
        {
            return VisitPacked(readback,bytes,&visitor,[](void* context,const void* data)
            {
                (*static_cast<F*>(context))(data);
            });
        }
    };
    using FieldMeshBakeService = Service<NativeBackend>;
}
#endif
