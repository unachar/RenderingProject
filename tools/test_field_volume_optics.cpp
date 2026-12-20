#include "../source/rendering/field/volumeoptics.h"

#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <vector>

namespace V = VolumeOptics;
namespace
{
    unsigned checks = 0;
    void Check(bool condition, int line)
    {
        ++checks;
        if (!condition)
        {
            std::fprintf(stderr, "field_volume_optics: failure at line %d\n", line);
            std::exit(EXIT_FAILURE);
        }
    }
#define CHECK(x) Check((x), __LINE__)

    bool Approx(double a, double b, double tolerance = 8e-13)
    {
        return std::abs(a - b) <= tolerance * (std::max)(std::abs(a), std::abs(b));
    }

    constexpr double Pi = 3.14159265358979323846;

    void CheckPhase()
    {
        CHECK(V::HenyeyGreenstein(0.23, 0) == 1 / (4 * Pi));
        for (const double g : {-0.95, -0.75, -0.25, 0., 0.25, 0.75, 0.95})
        {
            // Integral over the sphere: dΩ = 2π dμ. Also verify the first moment.
            // Concentrate near the sharp lobe with μ=sign(g)*(1-2u²).
            constexpr unsigned Steps = 32768;
            double integral = 0.0, firstMoment = 0.0;
            for (unsigned i = 0; i < Steps; ++i)
            {
                const double u = (i + 0.5) / Steps;
                const double mu = (g < 0 ? -1 : 1) * (1 - 2 * u * u);
                const double weight = (8 * Pi / Steps) * u * V::HenyeyGreenstein(mu, g);
                integral += weight;
                firstMoment += weight * mu;
            }
            CHECK(std::abs(integral - 1) < 2e-7);
            CHECK(std::abs(firstMoment - g) < 2e-7);
            CHECK(V::HenyeyGreenstein(0.81, g) == V::HenyeyGreenstein(-0.81, -g));
        }
        const double g = std::nextafter(1.0, 0.0);
        CHECK(std::isfinite(V::HenyeyGreenstein(1.0, g)));
        CHECK(Approx(V::HenyeyGreenstein(1.0, g), (1 + g) / (4 * Pi * (1 - g) * (1 - g))));
        CHECK(std::isnan(V::HenyeyGreenstein(1.01, 0.5)));
        CHECK(std::isnan(V::HenyeyGreenstein(1.0, 1.0)));
    }

    void CheckSlabs()
    {
        V::Result out;
        CHECK(V::Integrate(nullptr, 0, 3.0, out) == V::Status::Ok);
        CHECK(out.transmittance == 1.0 && out.mediumRadiance == 0.0 && out.radiance == 3.0);

        // 2 m, σa=0.2 m^-1, σs=0.3 m^-1, q=(0.03+σs*8*.5/4π).
        const V::Segment mixed{2.0, 0.2, 0.3, 0.03, 8.0, 0.5, 0.8, 0.0};
        CHECK(V::Integrate(&mixed, 1, 2.0, out) == V::Status::Ok);
        const double source = 0.03 + 0.3 / Pi;
        CHECK(Approx(out.transmittance, std::exp(-1)));
        CHECK(Approx(out.mediumRadiance, 2 * source * (1 - std::exp(-1))));
        CHECK(Approx(out.radiance, out.mediumRadiance + 2 * std::exp(-1)));

        std::array<V::Segment, 64> divisions;
        divisions.fill(mixed);
        for (auto& s : divisions)
            s.lengthMetres /= divisions.size();
        V::Result split;
        CHECK(V::Integrate(divisions.data(), divisions.size(), 2.0, split) == V::Status::Ok);
        CHECK(Approx(out.mediumRadiance, split.mediumRadiance));
        CHECK(Approx(out.transmittance, split.transmittance));
        CHECK(Approx(out.radiance, split.radiance));

        // Attenuation of a distant source by the near segment must use the near medium.
        const std::array<V::Segment, 2> two{{
            {2., 0.5, 0., 0., 0., 1., 0., 0.},
            {3., 0., 0., 1.5, 0., 1., 0., 0.}
        }};
        CHECK(V::Integrate(two.data(), two.size(), 0.0, out) == V::Status::Ok);
        CHECK(Approx(out.mediumRadiance, 4.5 / std::exp(1)));
        const std::array<V::Segment, 2> reversed{two[1], two[0]};
        CHECK(V::Integrate(reversed.data(), reversed.size(), 0.0, split) == V::Status::Ok);
        CHECK(split.mediumRadiance == 4.5 && split.mediumRadiance > out.mediumRadiance);

        V::Segment light = mixed;
        light.emissionPerMetre = 0;
        light.lightThroughput = 0;
        CHECK(V::Integrate(&light, 1, 0, out) == V::Status::Ok);
        CHECK(out.radiance == 0 && out.transmittance < 1);
        light.lightThroughput = 1.0;
        light.asymmetry = .7;
        light.cosTheta = 1;
        CHECK(V::Integrate(&light, 1, 0, out) == V::Status::Ok);
        light.cosTheta = -1;
        CHECK(V::Integrate(&light, 1, 0, split) == V::Status::Ok);
        CHECK(out.mediumRadiance > split.mediumRadiance);
    }

