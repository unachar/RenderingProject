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

    std::printf("Field analytic shapes: %u checks passed.\n",checks);
}
