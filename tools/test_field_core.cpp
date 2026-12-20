#include "../source/rendering/field/fieldcore.h"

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
        std::fprintf(stderr, "field_core: failure at line %d\n", line);
        std::exit(1);
    }
}
#define CHECK(condition) Check((condition), __LINE__)

int main()
{
    const F::Vec3 origin{};
    const F::Vec3 center{1.0e12, -2.0e12, 3.0e12};
    const auto sphere = F::Sphere(center, center, 2.0, 17);
    CHECK(sphere.IsValid() && sphere.kind == F::FieldKind::SignedSurface);
    CHECK(sphere.value == -2.0 && sphere.material == 17 && sphere.quality == F::DistanceQuality::Exact);
    CHECK(F::Sphere({center.x, center.y + 2.0, center.z}, center, 2.0).value == 0.0);
    CHECK(F::Sphere({center.x + 2.125, center.y, center.z}, center, 2.0).value == 0.125);
    CHECK(F::Box(center, center, {1.0, 2.0, 3.0}, 9).value == -1.0);
    CHECK(F::Box({2, 2, 1}, origin, {2, 2, 3}, 9).value == 0.0);
    CHECK(F::Box({4, 6, 3}, origin, {1, 2, 3}, 9).value == 5.0);
    CHECK(F::Torus(origin, origin, 3.0, 1.0, 6).value == 2.0);
    CHECK(F::Torus({0, 0, 3}, origin, 3.0, 1.0, 6).value == -1.0);
    CHECK(F::Torus({3, 1, 0}, origin, 3.0, 1.0, 6).value == 0.0);

    const auto left = F::Sphere(origin, {-1, 0, 0}, 2.0, 10);
    const auto right = F::Sphere(origin, {1, 0, 0}, 2.0, 11);
    const auto either = F::Union(left, right);
    CHECK(either.value == -1.0 && either.material == 10);
    // The nearest boundary of this union lies sqrt(3) away; |min| is only a lower bound.
    CHECK(either.quality == F::DistanceQuality::Conservative);
    CHECK(F::Intersection(left, right).material == 10);
    CHECK(F::Intersection(left, right).quality == F::DistanceQuality::Conservative);
    const auto drilled = F::Difference(F::Sphere({0.25, 0, 0}, origin, 3, 21),
                                       F::Sphere({0.25, 0, 0}, origin, 1, 22));
    CHECK(drilled.value == 0.75 && drilled.material == 22);
    double step = -1;
    CHECK(drilled.ExteriorStepBound(step) && step == 0.75);
    CHECK(!sphere.ExteriorStepBound(step));
    const auto unc = F::Sample::Implicit(4.0, 12);
    CHECK(unc.IsValid() && !unc.ExteriorStepBound(step));
    CHECK(F::Union(unc, left).quality == F::DistanceQuality::None);
    CHECK(F::Intersection(unc, left).quality == F::DistanceQuality::None);
    CHECK(F::Difference(left, unc).quality == F::DistanceQuality::None);
    const auto ud = F::Sample::Unsigned(2.5, F::DistanceQuality::Exact);
    CHECK(ud.ExteriorStepBound(step) && step == 2.5);
    const auto estimate = F::Sample::Unsigned(0.125, F::DistanceQuality::None);
    CHECK(estimate.IsValid() && !estimate.ExteriorStepBound(step));
    const auto scaled = F::Sample::SignedBound(0.001 * F::Sphere({11, 0, 0}, origin, 1).value);
    CHECK(scaled.IsValid() && scaled.quality == F::DistanceQuality::Conservative);
    CHECK(scaled.ExteriorStepBound(step) && step == 0.01); // Surface is still ten units away.
    CHECK(!F::Sample::Unsigned(-1, F::DistanceQuality::Exact).IsValid());
    CHECK(!F::Union(ud, sphere).IsValid());
    CHECK(!F::Sample::Density(0.25).ExteriorStepBound(step));
    CHECK(!F::Sample::Density(-0.25).IsValid());
    CHECK(F::Sample::Scalar(-15).IsValid());
    CHECK(!F::Sample::Scalar(-15).ExteriorStepBound(step));
    CHECK(!F::Intersection(sphere, F::Sample::Density(0.3)).IsValid());
    CHECK(!F::Difference(F::Sample::Scalar(0.3), sphere).IsValid());

    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double inf = std::numeric_limits<double>::infinity();
    const double max = (std::numeric_limits<double>::max)();
    CHECK(!F::Sample{}.IsValid());
    CHECK(!F::Sphere({inf, 0, 0}, origin, 3).IsValid());
    CHECK(!F::Sphere(origin, {0, nan, 0}, 3).IsValid());
    CHECK(!F::Sphere(origin, origin, 0).IsValid());
    CHECK(!F::Box(origin, origin, {1, -1, 1}).IsValid());
    CHECK(!F::Box(origin, origin, {1, inf, 1}).IsValid());
    CHECK(!F::Torus(origin, origin, 0.5, 1.0).IsValid());
    CHECK(!F::Torus(origin, origin, 1.0, nan).IsValid());
    CHECK(!F::Sphere({max, 0, 0}, {-max, 0, 0}, 1).IsValid());
    CHECK(!F::Union(F::Sample{}, sphere).IsValid());
    CHECK(!F::Difference(sphere, F::Sample{}).IsValid());

    // Deterministic lower-bound property (1-Lipschitz) for mixed sphere/box cuts.
    const auto evaluate = [&](double x) {
        const F::Vec3 p{x, 0.73, 0.17};
        return F::Difference(F::Union(F::Sphere(p, origin, 1.5, 2), F::Box(p, {2, 0, 0}, {1, 1, 2}, 3)),
                             F::Torus(p, {0.1, 0.2, 0.3}, 1.5, 0.3, 4));
    };
    auto previous = evaluate(-8.0);
    for (int i = 1; i <= 1024; ++i)
    {
        const auto current = evaluate(-8.0 + i / 64.0);
        CHECK(current.IsValid() && current.quality == F::DistanceQuality::Conservative);
        CHECK(std::abs(current.value - previous.value) <= 1.0 / 64.0 + 1e-12);
        previous = current;
    }
    std::printf("field_core: %u checks passed\n", checks);
}
