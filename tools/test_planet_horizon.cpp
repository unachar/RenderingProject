#include "../source/rendering/field/planethorizon.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <random>

namespace
{
    namespace H = UnifiedField::PlanetHorizon;
    namespace F = UnifiedField::PlanetFrame;
    using H::Visibility;
    using UnifiedField::Vec3;

    unsigned checks = 0;
    void Check(bool value, int line)
    {
        ++checks;
        if (!value)
        {
            std::fprintf(stderr, "planet_horizon: check at line %d failed\n", line);
            std::exit(1);
        }
    }
#define CHECK(value) Check((value), __LINE__)

    Vec3 Add(Vec3 a, Vec3 b) { return {a.x+b.x,a.y+b.y,a.z+b.z}; }
    Vec3 Mul(Vec3 a, double s) { return {a.x*s,a.y*s,a.z*s}; }
    Vec3 Cross(Vec3 a, Vec3 b) { return {a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x}; }
    Vec3 Normal(Vec3 a) { return Mul(a, 1.0 / std::hypot(a.x, a.y, a.z)); }

    bool BlocksPoint(Vec3 camera, Vec3 point, double radius)
    {
        // Independent analytic ray/sphere test with extended precision.
        const long double x = static_cast<long double>(point.x) - camera.x;
        const long double y = static_cast<long double>(point.y) - camera.y;
        const long double z = static_cast<long double>(point.z) - camera.z;
        const long double length = std::hypot(x, y, z);
        const long double ux = x / length, uy = y / length, uz = z / length;
        const long double ax = camera.x, ay = camera.y, az = camera.z;
        const long double along = -(ax * ux + ay * uy + az * uz);
        const long double perpendicular = std::hypot(ay * uz - az * uy, az * ux - ax * uz, ax * uy - ay * ux);
        if (!(perpendicular < radius))
            return false;
        const long double near = along - std::sqrt((radius - perpendicular) * (radius + perpendicular));
        return near > 0.0L && near < length;
    }

    void TargetedCases()
    {
        constexpr double r = 6371000.0;
        constexpr Vec3 c{2 * r, 0, 0};
        CHECK(H::Classify(c, {-r, 0, 0}, r, r * .1) == Visibility::Occluded);
        CHECK(H::Classify(c, {3 * r, 0, 0}, r, r * .1) == Visibility::Keep);
        CHECK(H::Classify(c, {r * .9, 0, 0}, r, 0.0) == Visibility::Keep);
        CHECK(H::Classify(c, {-r, 1.5 * r, 0}, r, .1 * r) == Visibility::Occluded);
        CHECK(H::Classify(c, {-r, 1.5 * r, 0}, r, .3 * r) == Visibility::Keep);
        CHECK(H::Classify(c, {-r, 0, 0}, r, 2.0 * r) == Visibility::Keep);
        CHECK(H::Classify({r * .5, 0, 0}, {-r, 0, 0}, r, 0.0) == Visibility::Keep);
        CHECK(H::Classify({r, 0, 0}, {-r, 0, 0}, r, 0.0) == Visibility::Keep);
        CHECK(H::Classify({std::nextafter(r, 2 * r), 0, 0}, {-r, 0, 0}, r, 0.0) == Visibility::Keep);

        const double ring = r * .5;
        const double rim = std::sqrt(r * r - ring * ring);
        CHECK(H::Classify(c, {ring, rim, 0}, r, 0.0) == Visibility::Keep);
        // Centre is behind the tangent plane and inside the cone, but a
        // large enough bound extends in front of that plane.
        CHECK(H::Classify(c, {ring - 0.05 * r, 0, 0}, r, 0.01 * r) == Visibility::Occluded);
        CHECK(H::Classify(c, {ring - 0.05 * r, 0, 0}, r, 0.1 * r) == Visibility::Keep);
        CHECK(H::Classify(c, {ring - 1.e-8, rim - 1.e-8, 0}, r, 0.0) == Visibility::Keep);
        const double side = std::sqrt(3.0) * r;
        CHECK(H::Classify(c, {-r, std::nextafter(side, 0.0), 0}, r, 0.0) == Visibility::Keep);
        CHECK(H::Classify(c, {-r, side - 100.0, 0}, r, 10.0) == Visibility::Occluded);
        CHECK(H::Classify(c, {-r, side + 10.0, 0}, r, 0.0) == Visibility::Keep);
        CHECK(H::Classify(c, {-r, 0, 0}, r, -1.0) == Visibility::Keep);
        CHECK(H::Classify(c, {-r, 0, 0}, 0.0, 0.0) == Visibility::Keep);
        const double bad = std::numeric_limits<double>::quiet_NaN();
        CHECK(H::Classify(c, {-r, bad, 0}, r, 0.0) == Visibility::Keep);
        const double huge = (std::numeric_limits<double>::max)();
        CHECK(H::Classify({huge, huge, huge}, {-r, 0, 0}, r, 0.0) == Visibility::Keep);
        // Normalizing first prevents overflow/underflow of dot products;
        // equivalent geometries must agree even far outside metre scales.
        for (double scale : {0x1p-700, 0x1p700})
        {
            CHECK(H::Classify(Mul(c, scale), {-r * scale, 0, 0}, r * scale, 0.1 * r * scale)
                  == Visibility::Occluded);
            CHECK(H::Classify(Mul(c, scale), {-r * scale, 1.5 * r * scale, 0}, r * scale, 0.3 * r * scale)
                  == Visibility::Keep);
        }
    }

