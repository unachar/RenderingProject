#pragma once

#include "fieldmeshbudget.h"

#include <atomic>
#include <cstdint>
#include <limits>
#include <optional>
#include <utility>

namespace UnifiedField::FieldMeshGpuAsync
{
    enum class Stage { Sample, Classify, Emit, Compact, Decode, Fallback };
    enum class Action
    {
        None, StartSamples, RecordClassify, ReadCandidates, RecordEmit, ReadEmitted, RecordCompact,
        VerifyCompact, Decode, CpuFallback, PublishMesh, PublishEmpty, ReportFailure, Retire
    };
    enum class RequestResult { Accepted, InvalidRequest, Stale, ShutDown };
    enum class CpuResult { GpuReady, CpuFallback, Mesh, Empty, Failed };
    enum class RecordResult { Recorded, Unavailable, InvalidInput };
    enum class ProofResult { Verified, Empty, Rejected };
    enum class PublishResult { Published, Failed, Rejected };
    enum class Wait { None, Worker, Recording, ActualSubmit, Fence };

    struct Token
    {
        std::uint64_t owner = 0, revision = 0;
        Stage stage = Stage::Sample;
    };

    inline bool operator==(Token a, Token b) noexcept
    {
        return a.owner == b.owner && a.revision == b.revision && a.stage == b.stage;
    }

    struct Submission
    {
        std::uint64_t listSerial = 0, fence = 0;
    };

    inline bool operator==(Submission a, Submission b) noexcept
    {
        return a.listSerial == b.listSerial && a.fence == b.fence;
    }

    struct Notice
    {
        Action action = Action::None;
        Token token{};
        Wait wait = Wait::None;
        Submission expectedSubmit{};
        std::uint64_t submittedFence = 0, completedFence = 0;
        std::uint32_t maxCandidates = 0, reserved = 0, packed = 0;
    };

    struct Publication
    {
        std::uint64_t revision = 0;
        bool empty = false;
    };

    // Render-thread orchestration only. No source data, worker objects,
    // allocations, native resource leases, list or queue are owned here.
    // Only the caller's storage owners retire resources. A blocked stage keeps
    // the same token until its exact worker/list/fence finishes. Queued edits
    // are bounded to the latest request, and never replace last publication.
    class Coordinator
    {
    public:
        Coordinator() noexcept : m_Owner(AcquireOwner()) {}
        Coordinator(const Coordinator&) = delete;
        Coordinator& operator=(const Coordinator&) = delete;

        [[nodiscard]] std::uint64_t NextRevision() const noexcept
        {
            return m_Owner && !m_Shutdown && m_HighestRevision < Max ? m_HighestRevision + 1 : 0;
        }

        [[nodiscard]] RequestResult Request(std::uint64_t revision, std::uint32_t maxCandidates) noexcept
        {
            if (m_Shutdown)
                return RequestResult::ShutDown;
            if (!m_Owner || !revision || revision <= m_HighestRevision)
                return RequestResult::Stale;
            const bool valid = maxCandidates <= FieldMeshBudget::MaxCells * FieldMeshBudget::MaxTrianglesPerCell;
            m_HighestRevision = m_Requested = revision;
            m_Queued = RequestData{revision, maxCandidates, valid};
            Revoke();
            StartPending();
            return valid ? RequestResult::Accepted : RequestResult::InvalidRequest;
        }

        [[nodiscard]] bool Cancel(std::uint64_t revision) noexcept
        {
            if (!revision || m_Requested != revision)
                return false;
            m_Requested = 0;
            m_Queued.reset();
            Revoke();
            return true;
        }

        void Shutdown() noexcept
        {
            m_Shutdown = true;
            m_Requested = 0;
            m_Queued.reset();
            Revoke();
        }

        [[nodiscard]] bool Drained() const noexcept { return !HasWork() && !m_Queued; }

        // Call only after old storage and all queue work are proven retired,
        // when installing a new timeline after recovery. Do not reuse revisions.
        [[nodiscard]] bool ResetTimeline() noexcept
        {
            if (!Drained() || m_Shutdown)
                return false;
            m_LastRecordedSerial = m_LastActualFence = 0;
            return true;
        }

