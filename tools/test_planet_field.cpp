#include "../source/rendering/field/planetfield.h"
#include "../source/procedural/noise.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>

namespace F = UnifiedField;
namespace P = F::PlanetField;

static unsigned checks = 0;
static void Check(bool condition, int line)
{
    ++checks;
    if (!condition)
    {
        std::fprintf(stderr, "planet_field: failure at line %d\n", line);
        std::exit(1);
    }
}
#define CHECK(condition) Check((condition), __LINE__)

static bool BitEqual(double a, double b)
{
    return std::memcmp(&a, &b, sizeof(double)) == 0;
}

static P::Elevation Terrain(F::Vec3 direction, std::uint32_t seed)
{
    ProcStudio::NoiseParams noise;
    noise.BasisType = ProcStudio::Basis::Perlin;
    noise.Fractal = ProcStudio::FractalType::Ridged;
    noise.Frequency = 5.0f;
    noise.Seed = seed;
    const auto n = static_cast<double>(ProcStudio::FractalNoise(noise, static_cast<float>(direction.x),
                                       static_cast<float>(direction.y), static_cast<float>(direction.z), false));
    const double height = (2.0 * n - 1.0) * 1500.0;
    return {height, height > 300.0 ? 3u : 2u};
}

int main()
{
    constexpr double earthRadius = 6371000.0;
    CHECK(P::RadialAltitude({earthRadius, 0, 0}, earthRadius) == 0.0);
    CHECK(P::RadialAltitude({0, -earthRadius + 0.125, 0}, earthRadius) == -0.125);
    CHECK(P::RadialAltitude({0, 0, earthRadius + 0.125}, earthRadius) == 0.125);
    CHECK(P::RadialAltitude({0, 0, 0}, earthRadius) == -earthRadius);
    // This displacement is lost by rounding hypot to the radius first.
    const double expected = 0.01 * 0.01 / (2.0 * earthRadius);
    CHECK(std::hypot(earthRadius, 0.01) == earthRadius);
    CHECK(std::abs(P::RadialAltitude({earthRadius, 0.01, 0}, earthRadius) - expected) < 1e-26);
    const double big = std::ldexp(1.0, 500);
    CHECK(P::RadialAltitude({3 * big, 4 * big, 0}, 5 * big) == 0.0);
    CHECK(P::RadialAltitude({3 * big, 4 * big, 0}, std::nextafter(5 * big, 4 * big)) > 0.0);
    const double small = std::ldexp(1.0, -500);
    CHECK(P::RadialAltitude({3 * small, 4 * small, 0}, 5 * small) == 0.0);

    const P::Planet planet{earthRadius, 1500.0, 42, 1};
    const auto flat = [](F::Vec3 direction, std::uint32_t seed) -> P::Elevation
    {
        CHECK(seed == 42);
        CHECK(std::abs(std::hypot(direction.x, direction.y, direction.z) - 1.0) < 1e-14);
        return {0.015625, 6};
    };
    const auto above = planet.SampleAt({earthRadius + 0.03125, 0, 0}, flat);
    CHECK(above.IsValid() && above.value == 0.015625 && above.material == 6);
    CHECK(above.kind == F::FieldKind::SignedSurface && above.quality == F::DistanceQuality::None);
    double step = -1.0;
    CHECK(!above.ExteriorStepBound(step));
    CHECK(planet.SampleAt({earthRadius, 0, 0}, flat).value == -0.015625);
    CHECK(planet.SampleAt({earthRadius + 0.015625, 0, 0}, flat).value == 0.0);
    CHECK(planet.SampleAt({}, flat).material == 1); // No direction/callback at the center.
    CHECK(planet.SampleAt({}, flat).value == -earthRadius);
    CHECK(planet.SampleAt({0, 0.1, 0}, flat).value < 0.0);

    // Same direction, seed and pure callback yield the same terrain regardless of order or tile.
    const P::Lattice lattice{0.1};
    F::Vec3 aPosition{}, bPosition{};
    P::Index3 aIndex{}, bIndex{};
    CHECK(P::Lattice::ChunkIndex({1990937, -2, 20}, 32, {16, 32, 12}, 0, aIndex));
    CHECK(P::Lattice::ChunkIndex({1990937, -1, 20}, 32, {16, 0, 12}, 0, bIndex));
    CHECK(aIndex.x == bIndex.x && aIndex.y == bIndex.y && aIndex.z == bIndex.z);
    CHECK(lattice.Position(aIndex, aPosition) && lattice.Position(bIndex, bPosition));
    CHECK(BitEqual(aPosition.x, bPosition.x) && BitEqual(aPosition.y, bPosition.y) &&
          BitEqual(aPosition.z, bPosition.z));
    const auto a = planet.SampleAt(aPosition, Terrain);
    for (int i = -32; i <= 32; ++i)
    {
        const auto probe = planet.SampleAt({earthRadius, i * 20100.0, 1000.0}, Terrain);
        CHECK(probe.IsValid());
    }
    const auto b = planet.SampleAt(bPosition, Terrain);
    CHECK(a.IsValid() && b.IsValid() && BitEqual(a.value, b.value) && a.material == b.material);
    const auto differentSeed = P::Planet{earthRadius, 1500, 991, 1}.SampleAt(aPosition, Terrain);
    CHECK(differentSeed.IsValid() && !BitEqual(differentSeed.value, a.value));

    CHECK(P::Lattice::ChunkIndex({-4, 3, -1}, 32, {32, 15, 2}, 8, aIndex));
    CHECK(P::Lattice::ChunkIndex({-3, 3, -1}, 32, {0, 15, 2}, 8, bIndex));
    CHECK(aIndex.x == bIndex.x && aIndex.y == bIndex.y && aIndex.z == bIndex.z);
    CHECK(P::Lattice::ChunkIndex({0, 0, 0}, 32, {16, 12, 4}, 2, aIndex));
    CHECK(P::Lattice::ChunkIndex({2, 1, 0}, 32, {0, 16, 16}, 0, bIndex));
    CHECK(aIndex.x == bIndex.x && aIndex.y == bIndex.y && aIndex.z == bIndex.z);

    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double inf = std::numeric_limits<double>::infinity();
    const auto maxI = (std::numeric_limits<std::int64_t>::max)();
    CHECK(!lattice.Position({maxI, 0, 0}, aPosition));
    CHECK(!P::Lattice{inf}.Position({1, 0, 0}, aPosition));
    CHECK(!P::Lattice{0.0}.Position({1, 0, 0}, aPosition));
    CHECK(!P::Lattice::ChunkIndex({maxI, 0, 0}, 32, {16, 12, 4}, 0, aIndex));
    CHECK(!P::Lattice::ChunkIndex({-maxI, 0, 0}, 32, {16, 12, 4}, 32, aIndex));
    CHECK(!P::Lattice::ChunkIndex({1, 0, 0}, 0, {0, 0, 0}, 0, aIndex));
    CHECK(!P::Lattice::ChunkIndex({1, 0, 0}, 32, {33, 12, 4}, 0, aIndex));
    CHECK(!P::Lattice::ChunkIndex({1, 0, 0}, 32, {0, 0, 0}, 64, aIndex));
    CHECK(!std::isfinite(P::RadialAltitude({earthRadius, 0, nan}, earthRadius)));
    CHECK(!std::isfinite(P::RadialAltitude({earthRadius, 0, 0}, -earthRadius)));
    CHECK(!planet.SampleAt({inf, 0, 0}, Terrain).IsValid());
    CHECK((!P::Planet{100.0, 100.0, 42, 0}.SampleAt({}, flat).IsValid()));
    CHECK(!planet.SampleAt({earthRadius, 0, 0}, [](F::Vec3, std::uint32_t) { return P::Elevation{1500.01, 1}; }).IsValid());
    CHECK(!planet.SampleAt({earthRadius, 0, 0}, [nan](F::Vec3, std::uint32_t) { return P::Elevation{nan, 1}; }).IsValid());

    std::printf("planet_field: %u checks passed\n", checks);
}
