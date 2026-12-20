#include "../source/rendering/field/fieldvolumeshadow.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>

namespace U = UnifiedField;
namespace R = U::FieldVolumeRay;
namespace S = U::FieldVolumeShadow;

namespace
{
    unsigned checks = 0;
    void Check(bool condition, int line)
    {
        ++checks;
        if (!condition)
        {
            std::fprintf(stderr, "field_volume_shadow: failure at line %d\n", line);
            std::exit(EXIT_FAILURE);
        }
    }
#define CHECK(x) Check((x), __LINE__)

    bool Near(double a, double b)
    {
        return std::abs(a - b) <= 3e-13 * (std::max)(std::abs(a), std::abs(b));
    }

    void Transmittance()
    {
        unsigned calls = 0;
        auto field = [&](U::Vec3 p)
        {
            CHECK(p.x > .25 && p.x < 1.75);
            ++calls;
            return U::Sample::ExtinctionPerMetre(p.x < 1. ? .2 : .6);
        };
        double value = 7.;
        CHECK(S::Transmittance({{0,0,0}, {5,0,0}}, {.25,1.75}, {.25,6}, field, value) == S::Status::Ok);
        CHECK(calls == 6 && Near(value, std::exp(-.6)));
        calls = 0;
        CHECK(S::Transmittance({{2.,0,0}, {-2,0,0}}, {.25,1.75}, {.25,6}, field, value) == S::Status::Ok);
        CHECK(calls == 6 && Near(value, std::exp(-.6)));
        calls = 0;
        CHECK(S::Transmittance({{0,0,0},{1,0,0}}, {3.,3.}, {.25,6}, field, value) == S::Status::Ok);
        CHECK(calls == 0 && value == 1.0);

        // A nonzero enter point and endpoint clipped to a finite point light.
        S::LightPath path;
        CHECK(S::MakePointPath({0.,0,0}, {1.75,0,0}, {.25,1000.}, 1., path) == S::Status::Ok);
        CHECK(path.interval.nearMetres == .25 && path.interval.farMetres == 1.75 && path.toLight.x == 1.75);
        CHECK(S::MakePointPath({0.,0,0}, {.1,0,0}, {.25,1000.}, 1., path) == S::Status::Ok);
        CHECK(path.interval.nearMetres == .1 && path.interval.farMetres == .1);
    }

    void CombinedView(bool litFromFarSide, double visibility)
    {
        constexpr double Background = 2.;
        constexpr double Incident = 6.;
        constexpr double G = .6;
        constexpr double Pi = 3.14159265358979323846;
        const R::Ray ray{{0,0,0}, {1,0,0}};
        S::SampleBudget remaining{8};
        unsigned lightCalls = 0;
        const auto evaluateLight = [&](U::Vec3 p)
        {
            CHECK(p.x > 0 && p.x < 2.);
            ++lightCalls;
            return U::Sample::ExtinctionPerMetre(p.x < 1. ? .4 : .7);
        };
        const auto evaluateView = [&](U::Vec3 p)
        {
            S::LightPath light;
            CHECK(S::MakePointPath(p, {litFromFarSide ? 2. : 0., 0,0}, {0.,2.}, visibility, light) == S::Status::Ok);
            const bool near = p.x < 1;
            R::OpticalSample medium;
            medium.extinction = U::Sample::ExtinctionPerMetre(near ? .4 : .7);
            medium.emission = U::Sample::EmissionCoefficient(near ? .03 : .04);
            medium.singleScatterAlbedo = near ? .5 : .25;
            medium.lightIncident = Incident;
            medium.asymmetry = G;
            CHECK(S::ApplyLightPath(p, light, {.25,6}, evaluateLight, remaining, medium) == S::Status::Ok);
            return medium;
        };
        VolumeOptics::Result view;
        CHECK(R::Integrate(ray, {0,2}, {1.,2}, evaluateView, Background, view) == R::Status::Ok);
        CHECK(lightCalls == 8 && remaining.remaining == 0);
        const double mu = litFromFarSide ? 1. : -1.;
        const double phase = (1 - G * G) / (4 * Pi * std::pow(1 + G * G - 2 * G * mu, 1.5));
        const double tauNearLight = litFromFarSide ? .9 : .2;
        const double tauFarLight = litFromFarSide ? .35 : .75;
        const double sourceNear = .03 + .4 * .5 * Incident * visibility * std::exp(-tauNearLight) * phase;
        const double sourceFar = .04 + .7 * .25 * Incident * visibility * std::exp(-tauFarLight) * phase;
        const double expected = sourceNear * (1 - std::exp(-.4)) / .4 +
                                std::exp(-.4) * sourceFar * (1 - std::exp(-.7)) / .7;
        CHECK(Near(view.transmittance, std::exp(-1.1)));
        CHECK(Near(view.mediumRadiance, expected));
        CHECK(Near(view.radiance, expected + Background * std::exp(-1.1)));
    }

    void Validation()
    {
        const R::Ray ray{{0,0,0}, {1,0,0}};
        unsigned calls = 0;
        const auto valid = [&](U::Vec3)
        {
            ++calls;
            return U::Sample::ExtinctionPerMetre(.5);
        };
        const double inf = std::numeric_limits<double>::infinity();
        double value = 7.;
        CHECK(S::Transmittance(ray, {0.,inf}, {1.,7}, valid, value) == S::Status::InvalidInput);
        CHECK(S::Transmittance(ray, {0.,2.}, {.5,3}, valid, value) == S::Status::BudgetExceeded);
        CHECK(calls == 0 && value == 7.);
        const auto wrongType = [](U::Vec3){return U::Sample::Density(.5);};
        CHECK(S::Transmittance(ray, {0.,1.}, {1.,7}, wrongType, value) == S::Status::InvalidSample);
        const auto invalidExtinction = [](U::Vec3){return U::Sample::ExtinctionPerMetre(-.5);};
        CHECK(S::Transmittance(ray, {0.,1.}, {1.,7}, invalidExtinction, value) == S::Status::InvalidSample);
        CHECK(value == 7.);

        R::OpticalSample sample;
        sample.lightThroughput = .8;
        sample.emission = U::Sample::EmissionCoefficient(5.);
        S::SampleBudget shared{3};
        CHECK(S::ApplyLightPath(ray.origin, {{1,0,0}, {0,4}, 1.}, {1.,4}, valid, shared, sample) == S::Status::BudgetExceeded);
        CHECK(calls == 3 && shared.remaining == 0 && sample.lightThroughput == .8 && sample.emission.value == 5.);
        CHECK(S::ApplyLightPath(ray.origin, {{1,0,0}, {0,0}, -1.}, {1.,4}, valid, shared, sample) == S::Status::InvalidInput);
        CHECK(sample.lightThroughput == .8 && sample.toLight.z == 1.);
        S::LightPath light;
        CHECK(S::MakePointPath({}, {}, {0,2.}, 1., light) == S::Status::InvalidInput);
        CHECK(S::MakePointPath({}, {2.,0,0}, {0,inf}, 1., light) == S::Status::InvalidInput);
    }
}

int main()
{
    Transmittance();
    CombinedView(true, .6);
    CombinedView(false, .6);
    CombinedView(true, 0.0);
    Validation();
    std::printf("field_volume_shadow: %u checks passed\n", checks);
}
