#pragma once

#include "planetpatch.h"
#include "planetadaptivefocus.h"
#include "planetmultifaceearth.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <new>
#include <optional>
#include <utility>
#include <vector>

namespace UnifiedField::PlanetPatchStream
{
    using Owner = std::uint64_t;
    using Revision = std::uint64_t;

    struct Token
    {
        Owner owner = 0;
        Revision revision = 0;
        friend bool operator==(Token a, Token b) noexcept
        {
            return a.owner == b.owner && a.revision == b.revision;
        }
        friend bool operator!=(Token a, Token b) noexcept
        {
            return !(a == b);
        }
    };

    inline constexpr std::size_t MaxPatches = 8;
    inline constexpr std::uint32_t MaxBatchCells = 2u * 64u * 64u * 64u;
    inline constexpr std::uint32_t MaxBatchVertices = 65536u;
    inline constexpr std::uint32_t MaxBatchTriangles = 131072u;

    // An alternative value-only snapshot for the same worker, token and cohort.
    struct AsteroidRequest
    {
        PlanetAdaptiveFocus::Key focus;
        PlanetAdaptiveFocus::Limits limits;
    };

    struct GlobeKey
    {
        Vec3 direction;
        unsigned levels;
        friend bool operator==(GlobeKey a, GlobeKey b) noexcept
        {
            return a.levels == b.levels && a.direction.x == b.direction.x &&
                   a.direction.y == b.direction.y && a.direction.z == b.direction.z;
        }
        friend bool operator!=(GlobeKey a, GlobeKey b) noexcept { return !(a == b); }
    };

    // Project the local cell width at the terrain under the camera. Keep the
    // focus in continuous sphere coordinates so face edges need no special case.
    inline std::optional<GlobeKey> SelectGlobe(Vec3 eye, double fov, double rows, double nearClip,
                                               const GlobeKey* previous) noexcept
    {
        namespace Geo = PlanetPreviewGeometry;
        constexpr auto centre = Geo::CentreScene();
        eye.y -= centre.y;
        const double distance = std::hypot(eye.x, eye.y, eye.z);
        if (!(distance > 0 && std::isfinite(distance) && fov > 0 && fov < 3.141593 &&
              rows > 0 && nearClip > 0))
            return {};
        const Vec3 d{eye.x / distance, eye.y / distance, eye.z / distance};
        constexpr auto earth = Geo::EarthSurfaceWindow;
        const double height = distance * Geo::MetresPerSceneUnit - earth.radius -
                              PlanetRelief::EarthLike(d, earth.seed);
        const double range = (std::max)(height, nearClip * Geo::MetresPerSceneUnit);
        constexpr unsigned cells = PlanetMultiFaceEarth::Request{}.coarseCells;
        const double pixels = earth.radius * rows / (cells * range * std::tan(fov * 0.5));
        unsigned level = previous ? previous->levels : 0;
        while (level < PlanetMultiFaceCut::MaxLevels && pixels > 96.0 * (1u << level))
            ++level;
        while (level && pixels < 36.0 * (1u << level))
            --level;
        if (previous && previous->levels == level)
        {
            const auto old = previous->direction;
            const double drift = std::hypot(d.x - old.x, d.y - old.y, d.z - old.z);
            if (!level || drift < 1.0 / (cells << level))
                return *previous;
        }
        return GlobeKey{d, level};
    }

    struct Request
    {
        PlanetField::Planet planet;
        PlanetPatch::Request patch; // Copy for each key; its 'chunk' is replaced from 'chunks'.
        std::vector<PlanetField::Index3> chunks;
        std::optional<AsteroidRequest> asteroid;
        std::optional<GlobeKey> globe{};
    };

    struct Patch
    {
        PlanetField::Index3 chunk;
        PlanetPatch::Status status;
        PlanetPatch::Result result;
    };

    struct Batch
    {
        Token token;
        std::vector<Patch> patches; // Includes empty patches so a previous mesh can be retired.
        std::optional<PlanetAdaptiveFocus::Result> asteroid;
        std::optional<FieldSurface::Mesh> globe{};
    };

    enum class SubmitStatus { Queued, Stale, InvalidRequest };
    enum class FinishStatus { Ready, Failed, Stale, Unexpected };

    class Coordinator;
    class Work;

    class Completion
    {
        friend class Work;
        friend class Coordinator;

        explicit Completion(Token token) : m_Batch{token, {}, {}}
        {}

        Batch m_Batch;
        PlanetPatch::Status m_Error = PlanetPatch::Status::InvalidRequest;

    public:
        Completion(Completion&& other) noexcept
            : m_Batch(std::move(other.m_Batch)), m_Error(other.m_Error)
        {
            other.m_Batch.token = {};
        }

        [[nodiscard]] PlanetPatch::Status Error() const noexcept
        {
            return m_Error;
        }

