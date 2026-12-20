#include "../source/rendering/field/planetframe.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>

namespace
{
    namespace F = UnifiedField::PlanetFrame;
    using F::Status;
    using UnifiedField::Vec3;
    using UnifiedField::PlanetField::Lattice;

    unsigned checks = 0;
    void Check(bool value, int line)
    {
        ++checks;
        if (!value)
        {
            std::fprintf(stderr, "planet_frame: check at line %d failed\n", line);
            std::exit(1);
        }
    }
#define CHECK(value) Check((value), __LINE__)

    bool Equal(Vec3 a, Vec3 b, double tolerance = 0.0)
    {
        return std::abs(a.x - b.x) <= tolerance && std::abs(a.y - b.y) <= tolerance &&
               std::abs(a.z - b.z) <= tolerance;
    }

    void EarthAndOrbit()
    {
        // The entire planet can sit at a huge signed world key. Do not
        // subtract independently rounded absolute world-space vectors.
        constexpr std::int64_t k = (std::int64_t{1} << 51);
        constexpr F::Position centre{{k, -k, k}, {}};
        constexpr F::Position surface{{k + 6371000, -k, k}, {0.01, 0, 0}};
        double altitude = -1.0;
        CHECK(F::RadialAltitude({1.0}, surface, centre, 6371000.0, altitude, 0.01) == Status::Ok);
        CHECK(std::abs(altitude - 0.01) < 1e-9);

        Vec3 offset;
        F::Position nearby = surface;
        nearby.metres = {-0.01, 0.025, 0};
        nearby.key.y -= 1;
        CHECK(F::Difference({1.0}, surface, nearby, offset, 0.01) == Status::Ok);
        CHECK(Equal(offset, {0.02, 0.975, 0}, 1e-15));
        double distance = 0;
        CHECK(F::Distance({1.0}, surface, nearby, distance, 0.01) == Status::Ok);
        CHECK(std::abs(distance - std::hypot(0.02, 0.975)) < 1e-15);

        F::Position orbit{{k + 384400000, -k, k}, {0.02, 0, -0.025}};
        nearby = orbit;
        nearby.metres = {0.01, 0.01, -0.005};
        CHECK(F::Difference({1.0}, orbit, nearby, offset, 0.01) == Status::Ok);
        CHECK(Equal(offset, {0.01, -0.01, -0.02}, 1e-15));
        F::RenderVec3 out;
        CHECK(F::ToRenderFloat(offset, 0.01, out) == Status::Ok);
        CHECK(std::abs(out.x - 0.01) < 1e-9);
        CHECK(F::Difference({1.0}, orbit, centre, offset, 0.01) == Status::Ok);
        CHECK(F::ToRenderFloat(offset, 0.01, out) == Status::PrecisionLoss);
        CHECK(std::abs(out.x - 0.01) < 1e-9); // unchanged on failed conversion
        CHECK(F::ToRenderFloat(offset, 64.0, out) == Status::Ok);
        CHECK(std::abs(out.x - 384400000.02) < 32.0);
        CHECK(F::ToRenderFloat({1e40, 0, 0}, 1e35, out) == Status::OutOfRange);
    }