        [[nodiscard]] Publication Displayed() const noexcept { return m_Displayed; }

        [[nodiscard]] Notice Next() const noexcept
        {
            if (!HasWork())
                return {};
            const auto& run = m_Run;
            Notice n{Action::None, run.token, Wait::None, run.stamp, run.submittedFence, run.completedFence,
                     run.maxCandidates, run.reserved, run.packed};
            switch (run.state)
            {
            case State::Ready:
                switch (run.token.stage)
                {
                case Stage::Sample: n.action = Action::StartSamples; break;
                case Stage::Classify: n.action = Action::RecordClassify; break;
                case Stage::Emit: n.action = Action::RecordEmit; break;
                case Stage::Compact: n.action = Action::RecordCompact; break;
                case Stage::Decode: n.action = Action::Decode; break;
                case Stage::Fallback: n.action = Action::CpuFallback; break;
                }
                break;
            case State::Worker: n.wait = Wait::Worker; break;
            case State::Recording: n.wait = Wait::Recording; break;
            case State::Recorded: n.wait = Wait::ActualSubmit; break;
            case State::Submitted: n.wait = Wait::Fence; break;
            case State::Proof:
                switch (run.token.stage)
                {
                case Stage::Classify: n.action = Action::ReadCandidates; break;
                case Stage::Emit: n.action = Action::ReadEmitted; break;
                case Stage::Compact: n.action = Action::VerifyCompact; break;
                default: break;
                }
                break;
            case State::Mesh: n.action = Action::PublishMesh; break;
            case State::Empty: n.action = Action::PublishEmpty; break;
            case State::Failed: n.action = Action::ReportFailure; break;
            case State::Retire: n.action = Action::Retire; break;
            }
            return n;
        }

        [[nodiscard]] bool BeginCpu(Token token) noexcept
        {
            if (!At(token, State::Ready) || !Current() || IsGpu(token.stage))
                return false;
            m_Run.state = State::Worker;
            return true;
        }

        // Report after the worker has actually returned, or after synchronous
        // launch failure. Decode::Mesh means that the packed geometry decoder
        // succeeded, not simply that Compact's GPU counters passed.
        [[nodiscard]] bool EndCpu(Token token, CpuResult result) noexcept
        {
            if (!At(token, State::Worker))
                return false;
            if (!Current())
                return Drop();
            switch (result)
            {
            case CpuResult::GpuReady:
                if (token.stage != Stage::Sample)
                    return false;
                MoveTo(Stage::Classify);
                break;
            case CpuResult::CpuFallback:
                if (token.stage == Stage::Fallback)
                    return false;
                MoveTo(Stage::Fallback);
                break;
            case CpuResult::Mesh:
                if (token.stage == Stage::Sample)
                    return false;
                m_Run.state = State::Mesh;
                break;
            case CpuResult::Empty:
                // Compact already certified a positive exact count. An empty
                // decoder result is a failed GPU result, never a deletion.
                if (token.stage == Stage::Decode)
                    MoveTo(Stage::Fallback);
                else
                    m_Run.state = State::Empty;
                break;
            case CpuResult::Failed:
                if (token.stage == Stage::Decode)
                    MoveTo(Stage::Fallback);
                else
                    m_Run.state = State::Failed;
                break;
            default: return false;
            }
            return true;
        }

        // Reserve a stamp for the one real direct list about to be recorded.
        // The serial is unique for each recording instance (not a reusable
        // command-list pointer); both values must match the actual signal.
        [[nodiscard]] bool BeginRecord(Token token, Submission expected) noexcept
        {
            if (!At(token, State::Ready) || !Current() || !IsGpu(token.stage) ||
                !expected.listSerial || expected.listSerial <= m_LastRecordedSerial ||
                !expected.fence || expected.fence == Max || expected.fence <= m_LastActualFence)
                return false;
            m_LastRecordedSerial = expected.listSerial;
            m_Run.stamp = expected;
            m_Run.state = State::Recording;
            return true;
        }

