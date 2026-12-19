#include "../source/rendering/field/planetrelief.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>

namespace
{
    using Vec3 = UnifiedField::Vec3;
    std::size_t checks = 0;

    void Check(bool condition, int line)
    {
        ++checks;
        if (!condition)
        {
            std::fprintf(stderr, "planet_relief: check at line %d failed\n", line);
            std::exit(1);
        }
    }
#define CHECK(condition) Check((condition), __LINE__)

    Vec3 SpherePoint(unsigned i, unsigned count)
    {
        constexpr double goldenAngle = 2.399963229728653322;
        const double y = 1.0 - 2.0 * (i + 0.5) / count;
        const double circle = std::sqrt(1.0 - y * y);
        return {circle * std::cos(i * goldenAngle), y, circle * std::sin(i * goldenAngle)};
    }

    Vec3 FacePoint(unsigned axis, double sign, double u, double v)
    {
        if (axis == 0)
            return {sign, u, v};
        if (axis == 1)
            return {v, sign, u};
        return {u, v, sign};
    }

    double Axis(Vec3 p, unsigned axis)
    {
        return axis == 0 ? p.x : (axis == 1 ? p.y : p.z);
    }

    void CheckSeams(std::uint32_t seed)
    {
        constexpr double epsilon = 1.0 / 32768.0;
        double maxDelta = 0;
        for (unsigned axis = 0; axis < 3; ++axis)
        {
            const unsigned neighbor = (axis + 1) % 3;
            const unsigned other = (axis + 2) % 3;
            for (double signA : {-1.0, 1.0})
            {
                for (double signB : {-1.0, 1.0})
                {
                    for (int i = -20; i <= 20; ++i)
                    {
                        const double t = i / 20.0;
                        const Vec3 first = FacePoint(axis, signA, signB, t);
                        const Vec3 second = FacePoint(neighbor, signB, t, signA);
                        CHECK(Axis(first, axis) == Axis(second, axis));
                        CHECK(Axis(first, neighbor) == Axis(second, neighbor));
                        CHECK(Axis(first, other) == Axis(second, other));
                        const double a = PlanetRelief::EarthLike(first, seed);
                        const double b = PlanetRelief::EarthLike(second, seed);
                        CHECK(a == b);
                        const double insideA = PlanetRelief::EarthLike(
                            FacePoint(axis, signA, signB * (1.0 - epsilon), t), seed);
                        const double insideB = PlanetRelief::EarthLike(
                            FacePoint(neighbor, signB, t, signA * (1.0 - epsilon)), seed);
                        maxDelta = (std::max)(maxDelta, std::abs(insideA - insideB));
                        CHECK(std::abs(insideA - insideB) < 40.0);
                    }
                }
            }
        }
        std::printf("seed=%u cube face near-seam max delta=%.3f m\n", seed, maxDelta);
    }
}

int main()
{
    constexpr unsigned count = 8192;
    for (const std::uint32_t seed : {0u, 42u, 1337u, 5678901u, (std::numeric_limits<std::uint32_t>::max)()})
    {
        unsigned land = 0, highland = 0, seedDifferences = 0;
        double lo = PlanetRelief::MaxHeightMetres, hi = PlanetRelief::MinHeightMetres;
        for (unsigned i = 0; i < count; ++i)
        {
            const Vec3 direction = SpherePoint(i, count);
            const double h = PlanetRelief::EarthLike(direction, seed);
            CHECK(std::isfinite(h));
            CHECK(h >= PlanetRelief::MinHeightMetres && h <= PlanetRelief::MaxHeightMetres);
            lo = (std::min)(lo, h);
            hi = (std::max)(hi, h);
            land += h > 0.0 ? 1u : 0u;
            highland += h > 1700.0 ? 1u : 0u;
            if (i % 13 == 0)
            {
                CHECK(h == PlanetRelief::EarthLike(direction, seed));
                CHECK(h == PlanetRelief::EarthLike({direction.x * 8, direction.y * 8, direction.z * 8}, seed));
                seedDifferences += std::abs(h - PlanetRelief::EarthLike(direction, seed ^ 0xbe3d65adu)) > 50.0;
            }
        }
        std::printf("seed=%u sea/land=%u/%u highland=%u heights %.0f .. %.0f m\n",
                    seed, count - land, land, highland, lo, hi);
        CHECK(land > count / 10 && land < count * 7 / 10);
        CHECK(highland > count / 100 && highland < land / 2);
        CHECK(lo < -2000 && hi > 2300);
        CHECK(seedDifferences > count / 20);
        CheckSeams(seed);
    }
    const double bad = std::numeric_limits<double>::quiet_NaN();
    const double huge = (std::numeric_limits<double>::max)();
    const double tiny = (std::numeric_limits<double>::denorm_min)();
    CHECK(std::isnan(PlanetRelief::EarthLike({}, 0)));
    CHECK(std::isnan(PlanetRelief::EarthLike({0, bad, 1}, 0)));
    CHECK(std::isnan(PlanetRelief::EarthLike({1, 2, std::numeric_limits<double>::infinity()}, 0)));
    CHECK(PlanetRelief::EarthLike({huge, huge, 0}, 0) == PlanetRelief::EarthLike({1, 1, 0}, 0));
    CHECK(PlanetRelief::EarthLike({tiny, tiny, 0}, 0) == PlanetRelief::EarthLike({1, 1, 0}, 0));
    std::printf("planet_relief: %zu checks passed\n", checks);
}
