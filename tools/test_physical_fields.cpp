#include "rendering/field/fieldcore.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>

namespace F = UnifiedField;
static unsigned checks = 0;
static void Check(bool condition, int line)
{
    ++checks;
    if (!condition)
    {
        std::fprintf(stderr, "physical_fields: failure at line %d\n", line);
        std::exit(EXIT_FAILURE);
    }
}
#define CHECK(condition) Check((condition), __LINE__)

int main()
{
    const auto nan = std::numeric_limits<double>::quiet_NaN();
    const auto inf = std::numeric_limits<double>::infinity();
    const auto huge = (std::numeric_limits<double>::max)();
    constexpr auto id = (std::numeric_limits<std::uint32_t>::max)();

    // SI scalar channels are distinct from each other and from distance.
    const F::Sample channels[] = {F::Sample::TemperatureKelvin(273.15),
        F::Sample::PressurePascal(101325), F::Sample::MoistureMassFraction(0.02),
        F::Sample::EmissionCoefficient(30), F::Sample::ExtinctionPerMetre(0.125),
        F::Sample::Material(id)};
    const F::FieldKind kinds[] = {F::FieldKind::Temperature, F::FieldKind::Pressure,
        F::FieldKind::Moisture, F::FieldKind::Emission, F::FieldKind::Extinction, F::FieldKind::Material};
    const double values[] = {273.15, 101325, 0.02, 30, 0.125, 0};
    for (unsigned i = 0; i < 6; ++i)
    {
        const auto& sample = channels[i];
        CHECK(sample.IsValid() && sample.kind == kinds[i] && sample.value == values[i]);
        CHECK(sample.quality == F::DistanceQuality::None);
        double step = 99;
        CHECK(!sample.ExteriorStepBound(step) && step == 99);
        CHECK(!F::Union(sample, F::Sphere({}, {}, 1)).IsValid());
        auto invalidGuarantee = sample;
        invalidGuarantee.quality = F::DistanceQuality::Exact;
        CHECK(!invalidGuarantee.IsValid());
    }

    CHECK(channels[5].material == id && F::Sample::Material(0).IsValid());
    auto materialWithScalar = channels[5];
    materialWithScalar.value = 1;
    CHECK(!materialWithScalar.IsValid());
    CHECK(F::Sample::TemperatureKelvin(0).IsValid());
    CHECK(!F::Sample::TemperatureKelvin(-0.001).IsValid());
    CHECK(F::Sample::PressurePascal(0).IsValid());
    CHECK(!F::Sample::PressurePascal(-1).IsValid());
    CHECK(!F::Sample::PressurePascal(nan).IsValid());
    CHECK(F::Sample::MoistureMassFraction(0).IsValid());
    CHECK(F::Sample::MoistureMassFraction(1).IsValid());
    CHECK(!F::Sample::MoistureMassFraction(-0.00001).IsValid());
    CHECK(!F::Sample::MoistureMassFraction(1.00001).IsValid());
    CHECK(!F::Sample::EmissionCoefficient(-1).IsValid());
    CHECK(!F::Sample::EmissionCoefficient(inf).IsValid());
    CHECK(!F::Sample::ExtinctionPerMetre(-0.1).IsValid());
    CHECK(!F::Sample::ExtinctionPerMetre(inf).IsValid());
    CHECK((!F::Sample{0, 0, F::FieldKind::Velocity, F::DistanceQuality::None}.IsValid()));

    const auto v = F::VectorSample::Vector({-2, 0, 3});
    const auto speed = F::VectorSample::VelocityMetresPerSecond({-0.5, 9, 0});
    CHECK(v.IsValid() && v.kind == F::FieldKind::Vector && v.value.x == -2 && v.value.z == 3);
    CHECK(speed.IsValid() && speed.kind == F::FieldKind::Velocity && speed.value.x == -0.5 && speed.value.y == 9);
    CHECK(!F::VectorSample{}.IsValid());
    CHECK(!F::VectorSample::VelocityMetresPerSecond({0, 0, nan}).IsValid());
    CHECK(!F::VectorSample::Vector({inf, 1, 1}).IsValid());
    CHECK((!F::VectorSample{{}, F::FieldKind::Extinction}.IsValid()));

    // A lapse-rate field keeps its physical unit/distance contract and evaluates
    // relative to a double origin; unsupported or out-of-range values fail.
    const F::Vec3 origin{1e12, -1e12, 0};
    const F::AffineScalarField temperature{origin, F::Sample::TemperatureKelvin(280), {0, -0.125, 1.0}};
    const auto t = temperature.SampleAt({origin.x, origin.y + 10, 2});
    CHECK(t.IsValid() && t.kind == F::FieldKind::Temperature && t.value == 280.75);
    CHECK(!temperature.SampleAt({origin.x, origin.y + 3000, 2}).IsValid());
    CHECK(!temperature.SampleAt({inf, 0, 0}).IsValid());
    const F::AffineScalarField specificHumidity{{}, F::Sample::MoistureMassFraction(0.75), {0.5, 0, 0}};
    CHECK(specificHumidity.SampleAt({0.5, 0, 0}).value == 1.0);
    CHECK(!specificHumidity.SampleAt({1.0, 0, 0}).IsValid());
    const F::AffineScalarField categorical{{}, F::Sample::Material(4), {1, 0, 0}};
    CHECK(!categorical.SampleAt({1, 0, 0}).IsValid());
    const F::AffineScalarField distance{{}, F::Sphere({}, {}, 1), {1, 0, 0}};
    CHECK(!distance.SampleAt({1, 0, 0}).IsValid());
    const F::AffineScalarField badGradient{{}, F::Sample::Scalar(1), {0, inf, 0}};
    CHECK(!badGradient.SampleAt({1, 0, 0}).IsValid());
    const F::AffineScalarField overflowing{{}, F::Sample::Scalar(1), {huge, 0, 0}};
    CHECK(!overflowing.SampleAt({2, 0, 0}).IsValid());

    // v(p) = translation + angularVelocity cross (p - origin).
    const F::RigidFlowField rotation{origin, {1, 2, 3}, {0, 0, 0.5}};
    const auto center = rotation.SampleAt(origin);
    CHECK(center.IsValid() && center.value.x == 1 && center.value.y == 2 && center.value.z == 3);
    const auto sweep = rotation.SampleAt({origin.x + 4, origin.y - 6, 9});
    CHECK(sweep.IsValid() && sweep.kind == F::FieldKind::Velocity);
    CHECK(sweep.value.x == 4 && sweep.value.y == 4 && sweep.value.z == 3);
    CHECK(!rotation.SampleAt({nan, origin.y, 9}).IsValid());
    const F::RigidFlowField badFlow{{}, {}, {0, nan, 0}};
    CHECK(!badFlow.SampleAt({1, 0, 0}).IsValid());
    const F::RigidFlowField overflowFlow{{}, {}, {huge, 0, 0}};
    CHECK(!overflowFlow.SampleAt({0, 2, 0}).IsValid());

    std::printf("physical_fields: %u checks passed\n", checks);
}
