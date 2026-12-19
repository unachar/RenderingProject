#include "rendering/field/fieldsurface.h"
#include "rendering/field/planetfield.h"
#include "rendering/field/planetrelief.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <set>

static void Check(bool result, const char* label)
{
    if (!result)
    {
        std::fprintf(stderr, "%s\n", label);
        std::exit(EXIT_FAILURE);
    }
}

int main()
{
    using UnifiedField::PlanetField::Elevation;
    using UnifiedField::PlanetField::Index3;
    using UnifiedField::PlanetField::Lattice;
    using UnifiedField::PlanetField::Planet;
    using UnifiedField::Vec3;
    constexpr double radius = 6371000.0;
    constexpr unsigned cells = 64;
    constexpr auto seed = 412u;
    const Planet planet{radius, (std::max)(std::abs(PlanetRelief::MinHeightMetres),
                                           std::abs(PlanetRelief::MaxHeightMetres)), seed, 0};
    const Lattice lattice{256.0};
    // Place a patch centered around the +X side. Both chunks evaluate their
    // surface in the same global integer lattice, but keep their vertices local.
    constexpr std::int64_t startX = 388;
    const auto sampleHeight = [](Vec3 unit, std::uint32_t s)
    {
        const double h = PlanetRelief::EarthLike(unit, s);
        return Elevation{h, h < 0.0 ? 1u : 2u};
    };
    using PointAndNormal = std::array<double, 5>;
    using Seam = std::set<PointAndNormal>;
    auto bake = [&](std::int64_t cy, bool upper)
    {
        Index3 lo{}, hi{};
        Check(Lattice::ChunkIndex({startX, cy, 0}, cells, {0, 0, 0}, 0, lo), "chunk minimum");
        Check(Lattice::ChunkIndex({startX, cy, 0}, cells, {cells, cells, cells}, 0, hi), "chunk maximum");
        // Translate the patch by a fixed whole number of lattice cells so the
        // radial extent covers the entire declared relief range.
        lo.x += 28;
        hi.x += 28;
        Vec3 origin{}, end{};
        Check(lattice.Position(lo, origin) && lattice.Position(hi, end), "planet lattice conversion");
        const FieldSurface::Vec3 size{end.x - origin.x, end.y - origin.y, end.z - origin.z};
        FieldSurface::Mesh mesh;
        const auto status = FieldSurface::Extract({{0, 0, 0}, size, cells, cells, cells},
            [&](FieldSurface::Vec3 p)
            {
                const auto val = planet.SampleAt({p.x + origin.x, p.y + origin.y, p.z + origin.z}, sampleHeight);
                return val.IsValid() ? val.value : std::numeric_limits<double>::quiet_NaN();
            }, mesh);
        Check(status == FieldSurface::Status::Ok, "planet extraction failed");
        Check(!mesh.indices.empty(), "planet surface missed by test bounds");
        double minX = size.x, maxX = 0;
        Seam seam;
        for (const auto& v : mesh.vertices)
        {
            minX = (std::min)(minX, v.position.x);
            maxX = (std::max)(maxX, v.position.x);
            if (v.position.y == (upper ? size.y : 0.0))
                seam.insert({v.position.x, v.position.z, v.normal.x, v.normal.y, v.normal.z});
        }
        Check(maxX - minX > 0.5, "expected relief variation across a 16 km tile");
        Check(!seam.empty(), "empty boundary sample");
        std::printf("Planet-local tile y=%lld: %zu triangles, %zu seam vertices\n",
                    static_cast<long long>(cy), mesh.indices.size() / 3, seam.size());
        return seam;
    };
    const auto a = bake(-1, true), b = bake(0, false);
    Check(a == b, "same-LOD planet seam differs in position or normal");
    std::printf("Same-LOD planet seam: %zu exact position and normal matches.\n", a.size());
}