        // Non-Recorded outcomes are legal only if the native recorder touched
        // no commands. Cancel cannot release anything during the record call.
        [[nodiscard]] bool EndRecord(Token token, RecordResult result) noexcept
        {
            if (!At(token, State::Recording))
                return false;
            switch (result)
            {
            case RecordResult::Recorded:
                m_Run.state = State::Recorded;
                return true;
            case RecordResult::Unavailable: return FallbackOrDrop();
            case RecordResult::InvalidInput:
                if (!Current())
                    return Drop();
                m_Run.state = State::Failed;
                return true;
            }
            return false;
        }

        // Call from successful actual SignalFrame for this exact list, not
        // pending-fence prediction, a different list or queue-drain signal.
        [[nodiscard]] bool MarkSubmitted(Token token, Submission actual) noexcept
        {
            if (!At(token, State::Recorded) || !(m_Run.stamp == actual))
                return false;
            m_LastActualFence = m_Run.submittedFence = actual.fence;
            m_Run.state = State::Submitted;
            return true;
        }

        // Healthy direct queue completion only. A max sentinel needs
        // independent device removal confirmation, never normal retirement.
        [[nodiscard]] bool ObserveFence(Token token, std::uint64_t completed, bool healthy) noexcept
        {
            if (!healthy || !At(token, State::Submitted) || completed == Max || completed < m_Run.submittedFence)
                return false;
            m_Run.completedFence = completed;
            if (!Current())
                return Drop();
            m_Run.state = State::Proof;
            return true;
        }

        // Call only once the GPU storage owner returned the exact validated
        // stage result after readback. For Classify this is Owner::Poll, for
        // Emit it is CheckEmitted, and for Compact it is CheckReadback.
        [[nodiscard]] bool EndProof(Token token, ProofResult result, std::uint32_t count) noexcept
        {
            if (!At(token, State::Proof))
                return false;
            if (!Current())
                return Drop();
            if (result == ProofResult::Rejected)
                return FallbackOrDrop();
            if (result == ProofResult::Empty)
            {
                if (count || token.stage == Stage::Compact)
                    return FallbackOrDrop();
                m_Run.state = State::Empty;
                return true;
            }
            if (result != ProofResult::Verified)
                return false;
            if (!count)
                return FallbackOrDrop();
            switch (token.stage)
            {
            case Stage::Classify:
                if (count > m_Run.maxCandidates)
                    return FallbackOrDrop();
                m_Run.reserved = count;
                MoveTo(Stage::Emit);
                return true;
            case Stage::Emit:
                if (count > m_Run.reserved)
                    return FallbackOrDrop();
                m_Run.packed = count;
                MoveTo(Stage::Compact);
                return true;
            case Stage::Compact:
                if (count != m_Run.packed)
                    return FallbackOrDrop();
                MoveTo(Stage::Decode);
                return true;
            default: return false;
            }
        }

        // Only after irrevocable abandonment/reset of the exact UNSUBMITTED
        // list, or separately confirmed removal of the device for this stage.
        // The host must also notify its native owner before scheduling fallback.
        [[nodiscard]] bool AbandonNeverSubmitted(Token token, Submission abandoned) noexcept
        {
            return At(token, State::Recorded) && m_Run.stamp == abandoned && FallbackOrDrop();
        }

        [[nodiscard]] bool ConfirmDeviceLost(Token token) noexcept
        {
            return (At(token, State::Recorded) || At(token, State::Submitted) || At(token, State::Proof)) &&
                   FallbackOrDrop();
        }

        // The host publishes only in the current synchronous render-thread
        // action, then records success here. Do not retain a Publish action
        // across callbacks that can change revisions or change the scene.
        // The callback receives whether the replacement is empty. It must
        // transact the renderer/scene replacement synchronously, leave the
        // previous output untouched on false, and not reenter this coordinator.
        template<class Publisher>
        [[nodiscard]] PublishResult Publish(Token token, Publisher&& publish)
        {
            if (!Current() || (!At(token, State::Mesh) && !At(token, State::Empty)))
                return PublishResult::Rejected;
            if (!std::forward<Publisher>(publish)(m_Run.state == State::Empty))
            {
                return RejectPublication(token) ? PublishResult::Failed : PublishResult::Rejected;
            }
            return CommitPublication(token) ? PublishResult::Published : PublishResult::Rejected;
        }

