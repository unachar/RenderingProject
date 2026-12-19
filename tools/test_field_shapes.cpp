#include "rendering/field/fieldshapes.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>

using namespace UnifiedField;
namespace S = UnifiedField::Shapes;

static unsigned checks = 0;
static void Check(bool condition, int line)
{
    ++checks;
    if (!condition)
    {
        std::fprintf(stderr, "field shapes failure at line %d\n", line);
        std::exit(1);
    }
}
#define CHECK(x) Check((x), __LINE__)

static bool Exact(Sample sample, double distance, unsigned material = 19)
{
    return sample.IsValid() && sample.kind == FieldKind::SignedSurface &&
        sample.quality == DistanceQuality::Exact && sample.material == material &&
        std::abs(sample.value - distance) < 2e-12;
}

int main()
{
    constexpr Vec3 center{2,-3,4};
    const auto point = [&](Vec3 p) { return Vec3{p.x+center.x,p.y+center.y,p.z+center.z}; };
    const double n = std::numeric_limits<double>::quiet_NaN();
    CHECK(Exact(S::RoundedBox(center, center, {1,2,3}, .5, 19), -1.5));
    CHECK(Exact(S::RoundedBox(point({1.5,2.5,3}), center, {1,2,3}, .5, 19), std::sqrt(.5)-.5));
    CHECK(Exact(S::RoundedBox(point({1.5,0,0}), center, {1,2,3}, .5, 19), 0));
    CHECK(!S::RoundedBox({}, {}, {0,1,1}, .5).IsValid());
    CHECK(!S::RoundedBox({}, {}, {1,1,1}, -1).IsValid());

    CHECK(Exact(S::Capsule({1,1,0}, {}, {0,2,0}, .5, 19), .5));
    CHECK(Exact(S::Capsule({0,2.25,0}, {}, {0,2,0}, .5, 19), -.25));
    CHECK(Exact(S::Capsule({0,1,0}, {}, {0,2,0}, .5, 19), -.5));
    CHECK(Exact(S::Capsule(point({0,2,0}), center, center, .5, 19), 1.5));
    CHECK(Exact(S::Capsule({1,0,0}, {0,0,0}, {2,2,0}, .5, 19), std::sqrt(.5)-.5));
    CHECK(!S::Capsule({}, {}, {0,n,0}, 1).IsValid());

    CHECK(Exact(S::CylinderY(center, center, 3, 1, 19), -1));
    CHECK(Exact(S::CylinderY(point({4,0,0}), center, 3, 1, 19), 1));
    CHECK(Exact(S::CylinderY(point({4,2,0}), center, 3, 1, 19), std::sqrt(2.0)));
    CHECK(Exact(S::CylinderY(point({3,1,0}), center, 3, 1, 19), 0));
    CHECK(!S::CylinderY({}, {}, 0, 1).IsValid());

    CHECK(Exact(S::CappedConeY(center, center, 1, 1, 1, 19), -1));
    CHECK(Exact(S::CappedConeY(point({0,1,0}), center, 1, 1, 0, 19), 0));
    CHECK(Exact(S::CappedConeY(point({0,2,0}), center, 1, 1, 0, 19), 1));
    CHECK(Exact(S::CappedConeY(point({.5,0,0}), center, 1, 1, 0, 19), 0));
    CHECK(Exact(S::CappedConeY(center, center, 1, 1, 0, 19), -1/std::sqrt(5.0)));
    CHECK(Exact(S::CappedConeY(point({0,-1,0}), center, 1, 0, 2, 19), 0));
    CHECK(!S::CappedConeY({}, {}, 1, 0, 0).IsValid());

    CHECK(Exact(S::Plane(point({2,-1,0}), center, {3,4,0}, 19), .4));
    CHECK(Exact(S::Plane(point({0,-3,0}), center, {0,1e300,0}, 19), -3));
    CHECK(!S::Plane({}, {}, {}).IsValid());
    CHECK(Exact(S::Ellipsoid(point({4,0,0}), center, {3,3,3}, 19), 1));
    auto e=S::Ellipsoid(point({6,0,0}), center, {3,2,1}, 19);
    CHECK(e.IsValid() && e.quality == DistanceQuality::Conservative && e.material==19 && e.value==1);
    CHECK(S::Ellipsoid(center, center, {3,2,1}).value == -1);
    CHECK(!S::Ellipsoid({}, {}, {3,0,1}).IsValid());

    auto g=S::Gyroid(center, center, 2, 0, 19);
    double step = -1;
    CHECK(g.IsValid() && g.quality==DistanceQuality::None && g.material==19 && g.value==0);
    CHECK(!g.ExteriorStepBound(step) && step==-1);
    CHECK(std::abs(S::Gyroid(point({.4,0,0}),center,2,0).value-std::sin(.8))<2e-12);
    CHECK(!S::Gyroid({}, {}, 0, 0).IsValid());
    CHECK(!S::Gyroid({}, {}, 1, n).IsValid());

    // A cone with equal radii must reduce to the exact cylinder for interior,
    // cap, side and corner distances in every quadrant.
    for (int x=-12; x<=12; ++x)
    for (int y=-9; y<=9; ++y)
    for (int z=-4; z<=4; ++z)
    {
        const auto p=point({x*.25,y*.25,z*.5});
        CHECK(Exact(S::CappedConeY(p,center,1.5,2,2,19),
                    S::CylinderY(p,center,2,1.5).value));
    }

    const auto unit = [](Vec3 p) { return Sphere(p, {}, 1, 19); };
    CHECK(Exact(S::Scale({4,0,0}, {}, {2,2,2}, unit), 2));
    CHECK(Exact(S::Scale(point({4,0,0}), center, {2,2,2}, unit), 2));
    const auto scaled = S::Scale({4,0,0}, {}, {2,3,4}, unit);
    CHECK(scaled.IsValid() && scaled.value==2 && scaled.quality==DistanceQuality::Conservative);
    CHECK(S::Scale({1,0,0}, {}, {2,3,4}, unit).value == -1);
    CHECK(!S::Scale({}, {}, {-1,1,1}, unit).IsValid());
    CHECK(!S::Scale({}, {}, {1,1,1}, [](Vec3){ return Sample::Density(1); }).IsValid());

    const auto smooth = S::SmoothUnion(unit({1,0,0}), unit({0,1,0}), .8);
    CHECK(smooth.IsValid() && smooth.value==-.2 && smooth.quality==DistanceQuality::None &&
          !smooth.ExteriorStepBound(step));
    CHECK(S::SmoothUnion(unit({2,0,0}), unit({0,4,0}), .5).value==1);
    CHECK(S::SmoothUnion(unit({2,0,0}), unit({0,4,0}), 0).quality==DistanceQuality::Conservative);
    CHECK(!S::SmoothUnion(unit({}), unit({}), -1).IsValid());
    CHECK(S::SmoothIntersection(unit({1,0,0}), unit({0,1,0}), .8).value==.2);
    CHECK(S::SmoothDifference(unit({1,0,0}), unit({0,1,0}), .8).value==.2);
    CHECK(!S::SmoothDifference(unit({}), Sample::Density(1), .5).IsValid());

    CHECK(S::IsoShell(unit({1,0,0}), .2).value==-.2);
    CHECK(S::IsoShell(unit({0,0,0}), .2).value==.8);
    CHECK(S::IsoShell(unit({1,0,0}), .2).quality==DistanceQuality::Conservative);
    CHECK(S::IsoShell(Sample::SignedBound(.1), .2).quality==DistanceQuality::None);
    CHECK(S::Morph(unit({2,0,0}), unit({3,0,0}), .5).value==1.5);
    CHECK(S::Morph(unit({2,0,0}), unit({3,0,0}), .5).quality==DistanceQuality::None);
    CHECK(S::Morph(unit({2,0,0}), unit({3,0,0}), 1).value==2);
    CHECK(!S::Morph(unit({}), unit({}), n).IsValid());
    CHECK(S::Displace(unit({1,0,0}), .25).value==.25);
    CHECK(S::Displace(unit({1,0,0}), .25).quality==DistanceQuality::None);

    const auto positiveX = [](Vec3 p) { return S::Plane(p, {}, {1,0,0}, 19); };
    const double pi = std::acos(-1.0);
    const auto warp = S::Warp({1,0,0}, {-.5,0,0}, positiveX);
    CHECK(warp.IsValid() && warp.value==.5 && warp.quality==DistanceQuality::None);
    CHECK(!S::Warp({1,0,0}, {n,0,0}, positiveX).IsValid());
    const auto twisted = S::TwistY({0,1,1}, pi*.5, positiveX);
    CHECK(twisted.IsValid() && std::abs(twisted.value-1)<2e-12 && twisted.quality==DistanceQuality::None);
    CHECK(Exact(S::TwistY({2,1,1}, 0, positiveX), 2));
    CHECK(!S::TwistY({1,1,1}, n, positiveX).IsValid());
    auto taper = S::TaperY({3,1,0}, .5, positiveX);
    CHECK(taper.IsValid() && taper.value==2 && taper.quality==DistanceQuality::None);
    CHECK(!S::TaperY({3,-2,0}, .5, positiveX).IsValid());
    const auto bent = S::BendXY({std::sqrt(2.0), 2-std::sqrt(2.0), 0}, 2, 1, positiveX);
    CHECK(bent.IsValid() && std::abs(bent.value-pi*.5)<2e-12 && bent.quality==DistanceQuality::None);
    CHECK(!S::BendXY({0,2,0}, 2, 1, positiveX).IsValid()); // Chart axis has no unique inverse.
    CHECK(!S::BendXY({0,4,0}, 2, 1, positiveX).IsValid()); // Beyond the declared arc.
    CHECK(S::RepeatCentered({.25,0,0}, {2,2,2}, positiveX).value==.25);
    CHECK(S::RepeatCentered({2.25,0,0}, {2,2,2}, positiveX).value==.25);
    CHECK(S::RepeatCentered({-1.75,0,0}, {2,2,2}, positiveX).value==.25);
    CHECK(S::RepeatCentered({1,0,0}, {2,2,2}, positiveX).value==-1);
    CHECK(!S::RepeatCentered({1,0,0}, {0,2,2}, positiveX).IsValid());

    std::printf("Field analytic shapes: %u checks passed.\n",checks);
}
