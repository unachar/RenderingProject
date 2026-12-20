#include "rendering/field/fieldtrace.h"
#include "rendering/field/fieldshapes.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>

namespace T = UnifiedField::FieldTrace;
using UnifiedField::Vec3;
using UnifiedField::Sample;

static unsigned checks = 0;
static void Check(bool ok, const char* why)
{
    ++checks;
    if (!ok)
    {
        std::fprintf(stderr, "%s\n", why);
        std::exit(EXIT_FAILURE);
    }
}

int main()
{
    using namespace UnifiedField;
    const T::Bounds box{{-2,-2,-2},{2,2,2}};
    const auto sphere = [](Vec3 p) { return Sphere(p, {}, 1.0, 17); };
    auto hit = T::Trace({{-3,0,0},{2,0,0}}, box, sphere);
    Check(hit.status == T::Status::Hit && std::abs(hit.distance - 2.0) < 1e-5, "forward sphere");
    Check(hit.kind == T::HitKind::ExactProximity && hit.material == 17 && hit.hasNormal && hit.normal.x < -0.9999,
          "forward sphere attributes");
    hit = T::Trace({{0,0,0},{1,0,0}}, box, sphere);
    Check(hit.status == T::Status::Hit && std::abs(hit.distance - 1.0) < 1e-5 && hit.normal.x > .9999,
          "interior sphere exit");
    hit = T::Trace({{-1,0,0},{1,0,0}}, {{-1,0,0},{1,0,0}}, sphere);
    Check(hit.status == T::Status::Hit && hit.distance == 0 && !hit.hasNormal, "closed degenerate box and no gradient");

    unsigned calls = 0;
    auto counting = [&](Vec3 p) {
        ++calls;
        Check(p.x >= -2 && p.x <= 2 && p.y >= -2 && p.y <= 2 && p.z >= -2 && p.z <= 2,
              "no evaluation outside AABB");
        return sphere(p);
    };
    Check(T::Trace({{-3,3,0},{1,0,0}}, box, counting).status == T::Status::Miss && calls == 0, "parallel slab miss");
    Check(T::Trace({{-3,0,0},{-1,0,0}}, box, counting).status == T::Status::Miss && calls == 0, "box behind ray");
    Check(T::Trace({{-3,1.2,0},{1,0,0}}, box, counting).status == T::Status::Miss, "clear sphere miss");
    const auto optsFar = T::Options{0.0, 1.8};
    Check(T::Trace({{-3,0,0},{1,0,0}}, box, sphere, optsFar).status == T::Status::Miss, "distance cap");
    const auto optsNear = T::Options{2.2, 4.0};
    hit = T::Trace({{-3,0,0},{1,0,0}}, box, sphere, optsNear);
    Check(hit.status == T::Status::Hit && std::abs(hit.distance - 4.0) < 1e-5, "inner interval includes endpoint");

    T::Options options;
    options.maxSteps = 16384;
    options.hitTolerance = 1e-7;
    hit = T::Trace({{-3,1,0},{1,0,0}}, box, sphere, options);
    Check(hit.status == T::Status::Hit && std::abs(hit.distance - 3.0) < 0.0005, "tangent proximity");
    Check(T::Trace({{-3,1.001,0},{1,0,0}}, box, sphere, options).status == T::Status::Miss, "near tangent miss");
    options.maxSteps = 2;
    Check(T::Trace({{-3,1,0},{1,0,0}}, box, sphere, options).status == T::Status::StepBudget, "real budget exhaustion");
    options.maxSteps = 0;
    Check(T::Trace({{-3,0,0},{1,0,0}}, box, sphere, options).status == T::Status::Invalid, "zero budget");
    Check(T::Trace({{-3,0,0},{}}, box, sphere).status == T::Status::Invalid, "zero direction");
    const auto inf = std::numeric_limits<double>::infinity();
    Check(T::Trace({{-3,0,0},{inf,1,0}}, box, sphere).status == T::Status::Invalid, "invalid direction");
    Check(T::Trace({{-3,0,0},{1,0,0}}, {{2,0,0},{-2,2,2}}, sphere).status == T::Status::Invalid, "invalid bounds");
    Check(T::Trace({{-3,0,0},{1,0,0}}, box, [](Vec3){return Sample{};}).status == T::Status::Invalid, "invalid sample");
    Check(T::Trace({{-3,0,0},{1,0,0}}, box, [](Vec3){return Sample::Scalar(1);}).status == T::Status::Invalid,
          "scalar is not a distance");
    Check(T::Trace({{-3,0,0},{1,0,0}}, box, [](Vec3 p){return Sample::Implicit(p.x);}).status == T::Status::Invalid,
          "implicit is not a distance");
    Check(T::Trace({{-3,0,0},{1,0,0}}, box,
        [](Vec3){return Sample::SignedBound(1e-15);}).status == T::Status::StepBudget, "weak lower bound is not hit");
    Check(T::Trace({{-3,0,0},{1,0,0}}, box,
        [](Vec3){return Sample::SignedBound(0.0);}).status == T::Status::StepBudget, "zero lower bound is not hit");

    const auto shell = [](Vec3 p) {
        return Difference(Sphere(p, {}, 1.5, 1), Sphere(p, {}, .5, 2));
    };
    hit = T::Trace({{0,0,0},{1,0,0}}, box, shell);
    Check(hit.status == T::Status::Hit && hit.kind == T::HitKind::Bracket && std::abs(hit.distance - .5) < 1e-5,
          "CSG inner wall bracket");
    Check(hit.material == 2 && hit.hasNormal && hit.normal.x < -.9999, "cut material and outward normal");
    hit = T::Trace({{-3,0,0},{1,0,0}}, box, shell);
    Check(hit.status == T::Status::Hit && std::abs(hit.distance - 1.5) < 1e-5, "CSG front before other crossings");
    const auto general = [](Vec3 p) { return Sample::Implicit(p.x*p.x+p.y*p.y+p.z*p.z - 1.0); };
    hit = T::RefineBracket({{-3,0,0},{1,0,0}}, box, 1.25, 2.5, general);
    Check(hit.status == T::Status::Hit && hit.kind == T::HitKind::Bracket && std::abs(hit.distance - 2.0) < 1e-5,
          "explicit bracket does not use implicit scalar as step");
    Check(T::RefineBracket({{-3,0,0},{1,0,0}}, box, 1, 5, general).status == T::Status::Invalid,
          "same sign endpoints do not prove no root");
    Check(T::RefineBracket({{-3,0,0},{1,0,0}}, box, .1, 2.5, general).status == T::Status::Invalid,
          "bracket outside query bounds");

    const auto ellipse = [](Vec3 p) { return Shapes::Ellipsoid(p, {}, {1.4, .7, .5}, 29); };
    hit = T::Trace({{-3,0,0},{1,0,0}}, box, ellipse);
    Check(hit.status == T::Status::Hit && hit.kind == T::HitKind::Bracket && hit.material == 29 &&
          std::abs(hit.distance - 1.6) < 1e-5 && hit.hasNormal && hit.normal.x < -.9999, "conservative ellipsoid");
    Check(T::Trace({{-3,0,0},{1,0,0}}, box, [](Vec3 p){return Shapes::Gyroid(p, {}, 2.0, .1);}).status == T::Status::Invalid,
          "uncertified gyroid rejects safe stepping");
    constexpr double huge = 1.e16;
    Check(T::Trace({{huge-8,0,0},{1,0,0}}, {{huge-4,-2,-2},{huge+4,2,2}},
                  [](Vec3 p){return Sphere(p, {huge,0,0}, 1.0);}).status == T::Status::StepBudget,
          "unrepresentable world-space tolerance does not claim a hit");
    Check(T::Trace({{-3,0,0},{1.e300,0,0}}, box, sphere).status == T::Status::Hit, "huge finite direction");
    Check(T::Trace({{-3,0,0},{1.e-300,0,0}}, box, sphere).status == T::Status::Hit, "tiny finite direction");
    auto empty = [](Vec3) { return Sample::SignedBound(10.0); };
    Check(T::Trace({{-3,0,0},{1,0,0}}, box, empty).status == T::Status::Miss, "fully covered bounded empty interval");
    const auto unsignedSphere = [](Vec3 p) {
        return Sample::Unsigned(std::abs(std::hypot(p.x, p.y, p.z) - 1.0), DistanceQuality::Exact);
    };
    hit = T::Trace({{-3,0,0},{1,0,0}}, box, unsignedSphere);
    Check(hit.status == T::Status::Hit && !hit.hasNormal && std::abs(hit.distance - 2.0) < 1e-5,
          "unsigned distance has no outward normal contract");

    long double maxError = 0;
    for (int i = -95; i <= 95; ++i)
    {
        const double y = i / 100.0;
        const long double expected = 3.0L - std::sqrt(1.0L - static_cast<long double>(y) * y);
        hit = T::Trace({{-3,y,0},{100,0,0}}, box, sphere);
        Check(hit.status == T::Status::Hit, "analytic sphere sweep");
        const long double error = std::abs(hit.distance - expected);
        if (error > maxError)
            maxError = error;
    }
    unsigned directionalHits = 0, directionalMisses = 0;
    for (int iy = -20; iy <= 20; ++iy)
    {
        for (int iz = -20; iz <= 20; ++iz)
        {
            const double y = iy * .055, z = iz * .055;
            const double dy = (-y + .17) * .27, dz = (z + .23) * .19;
            const long double speed = std::sqrt(1.L + static_cast<long double>(dy)*dy + static_cast<long double>(dz)*dz);
            const long double halfB = (-3.L + static_cast<long double>(y)*dy + static_cast<long double>(z)*dz) / speed;
            const long double c = 8.L + static_cast<long double>(y)*y + static_cast<long double>(z)*z;
            const long double discriminant = halfB * halfB - c;
            if (std::abs(discriminant) < .05L)
                continue; // Avoid the separate proximity-vs-root tolerance policy at grazing incidence.
            hit = T::Trace({{-3,y,z},{1,dy,dz}}, box, sphere);
            if (discriminant < 0)
            {
                ++directionalMisses;
                Check(hit.status == T::Status::Miss, "independent non-axis-aligned miss");
            }
            else
            {
                ++directionalHits;
                Check(hit.status == T::Status::Hit, "independent non-axis-aligned hit");
                const long double expected = -halfB - std::sqrt(discriminant);
                const long double error = std::abs(hit.distance - expected);
                if (error > maxError) maxError = error;
            }
        }
    }
    Check(directionalHits > 100 && directionalMisses > 100 && maxError < 5e-6L, "analytic sphere error budget");
    std::printf("Field trace: %u checks; max ray-distance error vs long-double sphere %.9Lg\n", checks, maxError);
}
