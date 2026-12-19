#include "rendering/field/planetlod.h"
#include "rendering/field/planetframe.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>

namespace F = UnifiedField;
namespace L = F::PlanetLod;
static unsigned checks;
static void Check(bool condition, int line)
{
    ++checks;
    if (!condition)
    {
        std::fprintf(stderr, "planet_lod: failure at line %d\n", line);
        std::exit(EXIT_FAILURE);
    }
}
#define CHECK(condition) Check((condition), __LINE__)

int main()
{
    const double pi = std::acos(-1.0);
    const double inf = std::numeric_limits<double>::infinity();
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double max = (std::numeric_limits<double>::max)();
    using A = L::Action;
    using C = L::Cut;
    using P = L::Proximity;
    using S = L::Status;
    const L::Perspective lens{1000, pi * 0.5, 1};
    const L::Options policy{10, 0.2};
    A action = A::Merge;

    // Exact Schmitt thresholds: coarsening and refinement both hold at their
    // edge, and the caller's currently displayed state controls the dead band.
    CHECK(L::Decide(12, policy, C::Coarse, action) == S::Ok && action == A::Hold);
    CHECK(L::Decide(std::nextafter(12.0, inf), policy, C::Coarse, action) == S::Ok && action == A::Split);
    CHECK(L::Decide(12, policy, C::Refined, action) == S::Ok && action == A::Hold);
    CHECK(L::Decide(8, policy, C::Refined, action) == S::Ok && action == A::Hold);
    CHECK(L::Decide(std::nextafter(8.0, 0.0), policy, C::Refined, action) == S::Ok && action == A::Merge);
    CHECK(L::Decide(8, policy, C::Coarse, action) == S::Ok && action == A::Hold);
    CHECK(L::Decide(10, {10, 0}, C::Coarse, action) == S::Ok && action == A::Hold);
    CHECK(L::Decide(10, {10, 0}, C::Refined, action) == S::Ok && action == A::Hold);
    for (const double noisy : {9.8, 10.1, 10.4, 9.1, 11.9, 8.1})
    {
        CHECK(L::Decide(noisy, policy, C::Coarse, action) == S::Ok && action == A::Hold);
        CHECK(L::Decide(noisy, policy, C::Refined, action) == S::Ok && action == A::Hold);
    }

    L::Result result;
    const L::Aabb inMiddle{{50, -2, -3}, {55, 2, 3}};
    CHECK(L::Evaluate(inMiddle, {}, 1, lens, policy, C::Coarse, result) == S::Ok);
    CHECK(result.nearestMetres == 50 && result.nearestLowerMetres == 50 && result.proximity == P::Outside);
    CHECK(std::abs(result.projectedPixels - 10) < 1e-12 && result.action == A::Hold);
    CHECK(L::Evaluate(inMiddle, {25, 0, 0}, 1, lens, policy, C::Coarse, result) == S::Ok);
    CHECK(std::abs(result.projectedPixels - 20) < 1e-12 && result.action == A::Split);
    CHECK(L::Evaluate(inMiddle, {-50, 0, 0}, 1, lens, policy, C::Refined, result) == S::Ok);
    CHECK(std::abs(result.projectedPixels - 5) < 1e-12 && result.action == A::Merge);
    CHECK(L::Evaluate(inMiddle, {}, 1, {2000, lens.verticalFovRadians, 1}, policy, C::Coarse, result) == S::Ok);
    CHECK(std::abs(result.projectedPixels - 20) < 1e-12 && result.action == A::Split);
    CHECK(L::Evaluate(inMiddle, {}, 1, {1000, pi / 3.0, 1}, policy, C::Coarse, result) == S::Ok);
    CHECK(std::abs(result.projectedPixels - 10 * std::sqrt(3.0)) < 1e-12 && result.action == A::Split);
    CHECK(L::Evaluate(inMiddle, {}, 1, {1000, 2 * pi / 3.0, 1}, policy, C::Refined, result) == S::Ok);
    CHECK(std::abs(result.projectedPixels - 10 / std::sqrt(3.0)) < 1e-12 && result.action == A::Merge);

    const L::Aabb negative{{-30, -40, -10}, {-10, -20, 20}};
    CHECK(L::Evaluate(negative, {-35, -52, 30}, 1, lens, policy, C::Refined, result) == S::Ok);
    CHECK(result.nearestPoint.x == -30 && result.nearestPoint.y == -40 && result.nearestPoint.z == 20);
    const long double trueDistance = std::sqrt(269.0L);
    CHECK(std::abs(result.nearestMetres - static_cast<double>(trueDistance)) < 1e-12);
    CHECK(result.nearestLowerMetres <= trueDistance && result.nearestLowerMetres > trueDistance - 1e-12);
    CHECK(L::Evaluate(negative, {-20, -30, 0}, 0.001, lens, policy, C::Coarse, result) == S::Ok);
    CHECK(result.nearestMetres == 0 && result.proximity == P::Inside && result.action == A::Split);
    CHECK(std::isinf(result.projectedPixels) && result.nearestPoint.x == -20);
    CHECK(L::Evaluate(negative, negative.max, 1, lens, policy, C::Refined, result) == S::Ok);
    CHECK(result.proximity == P::Inside && result.action == A::Hold);

    const L::Aabb near{{1, -1, -1}, {2, 1, 1}};
    CHECK(L::Evaluate(near, {}, 0.001, lens, policy, C::Coarse, result) == S::Ok);
    CHECK(result.proximity == P::NearPlane && result.nearestMetres == 1 && result.action == A::Split);
    CHECK(L::Evaluate(near, {}, 0, lens, policy, C::Refined, result) == S::Ok);
    CHECK(result.proximity == P::NearPlane && result.projectedPixels == 0 && result.action == A::Merge);

    // Finite geometry at a huge scale must not overflow the projection
    // intermediate (errorMetres * viewportHeight) or the squared distance.
    const L::Aabb huge{{5e307, -1e307, -1e307}, {6e307, 1e307, 1e307}};
    CHECK(L::Evaluate(huge, {}, 1e308, lens, policy, C::Coarse, result) == S::Ok);
    CHECK(result.proximity == P::Outside && result.nearestMetres == 5e307);
    CHECK(std::abs(result.projectedPixels - 1000) < 1e-11 && result.action == A::Split);
    const L::Aabb hugeDiagonal{{3e200, 4e200, 0}, {4e200, 6e200, 0}};
    CHECK(L::Evaluate(hugeDiagonal, {}, 1e200, lens, policy, C::Coarse, result) == S::Ok);
    CHECK(std::abs(result.nearestMetres / 5e200 - 1) < 1e-14);
    CHECK(std::abs(result.projectedPixels - 100) < 1e-11);
    const L::Aabb tiny{{5e-250, -1e-250, 0}, {6e-250, 1e-250, 0}};
    CHECK(L::Evaluate(tiny, {}, 1e-250, {1000, pi * 0.5, 1e-255}, policy, C::Coarse, result) == S::Ok);
    CHECK(result.nearestMetres > 0 && std::abs(result.projectedPixels - 100) < 1e-11);
    CHECK(L::Evaluate(near, {}, max, {1000, pi / 3, 0.1}, policy, C::Coarse, result) == S::Ok);
    CHECK(result.proximity == P::Outside && std::isinf(result.projectedPixels) && result.action == A::Split);

    namespace Frame = F::PlanetFrame;
    constexpr std::int64_t worldKey = std::int64_t{1} << 50;
    const Frame::Index3 anchor{worldKey, -worldKey, worldKey};
    const Frame::Position camera{anchor, {0.03125, 0, -0.0625}};
    const Frame::Position boxMin{{worldKey + 8, -worldKey - 2, worldKey - 2}, {}};
    const Frame::Position boxMax{{worldKey + 10, -worldKey + 2, worldKey + 2}, {}};
    Frame::Frame frame;
    CHECK(frame.Init({4.0}, anchor, camera) == Frame::Status::Ok);
    const auto anchoredLod = [&](L::Result& target)
    {
        L::Aabb box;
        Frame::Exposure exposure;
        CHECK(frame.InAnchor(boxMin, box.min, 0.01) == Frame::Status::Ok);
        CHECK(frame.InAnchor(boxMax, box.max, 0.01) == Frame::Status::Ok);
        CHECK(frame.CamerasInAnchor(exposure) == Frame::Status::Ok);
        CHECK(L::Evaluate(box, exposure.current, 1, lens, policy, C::Coarse, target) == S::Ok);
    };
    L::Result beforeRebase, afterRebase;
    anchoredLod(beforeRebase);
    CHECK(frame.Rebase({worldKey - 1024, -worldKey, worldKey}) == Frame::Status::Ok);
    anchoredLod(afterRebase);
    CHECK(beforeRebase.nearestLowerMetres == 31.96875 && afterRebase.nearestLowerMetres == 31.96875);
    CHECK(beforeRebase.projectedPixels == afterRebase.projectedPixels && beforeRebase.action == afterRebase.action);

    // A different pair really does round the axial distance upward. The
    // conservative metric must then decrement the mantissa instead.
    const double edge = std::ldexp(1.0, 53);
    L::Result rounded;
    CHECK(L::Evaluate({{edge, 0, 0}, {edge, 0, 0}}, {0.25, 0, 0}, 1, lens, policy, C::Coarse, rounded) == S::Ok);
    CHECK(rounded.nearestMetres == edge && rounded.nearestLowerMetres == edge - 1);
    CHECK(L::Evaluate({{-edge, 0, 0}, {-edge, 0, 0}}, {-0.25, 0, 0}, 1, lens, policy, C::Coarse, rounded) == S::Ok);
    CHECK(rounded.nearestMetres == edge && rounded.nearestLowerMetres == edge - 1);

    // An invalid projection or invalid history cannot produce a merge or
    // overwrite the last requested action/metric. Too-large coordinates fail.
    auto previous = result;
    action = A::Split;
    CHECK(L::Decide(nan, policy, C::Refined, action) == S::InvalidInput && action == A::Split);
    CHECK(L::Decide(0, {10, 0.51}, C::Refined, action) == S::InvalidInput && action == A::Split);
    CHECK(L::Decide(0, {10, -0.1}, C::Refined, action) == S::InvalidInput && action == A::Split);
    CHECK(L::Decide(0, {max, 0.5}, C::Refined, action) == S::InvalidInput && action == A::Split);
    CHECK(L::Decide(0, policy, static_cast<C>(123), action) == S::InvalidInput && action == A::Split);
    CHECK(L::Evaluate(near, {}, 1, {0, pi * 0.5, 1}, policy, C::Refined, result) == S::InvalidInput);
    CHECK(L::Evaluate(near, {}, 1, {1000, pi, 1}, policy, C::Refined, result) == S::InvalidInput);
    CHECK(L::Evaluate(near, {}, 1, {1000, pi * 0.5, 0}, policy, C::Refined, result) == S::InvalidInput);
    CHECK(L::Evaluate(near, {}, -1, lens, policy, C::Refined, result) == S::InvalidInput);
    CHECK(L::Evaluate(near, {nan, 0, 0}, 0, lens, policy, C::Refined, result) == S::InvalidInput);
    CHECK(L::Evaluate({{2, 0, 0}, {1, 1, 1}}, {}, 1, lens, policy, C::Refined, result) == S::InvalidInput);
    CHECK(L::Evaluate({{max, 0, 0}, {max, 0, 0}}, {-max, 0, 0}, 1, lens, policy, C::Refined, result) == S::OutOfRange);
    CHECK(result.nearestPoint.x == previous.nearestPoint.x && result.nearestMetres == previous.nearestMetres &&
          result.projectedPixels == previous.projectedPixels && result.action == previous.action);

    std::printf("planet_lod: %u checks passed\n", checks);
}
