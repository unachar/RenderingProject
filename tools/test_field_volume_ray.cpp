#include "../source/rendering/field/fieldvolumeray.h"

#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>

namespace U = UnifiedField;
namespace R = UnifiedField::FieldVolumeRay;

namespace
{
    unsigned checks = 0;
    void Check(bool condition, int line)
    {
        ++checks;
        if (!condition)
        {
            std::fprintf(stderr, "field_volume_ray: failure at line %d\n", line);
            std::exit(EXIT_FAILURE);
        }
    }
#define CHECK(x) Check((x), __LINE__)

    bool Near(double a, double b)
    {
        return std::abs(a - b) < 1e-11;
    }

    R::OpticalSample Absorbing(double extinction)
    {
        R::OpticalSample s;
        s.extinction = U::Sample::ExtinctionPerMetre(extinction);
        return s;
    }

    void Slab()
    {
        // At t=2 m the ray starts at the slab's left boundary. Non-unit
        // direction must not change either sample coordinates or integration.
        double coordinate = 10.25;
        unsigned calls = 0;
        const auto evaluate = [&](U::Vec3 p)
        {
            CHECK(p.x == coordinate && p.y == 1.0 && p.z == 3.0);
            coordinate += .5;
            ++calls;
            auto s = Absorbing(.5);
            s.emission = U::Sample::EmissionCoefficient(.1);
            return s;
        };
        VolumeOptics::Result out;
        CHECK(R::Integrate({{8., 1., 3.}, {10., 0., 0.}}, {2., 4.}, {.5, 4}, evaluate, 2., out) == R::Status::Ok);
        CHECK(calls == 4 && Near(out.transmittance, std::exp(-1)));
        CHECK(Near(out.mediumRadiance, .2 * (1 - std::exp(-1))));
        CHECK(Near(out.radiance, .2 * (1 - std::exp(-1)) + 2 * std::exp(-1)));
    }

    void GradientAndDirection()
    {
        constexpr double Pi = 3.14159265358979323846;
        auto variable = [](U::Vec3 p)
        {
            auto s = Absorbing(.4 + .2 * p.x);
            s.singleScatterAlbedo = .25;
            s.lightIncident = 20.0;
            s.lightThroughput = .6;
            s.toLight = {3., 4., 0.};
            s.asymmetry = .3;
            return s;
        };
        // Integrates σt = 0.4 + 0.2*x on x∈[0,3], so tau = 2.1.
        const double t = std::exp(-2.1);
        const double phase = (1 - .3 * .3) /
          (4 * Pi * std::pow(1 + .3 * .3 - 2 * .3 * .6, 1.5));
        VolumeOptics::Result out;
        CHECK(R::Integrate({{0.,0.,0.}, {1.,0.,0.}}, {0.,3.}, {.09, 100}, variable, 1., out) == R::Status::Ok);
        CHECK(Near(out.transmittance, t));
        CHECK(Near(out.mediumRadiance, (1 - t) * .25 * 20.0 * .6 * phase));
        CHECK(Near(out.radiance, out.mediumRadiance + t));
        auto blocked = [&](U::Vec3 p)
        {
            auto s = variable(p);
            s.lightThroughput = 0;
            return s;
        };
        CHECK(R::Integrate({{0.,0.,0.}, {1.,0.,0.}}, {0.,3.}, {.5, 10}, blocked, 1., out) == R::Status::Ok);
        CHECK(out.mediumRadiance == 0 && Near(out.radiance, t));
    }

    void CertifiedEmptySpace()
    {
        const R::Ray ray{{0., 0., 0.}, {3., 0., 0.}};
        const R::Interval interval{0., 1024.};
        const R::Options options{1., 1024};
        constexpr std::array<R::CertifiedEmptyInterval, 3> certificates{{
            {{0., 128.}, 0., 0.},
            {{160., 512.}, 0., 0.},
            {{544., 1024.}, 0., 0.}
        }};
        const auto empty = R::CertifiedEmptyIntervals{certificates.data(), certificates.size()};
        unsigned calls = 0, emissiveCalls = 0;
        const auto field = [&](U::Vec3 p)
        {
            ++calls;
            auto s = Absorbing(0.);
            if (p.x >= 128. && p.x < 160.)
                s.extinction = U::Sample::ExtinctionPerMetre(.02 + (p.x - 128.) * .005);
            if (p.x >= 512. && p.x < 544.)
            {
                ++emissiveCalls;
                s.emission = U::Sample::EmissionCoefficient(30. + (p.x - 512.));
            }
            return s;
        };
        VolumeOptics::Result dense, accelerated;
        CHECK(R::Integrate(ray, interval, options, field, 2., dense) == R::Status::Ok);
        CHECK(calls == 1024 && emissiveCalls == 32);
        calls = emissiveCalls = 0;
        CHECK(R::Integrate(ray, interval, options, field, 2., accelerated, empty) == R::Status::Ok);
        CHECK(calls == 64 && emissiveCalls == 32);
        CHECK(accelerated.mediumRadiance > 1.0 && accelerated.transmittance < 1.0);
        CHECK(accelerated.transmittance == dense.transmittance &&
              accelerated.mediumRadiance == dense.mediumRadiance && accelerated.radiance == dense.radiance);

        // Covering just a midpoint is not a certificate for the entire step.
        constexpr R::CertifiedEmptyInterval split{{.4, .6}, 0., 0.};
        calls = 0;
        CHECK(R::Integrate(ray, {0., 1.}, options, field, 2., accelerated, {&split, 1}) == R::Status::Ok);
        CHECK(calls == 1 && accelerated.radiance == 2.);

        constexpr R::CertifiedEmptyInterval vacuum{{0., 64.}, 0., 0.};
        calls = 0;
        CHECK(R::Integrate(ray, {0.,64.}, options, field, 2., accelerated, {&vacuum, 1}) == R::Status::Ok);
        CHECK(calls == 0 && accelerated.transmittance == 1 && accelerated.mediumRadiance == 0 && accelerated.radiance == 2.);

        // Positive emission and zero extinction do not imply emptiness.
        // Malformed certificates are rejected before any field evaluation.
        const double inf = std::numeric_limits<double>::infinity();
        const double nan = std::numeric_limits<double>::quiet_NaN();
        const std::array<R::CertifiedEmptyInterval, 9> invalid{{
            {{512.,544.}, 0., 100.},
            {{40.,55.}, .01, 0.},
            {{40.,55.}, -1., 0.},
            {{40.,55.}, 0., nan},
            {{40.,inf}, 0., 0.},
            {{40.,39.}, 0., 0.},
            {{40.,40.}, 0., 0.},
            {{-1.,2.}, 0., 0.},
            {{40.,55.}} // Missing upper bounds cannot authorize a skip.
        }};
        const VolumeOptics::Result sentinel{7., 8., 9.};
        accelerated = sentinel;
        for (const auto& bad : invalid)
            CHECK(R::Integrate(ray, interval, options, field, 2., accelerated, {&bad, 1}) == R::Status::InvalidCertificate);
        constexpr std::array<R::CertifiedEmptyInterval, 2> overlap{{{{1.,3.}, 0., 0.}, {{2.,4.}, 0., 0.}}};
        CHECK(R::Integrate(ray, interval, options, field, 2., accelerated, {overlap.data(), overlap.size()}) == R::Status::InvalidCertificate);
        CHECK(R::Integrate(ray, interval, options, field, 2., accelerated, {nullptr, 1}) == R::Status::InvalidCertificate);
        CHECK(R::Integrate(ray, interval, {1.0, 1024, 2}, field, 2., accelerated, empty) == R::Status::BudgetExceeded);
        CHECK(calls == 0 && accelerated.transmittance == 7. && accelerated.mediumRadiance == 8. && accelerated.radiance == 9.);
    }