        [[nodiscard]] Token Id() const noexcept
        {
            return m_Batch.token;
        }

        [[nodiscard]] const Batch* Result() const noexcept
        {
            return Id().owner && m_Error == PlanetPatch::Status::Ok ? &m_Batch : nullptr;
        }
    };

    // Value-only snapshot; move this to the actual worker queue. The worker
    // does not hold or call back into the main-thread Coordinator.
    class Work
    {
        friend class Coordinator;

        Work(Token token, Request request) : m_Token(token), m_Request(std::move(request))
        {}

        Token m_Token;
        Request m_Request;

    public:
        Work(Work&& other) noexcept
            : m_Token(std::exchange(other.m_Token, {})), m_Request(std::move(other.m_Request))
        {}

        [[nodiscard]] Token Id() const noexcept
        {
            return m_Token;
        }

        template<class HeightSampler>
        [[nodiscard]] Completion Run(HeightSampler&& sampler) &&
        {
            using Status = PlanetPatch::Status;
            Completion result(std::exchange(m_Token, {}));
            if (!result.m_Batch.token.owner)
                return result;

            // The corner bound comes from MaxBatchCells + MaxPatches and
            // normal samples consume at most 6 * MaxBatchVertices more.
            std::uint32_t verticesLeft = MaxBatchVertices;
            std::uint32_t trianglesLeft = MaxBatchTriangles;
            try
            {
                if (m_Request.globe)
                {
                    PlanetMultiFaceEarth::Request request;
                    request.direction = m_Request.globe->direction;
                    request.levels = m_Request.globe->levels;
                    PlanetMultiFaceEarth::Result closed;
                    const auto status = PlanetMultiFaceEarth::Build(closed, request);
                    if (status == PlanetMultiFaceEarth::Status::Ok)
                    {
                        result.m_Batch.globe.emplace(std::move(closed.mesh));
                        result.m_Error = Status::Ok;
                    }
                    else
                        result.m_Error = status == PlanetMultiFaceEarth::Status::LimitExceeded
                            ? Status::LimitExceeded : Status::InvalidSample;
                    return result;
                }
                if (m_Request.asteroid)
                {
                    PlanetAdaptiveFocus::Result closed;
                    const auto& draft = *m_Request.asteroid;
                    const auto status = PlanetAdaptiveFocus::Bake(draft.focus, closed, draft.limits);
                    if (status == PlanetAdaptiveFocus::Status::Ok)
                    {
                        result.m_Batch.asteroid.emplace(std::move(closed));
                        result.m_Error = Status::Ok;
                    }
                    else if (status == PlanetAdaptiveFocus::Status::LimitExceeded)
                        result.m_Error = Status::LimitExceeded;
                    else if (status == PlanetAdaptiveFocus::Status::InvalidFocus)
                        result.m_Error = Status::InvalidRequest;
                    else
                        result.m_Error = Status::InvalidSample;
                    return result;
                }
                result.m_Batch.patches.reserve(m_Request.chunks.size());
                auto patch = m_Request.patch;
                for (const auto& key : m_Request.chunks)
                {
                    patch.chunk = key;
                    Patch output{key, Status::InvalidRequest, {}};
                    output.status = PlanetPatch::Build(m_Request.planet, patch, sampler, output.result,
                        {FieldSurface::Limits{}.maxCells, verticesLeft, trianglesLeft});
                    switch (output.status)
                    {
                    case Status::Ok:
                    case Status::CulledOutside:
                    case Status::CulledInside:
                        break;
                    default:
                        result.m_Batch.patches.clear();
                        result.m_Error = output.status;
                        return result;
                    }
                    verticesLeft -= static_cast<std::uint32_t>(output.result.mesh.vertices.size());
                    trianglesLeft -= static_cast<std::uint32_t>(output.result.mesh.indices.size() / 3);
                    result.m_Batch.patches.push_back(std::move(output));
                }
                result.m_Error = Status::Ok;
            }
            catch (const std::bad_alloc&)
            {
                result.m_Batch.patches.clear();
                result.m_Error = Status::LimitExceeded;
            }
            catch (...)
            {
                // A throwing injected height sampler cannot strand the worker slot.
                result.m_Batch.patches.clear();
                result.m_Error = Status::InvalidSample;
            }
            return result;
        }
    };

    template<class HeightSampler>
    [[nodiscard]] Completion Bake(Work work, HeightSampler&& sampler)
    {
        return std::move(work).Run(std::forward<HeightSampler>(sampler));
    }

    // Single owner thread. Only Work/Bake run on a worker. Keep the old GPU
    // generation visible while preparing Ready() on the owner thread. Commit
    // records only the identity after the consumer has published its complete
    // replacement; Discard leaves the last successful identity unchanged.
    // Ready()/Displayed() pointers must not be retained across owner mutation.
    class Coordinator
    {
    public:
        Coordinator() = default;
        Coordinator(const Coordinator&) = delete;
        Coordinator& operator=(const Coordinator&) = delete;