    void CheckVaryingDensity()
    {
        // σs(x) = .1 + .06*x for 0 <= x <= 10. Midpoint sampling of a
        // linear density integrates the optical depth exactly. Constant
        // incident light/albedo make the total scattered light analytic too.
        constexpr unsigned Count = 200;
        std::array<V::Segment, Count> ray;
        constexpr double width = 10.0 / Count;
        for (unsigned i = 0; i < Count; ++i)
        {
            const double scattering = .1 + .06 * ((i + .5) * width);
            ray[i] = {width, scattering, scattering, 0., 8., .5, 0., 0.};
        }
        V::Result out;
        CHECK(V::Integrate(ray.data(), ray.size(), 2.0, out) == V::Status::Ok);
        CHECK(Approx(out.transmittance, std::exp(-8)));
        CHECK(Approx(out.mediumRadiance, (1 - std::exp(-8)) / (2 * Pi)));
        CHECK(Approx(out.radiance, (1 - std::exp(-8)) / (2 * Pi) + 2 * std::exp(-8)));
    }

    void CheckNumerics()
    {
        V::Result out;
        // Thin scattering where 1-exp(-τ) rounds to zero, but source is not zero.
        V::Segment thin{1.0, 0.0, 1e-20, 0.0, 2.0, 1.0, 0.0, 0.0};
        CHECK(V::Integrate(&thin, 1, 0, out) == V::Status::Ok);
        CHECK(out.transmittance == 1.0);
        CHECK(Approx(out.mediumRadiance, 2e-20 / (4 * Pi)));
        std::vector<V::Segment> many(65536, thin);
        CHECK(V::Integrate(many.data(), many.size(), 0., out) == V::Status::Ok);
        CHECK(out.transmittance == std::exp(-65536e-20));
        CHECK(Approx(out.mediumRadiance, 65536 * 2e-20 / (4 * Pi)));

        // Source integration must not be lost or clamped for zero extinction,
        // high-dynamic-range light and an optically opaque segment.
        const V::Segment vacuumEmission{3., 0., 0., 200000., 0., 1., 0., 0.};
        CHECK(V::Integrate(&vacuumEmission, 1, 2., out) == V::Status::Ok);
        CHECK(out.mediumRadiance == 600000.0 && out.transmittance == 1.0 && out.radiance == 600002.0);
        const V::Segment opaque{1e100, 1e300, 0., 1e300, 0., 1., 0., 0.};
        CHECK(V::Integrate(&opaque, 1, 1., out) == V::Status::Ok);
        CHECK(Approx(out.mediumRadiance, 1.0) && out.transmittance == 0);
        const V::Segment overCoefficient{.01, 1.7e308, 1.7e308, 1.7e308, 0., 1., 0., 0.};
        CHECK(V::Integrate(&overCoefficient, 1, 1., out) == V::Status::Ok);
        CHECK(Approx(out.mediumRadiance, .5) && out.transmittance == 0);
        const V::Segment underTransmission{750., 1., 0., 0., 0., 1., 0., 0.};
        CHECK(V::Integrate(&underTransmission, 1, 1e307, out) == V::Status::Ok);
        CHECK(out.transmittance == 0.0 && Approx(out.radiance, std::exp(-375) * (1e307 * std::exp(-375))));
        const V::Segment disproportionate{1e2, 0.0, 1e308, 0., 1e307, 0., 1., 0.95};
        CHECK(V::Integrate(&disproportionate, 1, 1., out) == V::Status::Ok);
        CHECK(out.radiance == 0 && out.transmittance == 0);
    }

    void CheckContract()
    {
        V::Result out{7., 8., 9.};
        CHECK(V::Integrate(nullptr, 1, 0, out) == V::Status::InvalidInput);
        CHECK(V::Integrate(nullptr, 0, -1.0, out) == V::Status::InvalidInput);
        const V::Segment valid{1., 0.1, 0.2, 0.4, 1., 1., 0., 0.};
        CHECK(V::Integrate(&valid, V::MaxSegments + 1, 0, out) == V::Status::BudgetExceeded);
        CHECK(out.transmittance == 7 && out.mediumRadiance == 8 && out.radiance == 9);
        const double inf = std::numeric_limits<double>::infinity();
        const std::array<V::Segment, 8> invalid{{
            {-1., 0., 0., 0., 0., 1., 0., 0.},
            {0., -1., 0., 0., 0., 1., 0., 0.},
            {0., 0., -1., 0., 0., 1., 0., 0.},
            {1., 0., 0., -1., 0., 1., 0., 0.},
            {1., 0., 0., 0., inf, 1., 0., 0.},
            {1., 0., 0., 0., 0., 1.01, 0., 0.},
            {1., 0., 0., 0., 0., 1., -1.01, 0.},
            {1., 0., 0., 0., 0., 1., 0., -1.}
        }};
        for (const auto& s : invalid)
        {
            const std::array<V::Segment, 2> ray{{valid, s}};
            CHECK(V::Integrate(ray.data(), ray.size(), 0, out) == V::Status::InvalidInput);
            CHECK(out.transmittance == 7 && out.mediumRadiance == 8 && out.radiance == 9);
        }
        const V::Segment overflowing{3., 0., 0., 1e308, 0., 1., 0., 0.};
        CHECK(V::Integrate(&overflowing, 1, 0, out) == V::Status::NonRepresentable);
        CHECK(out.transmittance == 7 && out.mediumRadiance == 8 && out.radiance == 9);
    }
}

int main()
{
    CheckPhase();
    CheckSlabs();
    CheckVaryingDensity();
    CheckNumerics();
    CheckContract();
    std::printf("field_volume_optics: %u checks passed\n", checks);
}
