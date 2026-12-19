#include "../source/rendering/field/planetpatcherosion.h"
#include "../source/rendering/field/planetpatch.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <map>
#include <utility>

namespace
{
    namespace P = UnifiedField::PlanetPatch;
    namespace E = UnifiedField::PlanetPatchErosion;
    using UnifiedField::PlanetField::Elevation;
    using UnifiedField::Vec3;
    using Status = E::Status;
    constexpr E::Chart chart{6371000.0, 256.0, 23u, 19u};
    constexpr PlanetErosion::Settings settings{7, 0.002, 0.18, PlanetErosion::Boundary::Halo};
    unsigned checks = 0;

    void Check(bool condition, int line)
    {
        ++checks;
        if (!condition)
        {
            std::fprintf(stderr, "planet_patch_erosion: check at line %d failed\n", line);
            std::exit(1);
        }
    }
#define CHECK(condition) Check((condition), __LINE__)

    Vec3 At(double u, double v)
    {
        return {1.0, (chart.spacingMetres / chart.referenceRadiusMetres) * u,
                (chart.spacingMetres / chart.referenceRadiusMetres) * v};
    }

    double Lookup(const E::Cache& cache, Vec3 d)
    {
        Elevation sample;
        CHECK(cache.Lookup(d, chart.seed, sample) == Status::Ok);
        CHECK(sample.material == chart.material);
        CHECK(std::isfinite(sample.height) && std::abs(sample.height) <= E::MaxDisplacementMetres);
        return sample.height;
    }

    void ContinuousOverlap()
    {
        E::Cache a, b, raw;
        CHECK(a.Build(chart, {-74, -40, 83, 79}, settings) == Status::Ok);
        CHECK(b.Build(chart, {-7, -37, 81, 76}, settings) == Status::Ok);
        auto noErosion = settings;
        noErosion.iterations = 0;
        CHECK(raw.Build(chart, {-74, -40, 83, 79}, noErosion) == Status::Ok);
        unsigned changed = 0;
        for (int u = -6; u < 8; ++u)
        {
            for (int v = -36; v < 36; ++v)
            {
                const Vec3 d = At(u + 0.31, v + 0.45);
                const double h = Lookup(a, d);
                CHECK(h == Lookup(b, d));
                changed += h != Lookup(raw, d);
                const double h0 = Lookup(a, At(u, v));
                const double h1 = Lookup(a, At(u + 1, v));
                const double h2 = Lookup(a, At(u, v + 1));
                const double h3 = Lookup(a, At(u + 1, v + 1));
                CHECK(h >= (std::min)({h0,h1,h2,h3}) && h <= (std::max)({h0,h1,h2,h3}));
            }
        }
        CHECK(changed > 500);

        // With this non-dyadic chart, forming 27*scale and dividing it
        // back by scale rounds *beyond* key 27. Exact chart edges still match.
        CHECK(a.Build(chart, {-62, -8, 90, 17}, settings) == Status::Ok);
        CHECK(b.Build(chart, {27, -8, 10, 17}, settings) == Status::Ok);
        CHECK(Lookup(a, At(27, 3.25)) == Lookup(b, At(27, 3.25)));
        const Vec3 leftEdge = At(-62, 0.0);
        CHECK(std::isfinite(Lookup(a, leftEdge)));
        const Vec3 rightEdge = At(27, 0.0);
        Elevation outside;
        CHECK(a.Lookup({1.0, std::nextafter(rightEdge.y, 1.0), 0.0}, chart.seed, outside)
              == Status::OutOfCoverage);
        CHECK(a.Lookup({1.0, std::nextafter(leftEdge.y, -1.0), 0.0}, chart.seed, outside)
              == Status::OutOfCoverage);

        // Exact dyadic chart step checks agreement where one tile's last
        // corner uses interpolation parameter 1 and the other starts at 0.
        constexpr E::Chart dyadic{65536.0, 16.0, chart.seed, chart.material};
        CHECK(a.Build(dyadic, {-8, -8, 9, 17}, settings) == Status::Ok);
        CHECK(b.Build(dyadic, {0, -8, 9, 17}, settings) == Status::Ok);
        for (int k = -30; k <= 30; ++k)
        {
            const Vec3 d{1.0, 0.0, k * (1.0 / 16384.0)};
            CHECK(Lookup(a, d) == Lookup(b, d));
        }
        const Vec3 scaled{0x1p1000, 0.0, 0x1p986};
        CHECK(Lookup(a, scaled) == Lookup(a, {1.0, 0.0, 0x1p-14}));

        Elevation h{55.0, 66u};
        CHECK(a.Lookup(At(0.0, 0.0), chart.seed ^ 1u, h) == Status::SeedMismatch);
        CHECK(a.Lookup({0, 0, 0}, chart.seed, h) == Status::InvalidDirection);
        CHECK(a.Lookup({-1, 0, 0}, chart.seed, h) == Status::OutOfCoverage);
        CHECK(a.Lookup({1, 2, 0}, chart.seed, h) == Status::OutOfCoverage);
        CHECK(a.Lookup({1, .1, 0}, chart.seed, h) == Status::OutOfCoverage);
        CHECK(h.height == 55.0 && h.material == 66u);
        CHECK(!std::isfinite(a(At(4096, -4096), chart.seed).height));
        CHECK(a.Build(chart, {0, 0, 1, 4}, settings) == Status::InvalidRequest);
        CHECK(a.Build(chart, {0, 0, 257, 4}, settings) == Status::LimitExceeded);
        CHECK(a.Build(dyadic, {4095, 0, 2, 2}, settings) == Status::InvalidRequest);
        CHECK(a.Build(chart, {(std::numeric_limits<std::int64_t>::max)(), 0, 2, 2}, settings) == Status::InvalidRequest);
        auto closed = settings;
        closed.boundary = PlanetErosion::Boundary::Closed;
        CHECK(a.Build(chart, {0, 0, 4, 4}, closed) == Status::InvalidRequest);
        CHECK(Lookup(a, scaled) == Lookup(b, scaled));
    }

