#pragma once

#include "planetnestedearth.h"
#include "planetpatchpublish.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <limits>
#include <optional>
#include <type_traits>
#include <utility>

// Portable transaction for ONE direct queue and a whole immutable nested-Earth cohort.
// One latest queued request, one running CPU job, one prepared CPU result, two resource
// slots (active + candidate OR retiring). Not an engine upload, morph or LOD continuity
// certificate. The host must use the returned draw ticket for every use of a lease,
// keep the owner alive until drained and report ONLY actual submissions/observed fences.
// Do not use this owner on multiple queues or reuse it after device replacement.
namespace UnifiedField::PlanetClosedEarthPublish
{
    namespace Earth = PlanetNestedEarth;
    inline constexpr std::size_t MaxResourceBytes = 16u * 1024u * 1024u;
    inline constexpr auto NoFence = (std::numeric_limits<std::uint64_t>::max)();
    struct Token
    {
        std::uint64_t owner{}, revision{};
        friend bool operator==(const Token&, const Token&) = default;
    };
    struct Stamp
    {
        std::uint64_t listSerial{}, fence{};
        friend bool operator==(const Stamp&, const Stamp&) = default;
    };
    struct Ticket
    {
        Token batch;
        Stamp stamp;
        friend bool operator==(const Ticket&, const Ticket&) = default;
    };

    namespace Detail
    {
        inline std::uint64_t NextOwner() noexcept
        {
            static std::atomic<std::uint64_t> issued{};
            auto n = issued.load(std::memory_order_relaxed);
            do { if (n == NoFence) return 0; }
            while (!issued.compare_exchange_weak(n, n + 1, std::memory_order_relaxed));
            return n + 1;
        }
    }

    template<class Lease> class Owner;
    class Work;
    class Completion
    {
        friend class Work;
        template<class> friend class Owner;
        Token m_Id;
        Earth::Status m_Status = Earth::Status::InvalidInput;
        Earth::Result m_Result;
        explicit Completion(Token id) : m_Id(id) {}
    public:
        Completion(Completion&& other) noexcept
            : m_Id(std::exchange(other.m_Id, {})), m_Status(other.m_Status), m_Result(std::move(other.m_Result)) {}
        [[nodiscard]] Token Id() const noexcept { return m_Id; }
        [[nodiscard]] Earth::Status Status() const noexcept { return m_Status; }
    };
    class Work
    {
        template<class> friend class Owner;
        Token m_Id;
        Earth::Request m_Request;
        Work(Token id, const Earth::Request& q) : m_Id(id), m_Request(q) {}
    public:
        Work(Work&& other) noexcept : m_Id(std::exchange(other.m_Id, {})), m_Request(other.m_Request) {}
        [[nodiscard]] Token Id() const noexcept { return m_Id; }
        // Worker-thread, by value. No reference to a coordinator or graphics resource.
        [[nodiscard]] Completion Run() &&
        {
            Completion c(std::exchange(m_Id, {}));
            if (c.m_Id.owner) c.m_Status = Earth::Build(c.m_Result, m_Request);
            return c;
        }
    };