        [[nodiscard]] Owner OpenOwner() noexcept
        {
            // Cross-instance worker delivery must not be accepted by a new
            // Coordinator that happens to request the same revision number.
            static std::atomic<Owner> issued{0};
            Owner previous = issued.load(std::memory_order_relaxed);
            do
            {
                if (previous == (std::numeric_limits<Owner>::max)())
                    return 0;
            } while (!issued.compare_exchange_weak(previous, previous + 1, std::memory_order_relaxed));
            Invalidate();
            m_Owner = previous + 1;
            return m_Owner;
        }

        [[nodiscard]] bool Cancel(Owner owner) noexcept
        {
            if (!owner || owner != m_Owner)
                return false;
            Invalidate();
            return true;
        }

        [[nodiscard]] SubmitStatus Submit(Owner owner, Revision revision, const Request& request)
        {
            if (!owner || owner != m_Owner || revision <= m_Revision)
                return SubmitStatus::Stale;

            // Even an unusable newer edit must prevent an obsolete in-flight
            // batch from appearing in the scene after that edit.
            m_Revision = revision;
            m_Queued.reset();
            m_Ready.reset();
            if (!ValidBatch(request))
                return SubmitStatus::InvalidRequest;

            m_Queued.emplace(Queued{{owner, revision}, request});
            return SubmitStatus::Queued;
        }

        [[nodiscard]] std::optional<Work> TakeWork()
        {
            if (m_Running || !m_Queued)
                return std::nullopt;
            Work work(m_Queued->token, std::move(m_Queued->request));
            m_Running = work.Id();
            m_Queued.reset();
            return std::optional<Work>(std::move(work));
        }

        [[nodiscard]] FinishStatus Finish(Completion completion)
        {
            const auto token = completion.m_Batch.token;
            if (!m_Running || token != *m_Running)
                return FinishStatus::Unexpected;
            m_Running.reset();
            if (token != Token{m_Owner, m_Revision})
                return FinishStatus::Stale;
            if (completion.m_Error != PlanetPatch::Status::Ok)
                return FinishStatus::Failed;
            m_Ready.emplace(std::move(completion.m_Batch));
            return FinishStatus::Ready;
        }

        // For a launch failure or a future that has definitively ended
        // without a Completion. Never declare an executing worker finished.
        [[nodiscard]] FinishStatus Fail(Token token)
        {
            return Finish(Completion(token));
        }

        [[nodiscard]] const Batch* Ready() const noexcept
        {
            return m_Ready ? &*m_Ready : nullptr;
        }

        [[nodiscard]] const Token* Displayed() const noexcept
        {
            return m_Displayed ? &*m_Displayed : nullptr;
        }

        [[nodiscard]] bool Commit(Token token) noexcept
        {
            if (!m_Ready || m_Ready->token != token)
                return false;
            m_Displayed = token;
            m_Ready.reset(); // Do not retain CPU meshes alongside the rendered mesh.
            return true;
        }

        [[nodiscard]] bool Discard(Token token) noexcept
        {
            if (!m_Ready || m_Ready->token != token)
                return false;
            m_Ready.reset();
            return true;
        }

    private:
        struct Queued
        {
            Token token;
            Request request;
        };

        void Invalidate() noexcept
        {
            m_Owner = 0;
            m_Revision = 0;
            m_Queued.reset();
            m_Ready.reset();
            // Keep m_Running until that exact worker reports completion.
        }

        static bool ValidBatch(const Request& request) noexcept
        {
            if (request.globe)
                return !request.asteroid && request.chunks.empty() &&
                       request.globe->levels <= PlanetMultiFaceCut::MaxLevels;
            if (request.asteroid)
                return request.chunks.empty() && PlanetAdaptiveFocus::Detail::Valid(request.asteroid->focus);
            const auto count = request.chunks.size();
            const auto cells = request.patch.cellsPerAxis;
            if (count > MaxPatches || !cells || cells > PlanetPatch::MaxCellsPerAxis || (cells & (cells - 1u)) ||
                count * (cells * cells * cells) > MaxBatchCells)
                return false;
            for (std::size_t n = 0; n < count; ++n)
            {
                const auto& a = request.chunks[n];
                for (std::size_t k = 0; k < n; ++k)
                {
                    const auto& b = request.chunks[k];
                    if (a.x == b.x && a.y == b.y && a.z == b.z)
                        return false;
                }
            }
            return true;
        }

        Owner m_Owner = 0;
        Revision m_Revision = 0;
        std::optional<Queued> m_Queued;
        std::optional<Token> m_Running;
        std::optional<Batch> m_Ready;
        std::optional<Token> m_Displayed;
    };
}
