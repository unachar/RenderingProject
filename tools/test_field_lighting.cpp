#include "../source/rendering/field/fieldlighting.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>

namespace U = UnifiedField;
namespace F = U::FieldLighting;
namespace T = U::FieldTrace;

namespace
{
    unsigned checks = 0;
    void Check(bool condition, int line)
    {
        ++checks;
        if (!condition)
        {
            std::fprintf(stderr, "field_lighting: failure at line %d\n", line);
            std::exit(EXIT_FAILURE);
        }
    }
#define CHECK(x) Check((x), __LINE__)

    constexpr T::Bounds Domain{{-16,-16,-16}, {16,16,16}};
    constexpr F::Receiver Surface{{}, {0,3,0}};
    constexpr F::Rectangle Rect{{0,10,0}, {4,0,0}, {0,0,4}, 12, 12};

    bool RayIntersectsSphere(U::Vec3 target, const F::Options& options, U::Vec3 centre, double radius)
    {
        const U::Vec3 p{0, options.normalOffset, 0};
        const U::Vec3 d{target.x-p.x, target.y-p.y, target.z-p.z};
        const U::Vec3 r{centre.x-p.x, centre.y-p.y, centre.z-p.z};
        const double len = std::hypot(d.x,d.y,d.z);
        const double projected = (r.x*d.x+r.y*d.y+r.z*d.z)/len;
        const double delta = radius*radius - (r.x*r.x+r.y*r.y+r.z*r.z-projected*projected);
        return delta > 0 && projected-std::sqrt(delta) > 0 && projected-std::sqrt(delta) < len;
    }

    void AreaShadow()
    {
        const F::Options options;
        F::Result result;
        double last = 2.;
        const U::Vec3 centre{.17, 5, -.11};
        for (double radius : {.09, .62, 1.25, 1.9, 3.0})
        {
            unsigned calls = 0, visible = 0;
            for (unsigned y = 0; y < Rect.rows; ++y)
                for (unsigned x = 0; x < Rect.columns; ++x)
                    if (!RayIntersectsSphere({4 * (2*(x+.5)/Rect.columns - 1), 10, 4*(2*(y+.5)/Rect.rows - 1)},
                                             options, centre, radius))
                        ++visible;
            const auto field = [&](U::Vec3 p) { ++calls; return U::Sphere(p, centre, radius); };
            CHECK(F::RectangleVisibility(Surface, Rect, Domain, field, options, result) == F::Status::Ok);
            CHECK(result.visibility == double(visible) / (Rect.columns*Rect.rows));
            CHECK(result.visibility < last);
            CHECK(result.raysTraced == Rect.rows * Rect.columns && result.fieldEvaluations == calls);
            last = result.visibility;
        }
        CHECK(last == 0.);
        const auto behind = [](U::Vec3 p){return U::Sphere(p, {0,12,0}, .25);};
        CHECK(F::RectangleVisibility(Surface, Rect, Domain, behind, options, result) == F::Status::Ok);
        CHECK(result.visibility == 1.);
        auto below = Rect;
        below.center.y = -2.;
        CHECK(F::RectangleVisibility(Surface, below, Domain, behind, options, result) == F::Status::Ok);
        CHECK(result.visibility == 0. && result.raysTraced == 0);
    }

    U::Sample Ground(U::Vec3 p) { return {p.y, 0, U::FieldKind::SignedSurface, U::DistanceQuality::Exact}; }
    U::Sample Roof(U::Vec3 p) { return Ground({0,2.-p.y,0}); }

