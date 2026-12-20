#include "../source/rendering/field/planeterosion.h"
#include "../source/rendering/field/planetrelief.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <numeric>

namespace
{
    namespace E = PlanetErosion;
    unsigned checks = 0;

    void Check(bool condition, int line)
    {
        ++checks;
        if (!condition)
        {
            std::fprintf(stderr, "planet_erosion: check at line %d failed\n", line);
            std::exit(1);
        }
    }
#define CHECK(condition) Check((condition), __LINE__)

    void TestTransport()
    {
        constexpr E::Patch patch{-2, -2, 5, 5, 2.0};
        E::Result result;
        const auto peak = [](std::int64_t x, std::int64_t z) { return x == 0 && z == 0 ? 10.0 : 0.0; };
        E::Settings settings{1, 0.5, 0.1, E::Boundary::Closed};
        CHECK(E::Thermal(patch, settings, peak, result) == E::Status::Ok);
        CHECK(result.heightsMetres.size() == 25 && result.deltaMetres.size() == 25);
        CHECK(std::abs(result.heightsMetres[12] - 6.4) < 1e-12);
        for (std::size_t index : {7u, 11u, 13u, 17u})
            CHECK(std::abs(result.heightsMetres[index] - 0.9) < 1e-12);
        CHECK(result.heightsMetres[6] == 0.0);
        CHECK(std::abs(std::accumulate(result.deltaMetres.begin(), result.deltaMetres.end(), 0.0)) < 1e-12);

        settings.iterations = E::MaxIterations;
        settings.rate = 0.25;
        CHECK(E::Thermal(patch, settings, peak, result) == E::Status::Ok);
        CHECK(std::abs(std::accumulate(result.heightsMetres.begin(), result.heightsMetres.end(), 0.0) - 10.0) < 1e-10);
        CHECK(*std::min_element(result.heightsMetres.begin(), result.heightsMetres.end()) >= 0.0);
        CHECK(*std::max_element(result.heightsMetres.begin(), result.heightsMetres.end()) < 6.4);

        const auto underTalus = [](std::int64_t x, std::int64_t z) { return x + 0.9 * z; };
        CHECK(E::Thermal(patch, settings, underTalus, result) == E::Status::Ok);
        for (double delta : result.deltaMetres)
            CHECK(delta == 0.0);
    }

    void TestOverlap()
    {
        constexpr E::Patch a{-27, -11, 31, 25, 4.0}, b{-5, -15, 21, 31, 4.0};
        constexpr E::Settings settings{12, 0.02, 0.18, E::Boundary::Halo};
        // Independent charts can use the same face origin and integer keys.
        const auto sample = [](std::int64_t x, std::int64_t z)
        {
            return PlanetRelief::EarthLike({1.0, 0.025 + x * 0.00001, 0.1 + z * 0.00001}, 42);
        };
        E::Result m, n;
        CHECK(E::Thermal(a, settings, sample, m) == E::Status::Ok);
        CHECK(E::Thermal(b, settings, sample, n) == E::Status::Ok);
        unsigned changed = 0;
        for (std::int64_t z = a.z; z < a.z + a.depth; ++z)
        {
            for (std::int64_t x = b.x; x < a.x + a.width; ++x)
            {
                const auto i = static_cast<std::size_t>(z - a.z) * a.width + static_cast<std::size_t>(x - a.x);
                const auto j = static_cast<std::size_t>(z - b.z) * b.width + static_cast<std::size_t>(x - b.x);
                CHECK(m.heightsMetres[i] == n.heightsMetres[j]);
                CHECK(m.deltaMetres[i] == n.deltaMetres[j]);
                CHECK(std::abs(m.heightsMetres[i] - sample(x, z) - m.deltaMetres[i]) < 1e-12);
                changed += m.deltaMetres[i] != 0.0;
            }
        }
        CHECK(changed > 20);

        // This corner cell depends on values outside the patch. Zero halo
        // demonstrates the border test is sensitive to a missing neighbor.
        const auto outside = [](std::int64_t x, std::int64_t) { return x < 0 ? 100.0 : 0.0; };
        E::Settings one{1, 0.0, 0.1, E::Boundary::Halo};
        CHECK(E::Thermal({0, 0, 1, 1, 1.0}, one, outside, m) == E::Status::Ok && m.heightsMetres[0] == 10.0);
        one.boundary = E::Boundary::Closed;
        CHECK(E::Thermal({0, 0, 1, 1, 1.0}, one, outside, m) == E::Status::Ok && m.heightsMetres[0] == 0.0);
    }

    void TestBudgets()
    {
        E::Result result;
        E::Settings settings{E::MaxIterations, 0.58, 0.1, E::Boundary::Halo};
        const auto repeatable = [](std::int64_t x, std::int64_t z) { return std::sin(x * 0.2) * std::cos(z * 0.5); };
        const auto high = (std::numeric_limits<std::int64_t>::max)();
        const auto low = (std::numeric_limits<std::int64_t>::min)();
        CHECK(E::Thermal({0, 0, E::MaxPatchAxis, E::MaxPatchAxis, 16.0}, settings, repeatable, result) == E::Status::Ok);
        CHECK(result.heightsMetres.size() == E::MaxPatchAxis * E::MaxPatchAxis);
        result = {{123.0, 124.0}, {23.0, -24.0}};
        const auto unchanged = [&] {
            CHECK(result.heightsMetres.size() == 2 && result.deltaMetres.size() == 2);
            CHECK(result.heightsMetres[0] == 123.0 && result.heightsMetres[1] == 124.0);
            CHECK(result.deltaMetres[0] == 23.0 && result.deltaMetres[1] == -24.0);
        };
        auto rejected = [&](E::Patch p, E::Settings s, E::Status desired)
        {
            unsigned samples = 0;
            CHECK(E::Thermal(p, s, [&](std::int64_t, std::int64_t) { ++samples; return 0.0; }, result) == desired);
            CHECK(samples == 0);
            unchanged();
        };
        rejected({0, 0, E::MaxPatchAxis + 1, 1, 1.0}, settings, E::Status::LimitExceeded);
        rejected({0, 0, 0, 1, 1.0}, settings, E::Status::InvalidInput);
        rejected({low, 0, 1, 1, 1.0}, settings, E::Status::InvalidInput);
        rejected({0, high, 1, 1, 1.0}, settings, E::Status::InvalidInput);
        rejected({0, 0, 1, 1, 0.0}, settings, E::Status::InvalidInput);
        settings.iterations++;
        rejected({0, 0, 1, 1, 1.0}, settings, E::Status::LimitExceeded);
        settings.iterations = 1;
        const auto invalid = [](std::int64_t x, std::int64_t) {
            return x == 1 ? std::numeric_limits<double>::quiet_NaN() : 0.0;
        };
        CHECK(E::Thermal({0, 0, 1, 1, 1.0}, settings, invalid, result) == E::Status::InvalidSample);
        unchanged();
        settings.rate = 0.0;
        CHECK(E::Thermal({0, 0, 1, 1, 1.0}, settings, invalid, result) == E::Status::Ok);
        CHECK(result.heightsMetres[0] == 0.0 && result.deltaMetres[0] == 0.0);
        result = {{123.0, 124.0}, {23.0, -24.0}};
        settings.rate = 0.251;
        rejected({0, 0, 1, 1, 1.0}, settings, E::Status::InvalidInput);
    }
}

int main()
{
    TestTransport();
    TestOverlap();
    TestBudgets();
    std::printf("planet_erosion: %u checks passed\n", checks);
}