        [[nodiscard]] bool CommitPublication(Token token) noexcept
        {
            if (!Current() || (!At(token, State::Mesh) && !At(token, State::Empty)))
                return false;
            m_Displayed = {token.revision, m_Run.state == State::Empty};
            return Drop();
        }

        [[nodiscard]] bool RejectPublication(Token token) noexcept
        {
            if (!Current() || (!At(token, State::Mesh) && !At(token, State::Empty)))
                return false;
            m_Run.state = State::Failed;
            return true;
        }

        [[nodiscard]] bool AcknowledgeFailure(Token token) noexcept
        {
            return At(token, State::Failed) && Drop();
        }

        // Acknowledge only after disposing/retiring all private host state:
        // for example Poll/Cancel on the native owner at the completed fence.
        [[nodiscard]] bool Retired(Token token) noexcept
        {
            if (!At(token, State::Retire))
                return false;
            m_Run = {};
            StartPending();
            return true;
        }

    private:
        static constexpr auto Max = (std::numeric_limits<std::uint64_t>::max)();
        enum class State
        {
            Ready, Worker, Recording, Recorded, Submitted, Proof, Mesh, Empty, Failed, Retire
        };
        struct RequestData
        {
            std::uint64_t revision;
            std::uint32_t maxCandidates;
            bool valid;
        };
        struct Work
        {
            Token token{};
            State state = State::Ready;
            std::uint32_t maxCandidates = 0, reserved = 0, packed = 0;
            Submission stamp{};
            std::uint64_t submittedFence = 0, completedFence = 0;
        };

        static std::uint64_t AcquireOwner() noexcept
        {
            static std::atomic<std::uint64_t> next{0};
            auto previous = next.load(std::memory_order_relaxed);
            do
            {
                if (previous == Max)
                    return 0;
            } while (!next.compare_exchange_weak(previous, previous + 1, std::memory_order_relaxed));
            return previous + 1;
        }

        static bool IsGpu(Stage s) noexcept
        {
            return s == Stage::Classify || s == Stage::Emit || s == Stage::Compact;
        }

        void Revoke() noexcept
        {
            if (!HasWork())
                return;
            const auto state = m_Run.state;
            if (state != State::Worker && state != State::Recording &&
                state != State::Recorded && state != State::Submitted)
                m_Run.state = State::Retire;
        }

        void StartPending() noexcept
        {
            if (HasWork() || !m_Queued)
                return;
            const auto q = *m_Queued;
            m_Queued.reset();
            m_Run = {{m_Owner, q.revision, Stage::Sample}, q.valid ? State::Ready : State::Failed, q.maxCandidates};
        }

        bool HasWork() const noexcept { return m_Run.token.revision != 0; }

        bool At(Token token, State state) const noexcept
        {
            return HasWork() && m_Run.token == token && m_Run.state == state;
        }

        bool Current() const noexcept
        {
            return HasWork() && !m_Shutdown && m_Run.token.revision == m_Requested;
        }

        void MoveTo(Stage stage) noexcept
        {
            m_Run.token.stage = stage;
            m_Run.state = State::Ready;
            m_Run.stamp = {};
            m_Run.submittedFence = 0;
            m_Run.completedFence = 0;
        }

        bool Drop() noexcept
        {
            m_Run.state = State::Retire;
            return true;
        }

        bool FallbackOrDrop() noexcept
        {
            if (!Current())
                return Drop();
            MoveTo(Stage::Fallback);
            return true;
        }

        const std::uint64_t m_Owner;
        std::uint64_t m_HighestRevision = 0, m_Requested = 0, m_LastRecordedSerial = 0, m_LastActualFence = 0;
        bool m_Shutdown = false;
        std::optional<RequestData> m_Queued;
        Work m_Run{};
        Publication m_Displayed{};
    };
}