    void AmbientVisibility()
    {
        constexpr F::Hemisphere shallow{1., 64}, deep{4., 64};
        F::Result open, underRoof, noContact;
        CHECK(F::HemisphereVisibility(Surface, deep, Domain, Ground, {}, open) == F::Status::Ok);
        CHECK(open.visibility == 1. && open.raysTraced == 64);
        CHECK(F::HemisphereVisibility(Surface, shallow, Domain, Roof, {}, noContact) == F::Status::Ok);
        CHECK(noContact.visibility == 1.);
        CHECK(F::HemisphereVisibility(Surface, deep, Domain, Roof, {}, underRoof) == F::Status::Ok);
        // Cosine-weighted samples have mu = sqrt(1-u), stratified in u.
        // A roof at y=2 with a range of 4 blocks mu >= 0.5: 3/4 of the cosine integral.
        CHECK(underRoof.visibility == .25 && underRoof.raysTraced == 64);
        F::Result repeated;
        CHECK(F::HemisphereVisibility(Surface, deep, Domain, Roof, {}, repeated) == F::Status::Ok);
        CHECK(repeated.visibility == underRoof.visibility && repeated.fieldEvaluations == underRoof.fieldEvaluations);
    }

    void FailureIsNotOcclusion()
    {
        F::Result result{.375, 12, 34};
        F::Options limits;
        const auto invalid = [](U::Vec3){return U::Sample::Scalar(10);};
        CHECK(F::RectangleVisibility(Surface, Rect, Domain, invalid, limits, result) == F::Status::InvalidSample);
        bool hadEarlierClearPath = false, laterInvalid = false;
        const auto mixed = [&](U::Vec3 p)
        {
            if (p.x < 0 && p.y > 9.9)
                hadEarlierClearPath = true;
            if (p.x > 0 && p.y > .2)
            {
                laterInvalid = true;
                return U::Sample::Scalar(10);
            }
            return Ground(p);
        };
        CHECK(F::RectangleVisibility(Surface, Rect, Domain, mixed, limits, result) == F::Status::InvalidSample);
        CHECK(hadEarlierClearPath && laterInvalid && result.visibility == .375 && result.raysTraced == 12);
        const auto plateau = [](U::Vec3){return U::Sample::SignedBound(0);};
        CHECK(F::RectangleVisibility(Surface, Rect, Domain, plateau, limits, result) == F::Status::Indeterminate);
        CHECK(F::RectangleVisibility(F::Receiver{{0,-.1,0},{0,1,0}}, Rect, Domain, Ground, limits, result) == F::Status::Indeterminate);
        limits.maxStepsPerRay = 1;
        CHECK(F::HemisphereVisibility(Surface, {4.,64}, Domain, Ground, limits, result) == F::Status::Indeterminate);
        limits = {};
        limits.maxRays = Rect.rows * Rect.columns - 1;
        size_t calls = 0;
        const auto count = [&](U::Vec3 p){++calls; return Ground(p);};
        CHECK(F::RectangleVisibility(Surface, Rect, Domain, count, limits, result) == F::Status::BudgetExceeded);
        CHECK(calls == 0);
        limits = {};
        limits.maxEvaluations = 5;
        CHECK(F::HemisphereVisibility(Surface, {4.,64}, Domain, count, limits, result) == F::Status::BudgetExceeded);
        CHECK(calls == 5);
        limits = {};
        limits.normalOffset = limits.hitTolerance;
        CHECK(F::HemisphereVisibility(Surface, {4.,64}, Domain, Ground, limits, result) == F::Status::InvalidInput);
        const double inf = std::numeric_limits<double>::infinity();
        CHECK(F::HemisphereVisibility(Surface, {inf,64}, Domain, Ground, {}, result) == F::Status::InvalidInput);
        CHECK(F::HemisphereVisibility(Surface, {4,0}, Domain, Ground, {}, result) == F::Status::InvalidInput);
        CHECK(F::HemisphereVisibility(F::Receiver{{},{}}, {4.,64}, Domain, Ground, {}, result) == F::Status::InvalidInput);
        CHECK(F::RectangleVisibility(Surface, F::Rectangle{{0,10,0},{0,0,1},{0,0,1},2,2}, Domain, Ground, {}, result) == F::Status::InvalidInput);
        CHECK(F::RectangleVisibility(Surface, Rect, {{0,0,0},{-1,-1,-1}}, Ground, {}, result) == F::Status::InvalidInput);
        CHECK(result.visibility == .375 && result.raysTraced == 12 && result.fieldEvaluations == 34);
    }
}

int main()
{
    AreaShadow();
    AmbientVisibility();
    FailureIsNotOcclusion();
    std::printf("field_lighting: %u checks passed\n", checks);
}
