// c++ -std=c++17 -O2 -Wall -Wextra -Werror -pedantic -pthread -Itools/field_mesh_bridge_cpu_test/stubs -Isource tools/test_planet_patch_cohort.cpp -o /tmp/planet_patch_cohort && /tmp/planet_patch_cohort
#include "rendering/field/planetpatchcohort.h"
#include "rendering/field/fieldmeshbridge.h"
#include "rendering/field/planetrelief.h"

#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <set>
#include <vector>

namespace F = UnifiedField;
namespace P = F::PlanetField;
namespace C = F::PlanetPatchCohort;
namespace S = F::PlanetPatchStream;
namespace Frame = F::PlanetFrame;

static unsigned checks, bakes, matchedFaces, matchedVertices;
static std::size_t maxTriangles, maxBytes;
static constexpr P::Planet earth{6371000.0, PlanetRelief::MaxHeightMetres, 23u, 0u};
static constexpr P::Lattice world{1.0};
static constexpr C::Settings settings{};

static void Check(bool ok, int line, const char* condition)
{
    ++checks;
    if (!ok)
    {
        std::fprintf(stderr, "planet_patch_cohort failure at %d: %s\n", line, condition);
        std::exit(EXIT_FAILURE);
    }
}
#define CHECK(...) Check((__VA_ARGS__), __LINE__, #__VA_ARGS__)

static bool Same(P::Index3 a, P::Index3 b)
{
    return a.x == b.x && a.y == b.y && a.z == b.z;
}

static Frame::Position Local(F::Vec3 local, P::Index3 base = {})
{
    const auto q = [](double m) { return static_cast<std::int64_t>(std::floor(m + 0.5)); };
    const P::Index3 k{q(local.x), q(local.y), q(local.z)};
    return {{base.x + k.x, base.y + k.y, base.z + k.z},
            {local.x - k.x, local.y - k.y, local.z - k.z}};
}

static F::Vec3 AtHeight(F::Vec3 direction, double h)
{
    const auto length = std::hypot(direction.x, direction.y, direction.z);
    const auto r = earth.radius + h;
    return {r * (direction.x / length), r * (direction.y / length), r * (direction.z / length)};
}

static C::Selection Select(F::Vec3 eye, std::optional<C::Key> previous = {},
                           P::Index3 base = {}, F::PlanetLod::Perspective lens = {})
{
    C::Selection result;
    CHECK(C::Select(earth, world, Local(eye, base), Local({}, base), lens, settings,
                    previous, result) == C::Status::Ok);
    return result;
}

static P::Elevation Height(F::Vec3 p, std::uint32_t seed)
{
    return {PlanetRelief::EarthLike(p, seed), 0u};
}

template<class Vec>
static double Axis(Vec v, unsigned axis)
{
    return axis == 0 ? v.x : axis == 1 ? v.y : v.z;
}

using Seam = std::set<std::array<double, 6>>;
static Seam PlaneSeam(const F::PlanetPatch::Result& patch, unsigned axis, double interface)
{
    Seam vertices;
    for (const auto& v : patch.mesh.vertices)
    {
        if (Axis(v.position, axis) == interface)
            vertices.insert({patch.origin.x + v.position.x, patch.origin.y + v.position.y,
                             patch.origin.z + v.position.z, v.normal.x, v.normal.y, v.normal.z});
    }
    return vertices;
}

static void Inspect(const S::Request& request, const C::Selection& selected, const S::Batch& batch)
{
    ++bakes;
    CHECK(batch.patches.size() == 8 && request.chunks.size() == 8);
    const double width = std::ldexp(request.patch.finestSpacing * request.patch.cellsPerAxis,
                                    static_cast<int>(request.patch.lod));
    const auto centre = selected.key.centre;
    const F::Vec3 anchor{width*centre.x, width*centre.y, width*centre.z};
    const auto p = selected.referenceSurface;
    CHECK(std::abs(p.x - anchor.x) + earth.maxDisplacement < width);
    CHECK(std::abs(p.y - anchor.y) + earth.maxDisplacement < width);
    CHECK(std::abs(p.z - anchor.z) + earth.maxDisplacement < width);
    FieldSurface::Mesh combined;
    for (std::size_t n = 0; n < 8; ++n)
    {
        const auto& patch = batch.patches[n];
        CHECK(Same(patch.chunk, request.chunks[n]));
        const auto& res = patch.result;
        const auto base = static_cast<std::uint32_t>(combined.vertices.size());
        for (const auto& v : res.mesh.vertices)
        {
            const FieldSurface::Vec3 p{res.origin.x - anchor.x + v.position.x,
                            res.origin.y - anchor.y + v.position.y,
                            res.origin.z - anchor.z + v.position.z};
            CHECK(std::abs(p.x) <= width && std::abs(p.y) <= width && std::abs(p.z) <= width);
            combined.vertices.push_back({p, v.normal});
        }
        for (const auto idx : res.mesh.indices)
        {
            CHECK(idx < res.mesh.vertices.size());
            combined.indices.push_back(base + idx);
        }
    }
    // Requests are a 2×2×2 block; bits reflect the X/Y/Z chunk offset. Match
    // shared faces, including empty faces (not all faces cut the shell).
    unsigned touched = 0;
    for (unsigned axis = 0; axis < 3; ++axis)
    {
        for (unsigned i = 0; i < 8; ++i)
        {
            if (i & (1u << axis))
                continue;
            const auto& lo = batch.patches[i].result;
            const auto& hi = batch.patches[i | (1u << axis)].result;
            CHECK(Axis(hi.origin, axis) - Axis(lo.origin, axis) == width);
            const auto a = PlaneSeam(lo, axis, width), b = PlaneSeam(hi, axis, 0.0);
            CHECK(a == b);
            if (!a.empty())
            {
                ++matchedFaces;
                matchedVertices += static_cast<unsigned>(a.size());
                ++touched;
            }
        }
    }
    CHECK(touched > 0 && !combined.indices.empty());
    std::vector<Vertex> triangles;
    CHECK(FieldMeshBridge::Expand(combined, triangles));
    if (triangles.size() * sizeof(Vertex) > maxBytes)
        maxBytes = triangles.size() * sizeof(Vertex);
    if (combined.indices.size() / 3 > maxTriangles)
        maxTriangles = combined.indices.size() / 3;
    CHECK(maxBytes <= FieldMeshBridge::TriangleListByteBudget);
}