    // Lease is move-only, owns the complete geometry AND its upload resources,
    // releases them on destruction, and reports their combined actual allocated
    // bytes through a stable, noexcept Bytes(). A factory must respect the budget BEFORE allocation,
    // return empty on failure, record NO commands, and never re-enter this owner.
    template<class Lease> class Owner
    {
        static_assert(std::is_nothrow_move_constructible_v<Lease> && std::is_nothrow_destructible_v<Lease>);
        static_assert(noexcept(std::declval<const Lease&>().Bytes()));
        enum class State { Free, Upload, Active, Retiring };
        struct Slot
        {
            State state = State::Free;
            Token id{};
            std::optional<Lease> lease;
            std::uint64_t lastUse{};
            bool valid = false;
        };
        struct Recording { int slot; Ticket ticket; };
        static constexpr int None = -1;
        const std::uint64_t m_Owner = Detail::NextOwner();
        Token m_Latest{}, m_Running{};
        std::uint64_t m_LastSerial{}, m_LastSignal{}, m_Completed{};
        bool m_Stopped = false;
        int m_Active = None;
        std::optional<Earth::Request> m_Queued;
        std::optional<Completion> m_Ready;
        std::optional<Recording> m_Recording;
        std::array<Slot,2> m_Slots;

        [[nodiscard]] bool Valid(Stamp s) const noexcept
        {
            return !m_Stopped && !m_Recording && s.listSerial > m_LastSerial && s.fence != NoFence &&
                   s.fence > (std::max)(m_Completed, m_LastSignal);
        }
        void Clear(int i) noexcept
        {
            m_Slots[i].lease.reset();
            m_Slots[i].state = State::Free;
            m_Slots[i].id = {};
            m_Slots[i].lastUse = 0;
            m_Slots[i].valid = false;
            if (i == m_Active) m_Active = None;
        }
    public:
        struct Record { Ticket ticket; const Lease* lease; };
        Owner() = default;
        Owner(const Owner&) = delete;
        Owner& operator=(const Owner&) = delete;
        ~Owner()
        {
            if (m_Recording) std::terminate();
            for (const auto& slot : m_Slots)
                if (slot.lastUse > m_Completed) std::terminate();
        }
        [[nodiscard]] Token Visible() const noexcept { return m_Active == None ? Token{} : m_Slots[m_Active].id; }
        [[nodiscard]] std::size_t Bytes() const noexcept
        {
            std::size_t total = 0;
            for (const auto& s : m_Slots) if (s.lease) total += s.lease->Bytes();
            return total;
        }
        // Debounce unchanged camera keys at the call site; even an invalid new edit
        // supersedes stale work and must not erase the currently visible mesh.
        [[nodiscard]] Token Request(const Earth::Request& q) noexcept
        {
            if (m_Stopped || !m_Owner || m_Latest.revision == NoFence) return {};
            m_Latest = {m_Owner, m_Latest.revision + 1};
            m_Ready.reset();
            m_Queued = q;
            return m_Latest;
        }
        [[nodiscard]] std::optional<Work> TakeWork()
        {
            if (m_Running.owner || !m_Queued) return std::nullopt;
            Work w(m_Latest,*m_Queued);
            m_Running = w.Id();
            m_Queued.reset();
            return std::optional<Work>(std::move(w));
        }
        [[nodiscard]] bool Finish(Completion&& c)
        {
            if (!c.Id().owner || c.Id() != m_Running) return false;
            m_Running = {};
            Completion done(std::move(c)); // A returned stale mesh must not linger in the worker's result.
            if (m_Stopped || done.Id() != m_Latest || done.Status() != Earth::Status::Ok) return false;
            // Completion is constructible only by Work::Run(), never from caller-
            // supplied indices. Build has checked the entire cohort and all limits.
            m_Ready.emplace(std::move(done));
            return true;
        }
        // Only after launch failure, or after that exact worker actually stopped.
        [[nodiscard]] bool WorkerStopped(Token t) noexcept
        {
            if (!t.owner || t != m_Running) return false;
            m_Running = {};
            return true;
        }
        template<class Factory>
        [[nodiscard]] std::optional<Record> BeginUpload(Stamp stamp, Factory&& factory)
        {
            if (!Valid(stamp) || !m_Ready) return std::nullopt;
            for (const auto& slot : m_Slots)
                if (slot.state == State::Upload) return std::nullopt;
            const int i = m_Slots[0].state == State::Free ? 0 : 1;
            Slot& slot = m_Slots[i];
            if (slot.state != State::Free) return std::nullopt;
            const std::size_t remaining = MaxResourceBytes - Bytes();
            if (!remaining) return std::nullopt;
            // m_Ready survives failure. No command recording is legal until
            // both the handle and exact list reservation have been returned.
            auto lease = factory(std::as_const(m_Ready->m_Result), remaining);
            if (!lease || !lease->Bytes() || lease->Bytes() > remaining) return std::nullopt;
            slot.lease.emplace(std::move(*lease));
            slot.id = m_Ready->Id();
            slot.valid = true;
            slot.state = State::Upload;
            m_Ready.reset();
            return Begin(i,stamp);
        }
        [[nodiscard]] std::optional<Record> BeginDraw(Stamp stamp) noexcept
        {
            if (!Valid(stamp) || m_Active == None) return std::nullopt;
            return Begin(m_Active,stamp);
        }
        // Signal must have succeeded for this exact recording instance on the
        // one healthy queue. If a partial upload was submitted, drain it but
        // never publish it. A mere scheduled or predicted fence is NOT a signal.
        [[nodiscard]] bool Submitted(Ticket t, bool complete = true) noexcept
        {
            if (!m_Recording || m_Recording->ticket != t) return false;
            auto& slot = m_Slots[m_Recording->slot];
            if (slot.state == State::Upload) slot.valid = complete;
            m_LastSignal = slot.lastUse = t.stamp.fence;
            m_Recording.reset();
            return true;
        }
        // Only for verified irrevocable discard/reset of this exact never-
        // submitted command list. Cannot free resources already submitted.
        [[nodiscard]] bool DiscardNeverSubmitted(Ticket t) noexcept
        {
            if (!m_Recording || m_Recording->ticket != t) return false;
            const int i = m_Recording->slot;
            m_Recording.reset();
            if (m_Slots[i].state == State::Upload) Clear(i);
            return true;
        }
        [[nodiscard]] bool Observe(std::uint64_t completed, bool healthy) noexcept
        {
            // An apparent completion of a reserved but not yet acknowledged
            // signal is not proof of our upload. After Submitted, poll again.
            if (!healthy || completed == NoFence || completed < m_Completed ||
                (m_Recording && completed >= m_Recording->ticket.stamp.fence)) return false;
            m_Completed = completed;
            for(int i=0;i<2;++i)
            {
                auto& s = m_Slots[i];
                if (!s.lease || (m_Recording && m_Recording->slot == i) || s.lastUse > completed) continue;
                if (m_Stopped || s.state == State::Retiring ||
                    (s.state == State::Upload && (!s.valid || s.id != m_Latest))) Clear(i);
            }
            if (m_Recording || m_Stopped) return true;
            for(int i=0;i<2;++i)
            {
                auto& s=m_Slots[i];
                if (s.state != State::Upload || s.lastUse > completed || !s.lastUse) continue;
                // Reuse the same whole-cohort transaction as the ECS patch
                // renderer; both leases already reside in bounded storage.
                (void)PlanetPatchPublish::Replace(m_Active, [&]{return s.id==m_Latest;},
                    [](int){return true;},[&]{return std::optional<int>(i);},
                    [&]{s.state=State::Active; return true;},[&](int old){
                        if (old==None) return;
                        m_Slots[old].state=State::Retiring;
                        if(m_Slots[old].lastUse<=completed) Clear(old);
                    },[&](int staged){Clear(staged);});
                break;
            }
            return true;
        }
        // Disallow new draws/requests, then drain real workers and queue fences.
        void Stop() noexcept { m_Stopped = true; m_Ready.reset(); m_Queued.reset(); }
        [[nodiscard]] bool Drained() const noexcept
        { return !m_Running.owner && !m_Ready && !m_Queued && !m_Recording && !m_Slots[0].lease && !m_Slots[1].lease; }

        // Terminal operation. Only call after independently verified loss of
        // this device, never just on transient failure, cancellation or a fence sentinel.
        void ConfirmDeviceLost() noexcept
        {
            Stop();m_Recording.reset();Clear(0);Clear(1);
        }
    private:
        [[nodiscard]] Record Begin(int i, Stamp stamp) noexcept
        {
            m_LastSerial=stamp.listSerial;
            Ticket t{m_Slots[i].id,stamp};
            m_Recording.emplace(Recording{i,t});
            return {t,&*m_Slots[i].lease};
        }
    };
}