    void SampledVisibility()
    {
        constexpr double r = 6371000.0;
        std::mt19937 rng(1043u);
        std::uniform_real_distribution<double> distribution(-1.0, 1.0);
        const Vec3 angles[] = {{1, 0, 0}, {-3, 2, 7}, {1, -1, 1}};
        for (double distance : {r + 3.125, 2.25 * r, 384400000.0, 1.e15})
        {
            unsigned culled = 0, kept = 0;
            for (Vec3 axis : angles)
            {
                axis = Normal(axis);
                const Vec3 u = Normal(Cross(axis, {0, 1, 0}));
                const Vec3 v = Cross(axis, u);
                const Vec3 camera = Mul(axis, distance);
                for (int i = 0; i < 240; ++i)
                {
                    const Vec3 point = Add(Mul(axis, r * distribution(rng) * 2.5),
                                           Add(Mul(u, r * distribution(rng) * 2.0), Mul(v, r * distribution(rng) * 2.0)));
                    const double radius = r * (distribution(rng) + 1.0) * .16;
                    if (H::Classify(camera, point, r, radius) == Visibility::Keep)
                    {
                        ++kept;
                        continue;
                    }
                    ++culled;
                    CHECK(BlocksPoint(camera, point, r));
                    for (unsigned n = 0; n < 90; ++n)
                    {
                        const double y = 1.0 - 2.0 * (n + .5) / 90;
                        const double a = 2.39996322972865332 * n;
                        const double xz = std::sqrt(1.0 - y*y);
                        const Vec3 onBound = Add(point, Mul({xz*std::cos(a),y,xz*std::sin(a)}, radius));
                        CHECK(BlocksPoint(camera, onBound, r));
                    }
                }
            }
            CHECK(culled > 12 && kept > 100);
            std::printf("horizon d=%.9g m: %u culled, %u kept (independent ray checks)\n", distance, culled, kept);
        }
    }

    void OddWorldOrigin()
    {
        constexpr auto k = std::int64_t{1} << 51;
        constexpr double r = 6371000.0;
        constexpr F::Position centre{{k, -k, k}, {0.015, -0.031, 0.012}};
        constexpr F::Position camera{{k + 2 * 6371000 * 8, -k, k}, {0.031, -0.042, 0.018}};
        constexpr F::Position target{{k - 6371000 * 8, -k, k}, {-0.04, -0.035, 0.021}};
        CHECK(H::Classify({0.125}, camera, centre, target, r, 0.25 * r) == Visibility::Occluded);
        CHECK(H::Classify({0.125}, centre, centre, target, r, 0.25 * r) == Visibility::Keep);
        CHECK(H::Classify({0.0}, camera, centre, target, r, 0.25 * r) == Visibility::Keep);
        Vec3 cameraRelative, targetRelative;
        CHECK(F::Difference({0.125}, camera, centre, cameraRelative) == F::Status::Ok);
        CHECK(F::Difference({0.125}, target, centre, targetRelative) == F::Status::Ok);
        for (double dz : {-1.0, 0.0, 1.0})
            CHECK(BlocksPoint(cameraRelative, Add(targetRelative, {0, 0, dz * .25 * r}), r));
    }
}

int main()
{
    TargetedCases();
    SampledVisibility();
    OddWorldOrigin();
    std::printf("planet_horizon: %u checks passed\n", checks);
}
