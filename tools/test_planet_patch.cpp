#include "rendering/field/planetpatch.h"
#include "rendering/field/planetrelief.h"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <set>

namespace F = UnifiedField;
namespace P = F::PlanetField;
namespace T = F::PlanetPatch;
static unsigned checks = 0;
static void Check(bool condition, int line)
{
    ++checks;
    if (!condition)
    {
        std::fprintf(stderr, "planet_patch: failure at line %d\n", line);
        std::exit(EXIT_FAILURE);
    }
}
#define CHECK(condition) Check((condition), __LINE__)

using Seam = std::set<std::array<double, 6>>;
static Seam Boundary(const T::Result& patch, bool yAxis, double edge, bool toLocalFloat = false)
{
    Seam seam;
    for (const auto& vertex : patch.mesh.vertices)
    {
        const auto& p = vertex.position;
        if ((yAxis ? p.y : p.z) == edge)
        {
            const auto& n = vertex.normal;
            const auto local = [toLocalFloat](double q)
            {
                return toLocalFloat ? static_cast<double>(static_cast<float>(q)) : q;
            };
            seam.insert({local(p.x) + patch.origin.x, local(p.y) + patch.origin.y, local(p.z) + patch.origin.z,
                         local(n.x), local(n.y), local(n.z)});
        }
    }
    return seam;
}
int main()
{
    constexpr double earthRadius = 6371000.0;
    const P::Planet earth{earthRadius, PlanetRelief::MaxHeightMetres, 412, 0};
    unsigned calls = 0;
    const auto terrain = [&](F::Vec3 direction, std::uint32_t seed) -> P::Elevation
    {
        ++calls;
        const double h = PlanetRelief::EarthLike(direction, seed);
        return {h, h < 0.0 ? 10u : 11u};
    };
    // Exercise two neighbor orientations, with negative/positive tile coordinates
    // and two LODs independently. Same-LOD only; no transition-mesh claim.
    for (const bool yAxis : {true, false})
    {
        T::Request a{{388, yAxis ? -1 : 0, yAxis ? 0 : -1}, 32, yAxis ? 0u : 1u,
                     yAxis ? 512.0 : 256.0, {yAxis ? 14 : 28, 0, 0}};
        T::Request b = a;
        b.chunk = {388, 0, 0};
        T::Result ra{}, rb{};
        CHECK(T::Build(earth, a, terrain, ra) == T::Status::Ok);
        CHECK(T::Build(earth, b, terrain, rb) == T::Status::Ok);
        CHECK(!ra.mesh.indices.empty() && !rb.mesh.indices.empty());
        CHECK(ra.origin.x == rb.origin.x && (yAxis ? ra.origin.y : ra.origin.z) == -16384.0);
        const auto sa = Boundary(ra, yAxis, 16384.0);
        const auto sb = Boundary(rb, yAxis, 0.0);
        CHECK(sa.size() > 64 && sa == sb);
        // Verify coincident positions survive converting only local displacements
        // to float, before any camera-relative renderer placement is attempted.
        CHECK(Boundary(ra, yAxis, 16384.0, true) == Boundary(rb, yAxis, 0.0, true));
        for (const auto& p : sa)
        {
            CHECK(p[yAxis ? 1 : 2] == 0.0);
            CHECK(std::hypot(p[3], p[4], p[5]) > 0.999);
        }
        std::printf("planet_patch: %c seam %zu vertices, %zu/%zu triangles\n",
                    yAxis ? 'Y' : 'Z', sa.size(), ra.mesh.indices.size()/3, rb.mesh.indices.size()/3);
    }
    CHECK(calls > 0);
    const P::Planet small{10.0, 0.0, 42, 0};
    const auto flat = [&](F::Vec3, std::uint32_t) -> P::Elevation
    {
        ++calls;
        return {};
    };
    calls = 0;
    T::Result result;
    result.mesh.vertices.push_back({});
    result.mesh.indices.push_back(99);
    T::Request request{{2, 2, 0}, 4, 0, 1, {}, 0};
    CHECK(T::Build(small, request, flat, result) == T::Status::CulledOutside);
    CHECK(calls == 0 && result.origin.x == 8.0 && result.origin.y == 8.0 && result.mesh.indices.empty());
    request.chunk = {-1, 0, 0};
    CHECK(T::Build(small, request, flat, result) == T::Status::CulledInside);
    CHECK(calls == 0 && result.origin.x == -4.0 && result.mesh.indices.empty());
    request.chunk = {2, 0, 0};
    request.phase = {2, 0, 0}; // AABB touches the sphere at x=10, y=z=0.
    request.maxSamples = 1000;
    CHECK(T::Build(small, request, flat, result) == T::Status::Ok);
    CHECK(calls > 0 && result.mesh.indices.empty());

    const P::Planet innerTangent{13.0, 0.0, 42, 0};
    calls = 0;
    // Largest radius is exactly sqrt(3*3 + 4*4 + 12*12) == 13.
    const T::Request touching{{2, 3, 11}, 1, 0, 1, {}, 1000};
    CHECK(T::Build(innerTangent, touching, flat, result) == T::Status::Ok && calls > 0);
    // The center is inside, but a far corner is outside, so do not prune.
    const T::Request centerInside{{1, 1, 0}, 4, 0, 1, {}, 1000};
    CHECK(T::Build(small, centerInside, flat, result) == T::Status::Ok && !result.mesh.indices.empty());

    request.phase = {};
    calls = 0;
    request.maxSamples = 1000;
    CHECK(T::Build(small, request, flat, result) == T::Status::Ok);
    CHECK(!result.mesh.indices.empty() && result.origin.x == 8.0);
    const auto oldIndices = result.mesh.indices;
    const auto oldVertices = result.mesh.vertices.size();
    const auto preserved = [&]()
    {
        return result.origin.x == 8.0 && result.origin.y == 0.0 &&
               result.mesh.indices == oldIndices && result.mesh.vertices.size() == oldVertices;
    };
    calls = 0;
    request.maxSamples = 124;
    CHECK(T::Build(small, request, flat, result) == T::Status::LimitExceeded && calls == 0 && preserved());
    request.maxSamples = 125;
    CHECK(T::Build(small, request, flat, result) == T::Status::LimitExceeded && calls == 125 && preserved());
    request.maxSamples = T::MaxSamples + 1;
    CHECK(T::Build(small, request, flat, result) == T::Status::LimitExceeded && calls == 125 && preserved());
    request.maxSamples = 1000;
    CHECK(T::Build(small, request, flat, result, {63, 1024, 1024}) == T::Status::LimitExceeded && preserved());
    CHECK(T::Build(small, request, flat, result, {64, 1, 1024}) == T::Status::LimitExceeded && preserved());
    CHECK(T::Build(small, request, flat, result, {64, 1024, 1}) == T::Status::LimitExceeded && preserved());

    CHECK(T::Build(small, request, [](F::Vec3, std::uint32_t)
    {
        return P::Elevation{0.25, 0}; // Above this planet's declared max displacement.
    }, result) == T::Status::InvalidSample && preserved());
    CHECK((T::Build(P::Planet{0, 0, 0, 0}, request, flat, result) == T::Status::InvalidRequest && preserved()));
    const auto invalid = [&](const T::Request& r)
    {
        return T::Build(small, r, flat, result) == T::Status::InvalidRequest && preserved();
    };
    request.cellsPerAxis = 3;
    CHECK(invalid(request));
    request.cellsPerAxis = 128;
    CHECK(invalid(request));
    request.cellsPerAxis = 4;
    request.finestSpacing = 0.1;
    CHECK(invalid(request));
    request.finestSpacing = 1.0;
    request.lod = 51;
    CHECK(invalid(request));
    request.lod = 0;
    const auto maxI = (std::numeric_limits<std::int64_t>::max)();
    request.phase = {maxI, 0, 0};
    CHECK(invalid(request));
    request.phase = {};
    request.chunk = {maxI, 0, 0};
    CHECK(invalid(request));
    request.chunk = {};
    request.finestSpacing = T::MinCellSizeMetres / 2;
    CHECK(invalid(request));
    request.finestSpacing = std::numeric_limits<double>::quiet_NaN();
    CHECK(invalid(request));
    request.finestSpacing = T::MaxCellSizeMetres;
    request.lod = 1;
    CHECK(invalid(request));
    request.lod = 0;
    request.finestSpacing = 1.0;
    request.phase = {T::MaxFinestIndex - request.cellsPerAxis + 1, 0, 0};
    CHECK(invalid(request));
    --request.phase.x;
    calls = 0;
    CHECK(T::Build(small, request, flat, result) == T::Status::CulledOutside && calls == 0);

    std::printf("planet_patch: %u checks passed\n", checks);
}
