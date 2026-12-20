#pragma once

#include "fieldmeshbakeservice.h"
#include "fieldrecipe.h"

#include <chrono>
#include <future>
#include <limits>
#include <memory>

namespace UnifiedField::FieldMeshEditorBake
{
    enum class Outcome { Pending, GpuReady, CpuReady, Empty, Failed };

    // Render-thread only. Disabled unless explicitly enabled at startup.
    [[nodiscard]] bool Enabled() noexcept;
    [[nodiscard]] bool Queue(const FieldRecipes::Recipe& recipe,std::uint64_t& revision) noexcept;
    // A terminal successful Read consumes the result. Pending/Failed never
    // alter out, and the host never replaces a scene entity itself.
    [[nodiscard]] Outcome Read(std::uint64_t revision,FieldSurface::Mesh& out) noexcept;
    void Cancel(std::uint64_t revision) noexcept;

    // Invoke on the existing shared-heap direct list before editor drawing.
    void RecordBeforeEditorDraw() noexcept;
    // Immediately after ExecuteCommandLists, before Present can fail.
    void OnFrameExecuted() noexcept;
    // Only after the actual successful SignalFrame of that frame.
    void OnFrameSubmitted(std::uint64_t actualFence) noexcept;
    // Renderer teardown only, not a scene switch.
    void ShutdownAfterGraphicsDrain(bool gpuDrained) noexcept;

    namespace Detail
    {
        namespace Bake = FieldMeshBake;
        namespace Async = FieldMeshGpuAsync;

        // Same renderer event bridge in production and headless contract
        // tests. Driver owns cache/command list/fence access, not GPU jobs.
        template<class Service,class Driver>
        class Host
        {
        public:
            Host(Service& service,Driver& driver) noexcept : m_Service(service),m_Driver(driver) {}
            Host(const Host&)=delete;
            Host& operator=(const Host&)=delete;

            [[nodiscard]] bool Queue(const FieldRecipes::Recipe& recipe,std::uint64_t& revision) noexcept
            {
                if (m_Stopped || m_Quarantined || m_Revision>=Max-1 || !FieldRecipes::Validate(recipe) ||
                    recipe.Resolution>static_cast<int>(Bake::MaxAxisCells))
                {
                    Cancel(m_Current);
                    return false;
                }
                try
                {
                    const FieldRecipes::Evaluator eval(recipe);
                    auto sample=std::make_shared<const Bake::Evaluator>([eval](FieldSurface::Vec3 p) {
                        const auto s=eval.LocalSample({p.x,p.y,p.z});
                        return s.IsValid()?s.value:std::numeric_limits<double>::quiet_NaN();
                    });
                    const auto next=m_Revision+1;
                    const auto result=m_Service.Queue({next,eval.LocalGrid(),std::move(sample),m_Driver.Limits(),Bake::MaxTriangles});
                    if (result!=Async::RequestResult::Accepted)
                    {
                        // Non-stale invalid requests consume the service revision.
                        if (result==Async::RequestResult::InvalidRequest)
                        {
                            m_Revision=next;
                            m_Current=next;
                        }
                        Cancel(m_Current);
                        return false;
                    }
                    m_Recipe=recipe;
                    m_Current=m_Revision=revision=next;
                    m_Failed=0;
                    return true;
                }
                catch (...)
                {
                    Cancel(m_Current);
                    return false;
                }
            }

            [[nodiscard]] Outcome Read(std::uint64_t revision,FieldSurface::Mesh& out) noexcept
            {
                if (m_Stopped || m_Quarantined || !revision || revision!=m_Current || revision==m_Failed ||
                    revision==m_Consumed)
                    return Outcome::Failed;
                const auto step=m_Service.Next();
                if (step.action==Async::Action::ReportFailure && step.token.revision==revision)
                {
                    Fail(revision);
                    return Outcome::Failed;
                }
                if (step.token.revision!=revision ||
                    (step.action!=Async::Action::PublishMesh && step.action!=Async::Action::PublishEmpty))
                    return Outcome::Pending;
                FieldSurface::Mesh ready;
                auto outcome=Outcome::Failed;
                try
                {
                    const auto status=m_Service.Publish(revision,[&](const Bake::Result& result) {
                        if (result.revision!=revision)
                            return false;
                        if (result.empty)
                        {
                            outcome=Outcome::Empty;
                            return true;
                        }
                        ready=result.mesh;
                        // Match FieldRecipes::Build precisely: rotate positions
                        // and normals, then scale positions in recipe units.
                        if (m_Recipe.Scale!=1.0 || m_Recipe.YawDegrees!=0.0)
                        {
                            const FieldRecipes::Evaluator eval(m_Recipe);
                            for (auto& vertex:ready.vertices)
                            {
                                const auto p=eval.Rotate(vertex.position);
                                vertex.position={p.x*m_Recipe.Scale,p.y*m_Recipe.Scale,p.z*m_Recipe.Scale};
                                vertex.normal=eval.Rotate(vertex.normal);
                            }
                        }
                        outcome=result.via==Bake::Source::Gpu?Outcome::GpuReady:Outcome::CpuReady;
                        return true;
                    });
                    if (status==Async::PublishResult::Published)
                    {
                        m_Consumed=revision;
                        out=std::move(ready);
                        return outcome;
                    }
                }
                catch (...) {}
                Fail(revision);
                return Outcome::Failed;
            }