    void Validation()
    {
        const R::Ray ray{{0.,0.,0.}, {1.,0.,0.}};
        const R::Interval interval{0.,4.};
        const R::Options options{1.,8};
        const VolumeOptics::Result sentinel{7.,8.,9.};
        VolumeOptics::Result out = sentinel;
        unsigned calls = 0;
        auto zero = [&](U::Vec3)
        {
            ++calls;
            return Absorbing(0.);
        };
        const double inf = std::numeric_limits<double>::infinity();
        CHECK(R::Integrate(ray, interval, {.99, 4}, zero, 0., out) == R::Status::BudgetExceeded);
        CHECK(R::Integrate(ray, interval, {1., VolumeOptics::MaxSegments + 1}, zero, 0., out) == R::Status::BudgetExceeded);
        CHECK(R::Integrate(ray, interval, {0., 4}, zero, 0., out) == R::Status::InvalidInput);
        CHECK(R::Integrate(ray, interval, {inf, 4}, zero, 0., out) == R::Status::InvalidInput);
        CHECK(R::Integrate({ray.origin, {}}, interval, options, zero, 0., out) == R::Status::InvalidInput);
        CHECK(R::Integrate(ray, {1., .2}, options, zero, 0., out) == R::Status::InvalidInput);
        CHECK(R::Integrate(ray, {-1., .2}, options, zero, 0., out) == R::Status::InvalidInput);
        CHECK(R::Integrate(ray, interval, options, zero, -1., out) == R::Status::InvalidInput);
        CHECK(R::Integrate(ray, interval, options, zero, inf, out) == R::Status::InvalidInput);
        CHECK(R::Integrate(ray, {1e17, std::nextafter(1e17, inf)}, {1.,100}, zero, 0., out) == R::Status::PrecisionInsufficient);
        CHECK(calls == 0);
        CHECK(R::Integrate({{1e17,0.,0.}, ray.direction}, interval, options, zero, 0., out) == R::Status::PrecisionInsufficient);
        CHECK(out.transmittance == sentinel.transmittance && out.mediumRadiance == sentinel.mediumRadiance && out.radiance == sentinel.radiance);
        calls = 0;
        CHECK(R::Integrate(ray, {1.,1.}, options, zero, 6., out) == R::Status::Ok);
        CHECK(calls == 0 && out.transmittance == 1 && out.radiance == 6);
        calls = 0;
        for (unsigned bad = 0; bad < 6; ++bad)
        {
            auto invalid = [&](U::Vec3 p)
            {
                auto s = Absorbing(.5);
                if (p.x < 1.) // A failure after a valid sample must still leave output intact.
                    return s;
                switch (bad)
                {
                    case 0: s.extinction = U::Sample::Density(.5); break;
                    case 1: s.emission = U::Sample::Scalar(.25); break;
                    case 2: s.singleScatterAlbedo = 1.01; break;
                    case 3: s.lightThroughput = -.03; break;
                    case 4: s.emission = U::Sample::EmissionCoefficient(-1.); break;
                    case 5: s.toLight = {inf, 0., 0.}; break;
                }
                return s;
            };
            out = sentinel;
            CHECK(R::Integrate(ray, interval, options, invalid, 1., out) == R::Status::InvalidSample);
            CHECK(out.transmittance == sentinel.transmittance && out.mediumRadiance == sentinel.mediumRadiance && out.radiance == sentinel.radiance);
        }
    }
}

int main()
{
    Slab();
    GradientAndDirection();
    Validation();
    CertifiedEmptySpace();
    std::printf("field_volume_ray: %u checks passed\n", checks);
}