    void RebaseHistory()
    {
        constexpr std::int64_t k = (std::int64_t{1} << 51);
        F::Frame frame;
        CHECK(frame.Init({0.5}, {-k, 64, -72}, {{-k + 1000, 64, -70}, {0.0125, 0.0625, 0.0}}) == Status::Ok);
        F::Exposure cameras, motion;
        CHECK(frame.CamerasInAnchor(cameras, 0.01) == Status::Ok);
        CHECK(Equal(cameras.current, cameras.previous));
        CHECK(frame.Advance({{-k + 1000, 63, -70}, {0.0225, 0.0625, 0.01}}) == Status::Ok);
        CHECK(frame.CamerasInAnchor(cameras, 0.01) == Status::Ok);
        const F::Exposure before = cameras;
        Vec3 movement;
        CHECK(frame.CameraMotion(movement, 0.01) == Status::Ok && Equal(movement, {0.01, -0.5, 0.01}, 1e-15));
        constexpr F::Position objectPrevious{{-k + 1002, 63, -70}, {0.0225, 0.01, -0.01}};
        constexpr F::Position objectCurrent{{-k + 1002, 63, -71}, {0.0225, 0.02, 0.01}};
        CHECK(frame.ObjectRelative(objectCurrent, objectPrevious, motion, 0.01) == Status::Ok);
        const F::Exposure beforeRelative = motion;
        CHECK(frame.Rebase({-k + 1024, -8, -128}) == Status::Ok);
        CHECK(frame.CamerasInAnchor(cameras, 0.01) == Status::Ok);
        const auto subtract = [](Vec3 a, Vec3 b) { return Vec3{a.x-b.x,a.y-b.y,a.z-b.z}; };
        CHECK(Equal(subtract(before.current, cameras.current), {512, -36, -28}, 1e-12));
        CHECK(Equal(subtract(before.previous, cameras.previous), {512, -36, -28}, 1e-12));
        CHECK(frame.ObjectRelative(objectCurrent, objectPrevious, motion, 0.01) == Status::Ok);
        CHECK(Equal(motion.current, beforeRelative.current) && Equal(motion.previous, beforeRelative.previous));
        CHECK(frame.CameraMotion(movement, 0.01) == Status::Ok && Equal(movement, {0.01, -0.5, 0.01}, 1e-15));
        CHECK(frame.Rebase({Lattice::MaxIndex + 1, 0, 0}) == Status::InvalidPosition);
        F::Exposure preserved;
        CHECK(frame.CamerasInAnchor(preserved, 0.01) == Status::Ok &&
              Equal(cameras.current, preserved.current) && Equal(cameras.previous, preserved.previous));
        CHECK(frame.Advance({{}, {0.25, 0, 0}}) == Status::InvalidPosition);
        CHECK(frame.CameraMotion(movement, 0.01) == Status::Ok && Equal(movement, {0.01, -0.5, 0.01}, 1e-15));
    }

    void PrecisionLimits()
    {
        Vec3 out{1, 2, 3};
        // -1 rounds from the ordinary subcell subtraction. Preserve the step
        // across the half-open cell boundary with the subtraction residual.
        const double justBelowHalf = std::nextafter(0.5, 0.0);
        CHECK(F::Difference({1.0}, {{1, 0, 0}, {-0.5, 0, 0}},
                            {{0, 0, 0}, {justBelowHalf, 0, 0}}, out) == Status::Ok);
        CHECK(out.x == 0.5 - justBelowHalf);
        const double saved = out.x;
        constexpr auto max = Lattice::MaxIndex;
        const F::Position east{{max, 0, 0}, {}}, west{{-max, 0, 0}, {}};
        CHECK(F::Difference({1.0}, east, west, out, 0.01) == Status::PrecisionLoss);
        CHECK(out.x == saved);
        CHECK(F::Difference({1.0}, east, west, out, 2.0) == Status::Ok);
        CHECK(out.x == static_cast<double>(max * 2));
        CHECK(F::Difference({1.0}, {{max + 1, 0, 0}, {}}, west, out) == Status::InvalidPosition);
        CHECK(F::Difference({0.0}, east, west, out) == Status::InvalidLattice);
        CHECK(F::Difference({1.0}, east, west, out, -1.0) == Status::InvalidPrecision);
        F::RenderVec3 render{};
        // At a tie-to-even centre, two positions exactly one ULP apart
        // can both round to the same float. One ULP is not a safe promise.
        constexpr double step = 0x1p-23;
        CHECK(static_cast<float>(1.5 - step * 0.5) == static_cast<float>(1.5 + step * 0.5));
        CHECK(F::ToRenderFloat({1.5, 0, 0}, step, render) == Status::PrecisionLoss);
        CHECK(F::ToRenderFloat({1.5, 0, 0}, step * 2, render) == Status::Ok);
        CHECK(F::ToRenderFloat({}, std::numeric_limits<double>::infinity(), render)
              == Status::InvalidPrecision);
    }
}

int main()
{
    EarthAndOrbit();
    RebaseHistory();
    PrecisionLimits();
    std::printf("planet_frame: %u checks passed\n", checks);
}