static S::Request Request(C::Key key)
{
    S::Request request;
    CHECK(C::MakeRequest(earth, settings, key, request) == C::Status::Ok);
    CHECK(request.patch.lod == key.lod && request.planet.radius == earth.radius &&
          request.planet.seed == earth.seed);
    return request;
}

int main()
{
    constexpr F::Vec3 axes[] = {{1,0,0},{-1,0,0},{0,1,0},{0,-1,0},{0,0,1},{0,0,-1},{1,1,1},{-1,2,-3}};
    constexpr P::Index3 translated{(std::int64_t{1} << 51) - 1111, -(std::int64_t{1} << 50), std::int64_t{1} << 51};
    const auto near0 = Select(AtHeight(axes[0], 0.03125));
    CHECK(near0.key.lod == 0 && near0.altitude == 0.03125);
    const auto nearOffset = Select(AtHeight(axes[0], 0.03125), {}, translated);
    CHECK(nearOffset.key == near0.key && nearOffset.altitude == 0.03125);
    const auto far0 = Select(AtHeight(axes[0], 1500000.0), near0.key, translated);
    CHECK(far0.key.lod == settings.coarseLod && far0.altitude == 1500000.0);
    CHECK(near0.key.centre.x > 0 && near0.key.centre.y == 0 && near0.key.centre.z == 0);
    CHECK(Select(AtHeight(axes[4], -10000), far0.key).key.lod == 0);

    // The SSE Schmitt dead band holds the previous level in either direction.
    const F::PlanetLod::Perspective lens{};
    const double tieDistance = settings.coarseErrorMetres * lens.viewportHeightPixels /
        (2.0 * std::tan(lens.verticalFovRadians / 2.0) * settings.error.targetPixels);
    const auto middle = AtHeight(axes[0], earth.maxDisplacement + tieDistance);
    CHECK(Select(middle, far0.key).key.lod == settings.coarseLod);
    CHECK(Select(middle, near0.key).key.lod == 0);
    CHECK(Select(AtHeight(axes[0], earth.maxDisplacement + 0.5 * tieDistance), far0.key).key.lod == 0);
    CHECK(Select(AtHeight(axes[0], earth.maxDisplacement + 2.0 * tieDistance), near0.key).key.lod == settings.coarseLod);

    const double width = settings.cellsPerAxis * settings.finestSpacing;
    const auto across = [&](double y, std::optional<C::Key> previous)
    {
        const double py = y * width;
        return Select(AtHeight({std::sqrt(earth.radius*earth.radius - py*py), py, 3.0}, 123.0), previous);
    };
    CHECK(across(0.53, near0.key).key.centre.y == 0);
    CHECK(across(0.57, near0.key).key.centre.y == 1);
    CHECK(across(-0.53, near0.key).key.centre.y == 0);
    CHECK(across(-0.57, near0.key).key.centre.y == -1);
    const auto neighbour = across(0.57, near0.key);
    CHECK(across(0.46, neighbour.key).key.centre.y == 1);
    CHECK(across(0.43, neighbour.key).key.centre.y == 0);

    S::Coordinator stream;
    const auto owner = stream.OpenOwner();
    S::Revision revision = 0;
    std::vector<S::Patch> initialPatches;
    unsigned overlap = 0, renderableOverlap = 0;
    const auto run = [&](const C::Selection& view)
    {
        const auto request = Request(view.key);
        const std::optional<S::Token> previous = stream.Displayed() ? std::optional<S::Token>(*stream.Displayed()) : std::nullopt;
        CHECK(stream.Submit(owner, ++revision, request) == S::SubmitStatus::Queued);
        auto work = stream.TakeWork();
        CHECK(work && S::Token{owner, revision} == work->Id());
        auto baked = S::Bake(std::move(*work), Height);
        CHECK(baked.Result());
        Inspect(request, view, *baked.Result());
        if (view.key == near0.key && initialPatches.empty())
            initialPatches = baked.Result()->patches;
        if (view.key == neighbour.key)
        {
            for (const auto& old : initialPatches)
            {
                for (const auto& fresh : baked.Result()->patches)
                {
                    if (!Same(old.chunk, fresh.chunk))
                        continue;
                    ++overlap;
                    CHECK(old.status == fresh.status);
                    const auto& a = old.result.mesh;
                    const auto& b = fresh.result.mesh;
                    CHECK(a.indices == b.indices && a.vertices.size() == b.vertices.size());
                    for (std::size_t i = 0; i < a.vertices.size(); ++i)
                    {
                        const auto& p = a.vertices[i];
                        const auto& q = b.vertices[i];
                        CHECK(p.position.x == q.position.x && p.position.y == q.position.y && p.position.z == q.position.z);
                        CHECK(p.normal.x == q.normal.x && p.normal.y == q.normal.y && p.normal.z == q.normal.z);
                    }
                    if (!a.indices.empty())
                        ++renderableOverlap;
                }
            }
        }
        CHECK(stream.Finish(std::move(baked)) == S::FinishStatus::Ready);
        CHECK(previous ? (stream.Displayed() && *stream.Displayed() == *previous) : !stream.Displayed());
        CHECK(stream.Commit({owner, revision}));
    };
    for (const auto dir : axes)
    {
        const auto eye = AtHeight(dir, 1000.0);
        const auto near = Select(eye);
        const auto offset = Select(eye, {}, translated);
        CHECK(Same(near.key.centre, offset.key.centre) && near.key.lod == offset.key.lod);
        CHECK(near.altitude == offset.altitude && near.projectedPixels == offset.projectedPixels);
        CHECK(near.referenceSurface.x == offset.referenceSurface.x && near.referenceSurface.y == offset.referenceSurface.y &&
              near.referenceSurface.z == offset.referenceSurface.z);
        run(near);
    }
    run(far0);
    run(Select(AtHeight(axes[7], 2500000), near0.key, translated));
    run(neighbour);
    CHECK(overlap == 4 && renderableOverlap > 0);

    auto valid = Request(near0.key);
    auto bad = valid;
    bad.patch.maxSamples = (bad.patch.cellsPerAxis + 1) * (bad.patch.cellsPerAxis + 1) * (bad.patch.cellsPerAxis + 1);
    const auto displayed = *stream.Displayed();
    CHECK(stream.Submit(owner, ++revision, Request(far0.key)) == S::SubmitStatus::Queued);
    auto stale = stream.TakeWork();
    CHECK(stale && stream.Submit(owner, ++revision, bad) == S::SubmitStatus::Queued);
    CHECK(stream.Finish(S::Bake(std::move(*stale), Height)) == S::FinishStatus::Stale);
    CHECK(!stream.Ready() && *stream.Displayed() == displayed);
    auto latest = stream.TakeWork();
    CHECK(latest.has_value());
    auto outOfBudget = S::Bake(std::move(*latest), Height);
    CHECK(outOfBudget.Error() == F::PlanetPatch::Status::LimitExceeded);
    CHECK(stream.Finish(std::move(outOfBudget)) == S::FinishStatus::Failed && *stream.Displayed() == displayed);

    C::Selection retained = near0;
    CHECK(C::Select(earth, world, Local({}), Local({}), lens, settings, {}, retained) == C::Status::InvalidView);
    auto brokenLens = lens;
    brokenLens.viewportHeightPixels = 0;
    CHECK(C::Select(earth, world, Local(AtHeight(axes[0], 1)), Local({}), brokenLens,
                    settings, {}, retained) == C::Status::InvalidView);
    auto broken = settings;
    broken.finestSpacing = 3;
    CHECK(C::MakeRequest(earth, broken, near0.key, valid) == C::Status::InvalidSettings);
    broken = settings;
    broken.finestSpacing = 1024; // No room for the full declared relief envelope in the locked window.
    CHECK(C::MakeRequest(earth, broken, near0.key, valid) == C::Status::InvalidSettings);
    auto invalidKey = near0.key;
    invalidKey.centre.x = (std::numeric_limits<std::int64_t>::min)();
    CHECK(C::MakeRequest(earth, settings, invalidKey, valid) == C::Status::OutOfRange);
    CHECK(C::Select(earth, world, Local(AtHeight(axes[0], 1)), Local({}), lens,
                    settings, invalidKey, retained) == C::Status::OutOfRange);
    CHECK(Same(retained.key.centre, near0.key.centre) && retained.altitude == near0.altitude);
    CHECK(valid.chunks.size() == 8 && valid.patch.lod == near0.key.lod);
    std::printf("Planet patch cohort: %u checks, %u real bakes, %u shared faces/%u exact position+normal pairs, max %zu triangles / %zu expanded bytes.\n",
                checks, bakes, matchedFaces, matchedVertices, maxTriangles, maxBytes);
}