            void Cancel(std::uint64_t revision) noexcept
            {
                if (revision && m_Current==revision)
                {
                    (void)m_Service.Cancel(revision);
                    m_Current=0;
                }
            }

            void RecordBeforeEditorDraw() noexcept
            {
                if (m_Stopped)
                    return;
                // A new recording began without the preceding one reaching
                // its exact execute-and-signal callbacks. Never let this
                // frame's reusable command-list object stand in for it.
                if (m_Stamp.listSerial)
                    Quarantine();
                try
                {
                    (void)m_Service.Completed(m_Driver.Completed(),m_Driver.Healthy());
                    ReapWorker();
                    const auto step=m_Service.Next();
                    if (step.action==Async::Action::ReportFailure && step.token.revision==m_Current)
                    {
                        Fail(m_Current);
                        return;
                    }
                    if (!m_Current || m_Quarantined || m_Current==m_Failed || m_Current==m_Consumed)
                        return;
                    if (!m_Worker.valid())
                    {
                        auto task=m_Service.TakeCpuWork();
                        if (task)
                        {
                            m_WorkerToken=task->Id();
                            try
                            {
                                m_Worker=std::async(std::launch::async,[task=std::move(*task)]() mutable {
                                    return std::make_unique<typename Service::Completion>(std::move(task).Run());
                                });
                            }
                            catch (...)
                            {
                                (void)m_Service.FailCpu(m_WorkerToken);
                                m_WorkerToken={};
                            }
                            return;
                        }
                    }

                    if (step.action!=Async::Action::RecordClassify && step.action!=Async::Action::RecordEmit &&
                        step.action!=Async::Action::RecordCompact)
                        return;
                    const auto pending=m_Driver.Pending();
                    if (!pending || pending==Max || m_ListSerial>=Max-1)
                    {
                        m_Failed=m_Current;
                        (void)m_Service.Cancel(m_Current);
                        return;
                    }
                    m_Driver.EnsureCache();
                    const Async::Submission stamp{++m_ListSerial,pending};
                    if (m_Service.Record(m_Driver.List(),m_Driver.Cache(),stamp))
                    {
                        m_Stamp=stamp;
                        m_Executed=false;
                    }
                }
                catch (...)
                {
                    m_Failed=m_Current;
                    (void)m_Service.Cancel(m_Current);
                }
            }

            void OnFrameExecuted() noexcept
            {
                if (m_Stamp.listSerial && !m_Quarantined && !m_Executed)
                {
                    if (m_Driver.Pending()==m_Stamp.fence && m_Service.Executed(m_Stamp))
                        m_Executed=true;
                    else
                        Quarantine();
                }
            }

            void OnFrameSubmitted(std::uint64_t fence) noexcept
            {
                if (!m_Stamp.listSerial || m_Quarantined || !m_Executed)
                    return;
                if (m_Service.Submitted({m_Stamp.listSerial,fence}))
                {
                    m_Stamp={};
                    m_Executed=false;
                }
                else
                    Quarantine();
            }

            // The owner keeps this bounded instance alive on a failed drain.
            // A std::future may join an immutable CPU worker when the host is
            // destroyed at normal shutdown; it is never joined in a frame.
            [[nodiscard]] bool ShutdownAfterGraphicsDrain(bool gpuDrained) noexcept
            {
                m_Stopped=true;
                m_Current=0;
                m_Service.Shutdown();
                try
                {
                    const bool healthy=m_Driver.Healthy();
                    (void)m_Service.Completed(m_Driver.Completed(),healthy);
                    if (gpuDrained)
                        return m_Service.RetireAfterConfirmedDrain();
                    const auto wait=m_Service.Next().wait;
                    return wait!=Async::Wait::ActualSubmit && wait!=Async::Wait::Fence && wait!=Async::Wait::Recording;
                }
                catch (...) { return false; }
            }

        private:
            static constexpr auto Max=(std::numeric_limits<std::uint64_t>::max)();

            void Quarantine() noexcept
            {
                m_Quarantined=true;
                m_Failed=m_Current;
                // Marks the job stale but does NOT retire recorded/executed
                // storage. The exact old frame can no longer be signaled here.
                (void)m_Service.Cancel(m_Current);
            }
            void Fail(std::uint64_t revision) noexcept
            {
                m_Failed=revision;
                if (!m_Service.AcknowledgeFailure(revision))
                    (void)m_Service.Cancel(revision);
            }
            void ReapWorker()
            {
                if (!m_Worker.valid() || m_Worker.wait_for(std::chrono::seconds(0))!=std::future_status::ready)
                    return;
                try { (void)m_Service.CompleteCpu(std::move(*m_Worker.get())); }
                catch (...) { (void)m_Service.FailCpu(m_WorkerToken); }
                m_WorkerToken={};
            }

            Service& m_Service;
            Driver& m_Driver;
            FieldRecipes::Recipe m_Recipe;
            // MSVC's future assigns its result. Completion intentionally forbids overwriting a job.
            std::future<std::unique_ptr<typename Service::Completion>> m_Worker;
            Async::Token m_WorkerToken{};
            Async::Submission m_Stamp{};
            std::uint64_t m_Revision=0,m_Current=0,m_Consumed=0,m_Failed=0,m_ListSerial=0;
            bool m_Executed=false,m_Quarantined=false,m_Stopped=false;
        };
    }
}