    void ExtractRealSurface()
    {
        constexpr UnifiedField::PlanetField::Planet planet{chart.referenceRadiusMetres, E::MaxDisplacementMetres,
                                                           chart.seed, 0u};
        E::Cache west, east;
        CHECK(west.Build(chart, {-74, -40, 80, 81}, settings) == Status::Ok);
        CHECK(east.Build(chart, {-5, -40, 80, 81}, settings) == Status::Ok);
        const P::Request wa{{388, -1, 0}, 32, 0, 512.0, {14, 0, -16}};
        const P::Request ea{{388, 0, 0}, 32, 0, 512.0, {14, 0, -16}};
        P::Result a, b;
        CHECK(P::Build(planet, wa, west, a) == P::Status::Ok);
        CHECK(P::Build(planet, ea, east, b) == P::Status::Ok);

        auto Boundary = [](const P::Result& tile)
        {
            std::map<std::pair<double, double>, Vec3> seam;
            CHECK(!tile.mesh.indices.empty() && tile.mesh.indices.size() % 3 == 0);
            for (std::uint32_t i : tile.mesh.indices)
                CHECK(i < tile.mesh.vertices.size());
            for (const auto& vertex : tile.mesh.vertices)
            {
                const auto p = vertex.position;
                const auto n = vertex.normal;
                CHECK(std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z));
                CHECK(std::abs(n.x*n.x + n.y*n.y + n.z*n.z - 1) < 1e-8 && n.x > 0.7);
                if (tile.origin.y + p.y == 0.0)
                    seam[{tile.origin.x + p.x, tile.origin.z + p.z}] = {n.x, n.y, n.z};
            }
            return seam;
        };
        const auto first = Boundary(a), second = Boundary(b);
        CHECK(first.size() > 20 && first.size() == second.size());
        for (const auto& entry : first)
        {
            CHECK(second.count(entry.first) == 1);
            const Vec3 n = second.at(entry.first);
            CHECK(n.x * entry.second.x + n.y * entry.second.y + n.z * entry.second.z > 1.0 - 1e-10);
        }

        E::Cache incomplete;
        CHECK(incomplete.Build(chart, {-2, -2, 5, 5}, settings) == Status::Ok);
        const auto triangleCount = a.mesh.indices.size();
        CHECK(P::Build(planet, wa, incomplete, a) == P::Status::InvalidSample);
        CHECK(a.mesh.indices.size() == triangleCount);
        std::printf("planet_patch_erosion: %zu shared surface vertices, %zu triangles across two tiles\n",
                    first.size(), (a.mesh.indices.size() + b.mesh.indices.size()) / 3u);
    }
}

int main()
{
    ContinuousOverlap();
    ExtractRealSurface();
    std::printf("planet_patch_erosion: %u checks passed\n", checks);
}
