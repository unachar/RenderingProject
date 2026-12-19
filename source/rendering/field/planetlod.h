#pragma once

#include "fieldcore.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>

namespace UnifiedField::PlanetLod
{
    struct Aabb
    {
        Vec3 min{}, max{};
    };

    struct Perspective
    {
        std::uint32_t viewportHeightPixels = 1080;
        double verticalFovRadians = 1.0471975511965976;
        double nearMetres = 0.1;
    };

    struct Options
    {
        double targetPixels = 2.0;
        double hysteresisFraction = 0.1;
    };

    enum class Cut { Coarse, Refined };
    enum class Action { Hold, Split, Merge };
    enum class Proximity { Outside, NearPlane, Inside };
    enum class Status { Ok, InvalidInput, OutOfRange };

    struct Result
    {
        Vec3 nearestPoint{};
        double nearestMetres = 0;
        double nearestLowerMetres = 0;
        double projectedPixels = 0;
        Proximity proximity = Proximity::Outside;
        Action action = Action::Hold;
    };

    namespace Detail
    {
        inline constexpr double Pi = 3.14159265358979323846;

        inline bool Thresholds(Options options, Cut current, double& lower, double& upper) noexcept
        {
            if ((current != Cut::Coarse && current != Cut::Refined) ||
                !UnifiedField::Detail::PositiveLength(options.targetPixels) ||
                !(options.hysteresisFraction >= 0.0 && options.hysteresisFraction <= 0.5))
                return false;
            lower = std::fma(-options.hysteresisFraction, options.targetPixels, options.targetPixels);
            upper = std::fma(options.hysteresisFraction, options.targetPixels, options.targetPixels);
            return lower > 0.0 && std::isfinite(upper);
        }

        inline Action Choose(double pixels, Cut current, double lower, double upper) noexcept
        {
            if (current == Cut::Coarse && pixels > upper)
                return Action::Split;
            if (current == Cut::Refined && pixels < lower)
                return Action::Merge;
            return Action::Hold;
        }

        inline double Down(double value) noexcept
        {
            return value > 0.0 ? std::nextafter(value, 0.0) : 0.0;
        }

        inline double DeltaLower(double a, double b, double magnitude) noexcept
        {
            const double aa = std::abs(a), ab = std::abs(b);
            // Subtraction from zero and same-sign operands within a factor of
            // two are exact (Sterbenz). Keep axial threshold ties exact there.
            if (aa == 0.0 || ab == 0.0 ||
                (std::signbit(a) == std::signbit(b) && (std::min)(aa, ab) >= 0.5 * (std::max)(aa, ab)))
                return magnitude;
            // Recover the rounding residual of the signed subtraction
            // (TwoDiff). An anchor change can alter operand magnitudes but
            // should not bias a still-exact local separation by one ULP.
            const double difference = a - b;
            const double bVirtual = a - difference;
            const double aVirtual = difference + bVirtual;
            if (!std::isfinite(bVirtual) || !std::isfinite(aVirtual))
                return Down(magnitude);
            const double error = (a - aVirtual) + (bVirtual - b);
            const bool roundedUp = difference > 0.0 ? error < 0.0 : error > 0.0;
            return !std::isfinite(error) || roundedUp ? Down(magnitude) : magnitude;
        }

        inline double NormLower(Vec3 v) noexcept
        {
            const double scale = (std::max)({v.x, v.y, v.z});
            const unsigned nonzero = unsigned(v.x > 0) + unsigned(v.y > 0) + unsigned(v.z > 0);
            if (nonzero <= 1)
                return scale;
            // Bound the Euclidean norm without squaring large coordinates.
            // Each nonnegative operation rounds outward toward zero.
            const auto square = [scale](double x)
            {
                const double q = x == scale ? 1.0 : Down(x / scale);
                return Down(q * q);
            };
            const double sumXY = Down(square(v.x) + square(v.y));
            const double sum = Down(sumXY + square(v.z));
            return Down(scale * Down(std::sqrt(sum)));
        }

        inline double Project(double error, double distance, double tanHalfFov, std::uint32_t height) noexcept
        {
            int e, d, f, h;
            const double errorFraction = std::frexp(error, &e);
            const double distanceFraction = std::frexp(distance, &d);
            const double fovFraction = std::frexp(tanHalfFov, &f);
            const double heightFraction = std::frexp(static_cast<double>(height), &h);
            // Compute error * height / (2 * tan(FOV/2) * distance)
            // without overflowing or underflowing intermediate metre values.
            const double fraction = (errorFraction * heightFraction) / (distanceFraction * fovFraction);
            return std::scalbn(fraction, e + h - d - f - 1);
        }
    }

    // Schmitt trigger for an existing cut; equality at either threshold holds.
    // +infinity is a valid "must refine" metric, but NaN/negative inputs are
    // rejected. Nothing in this helper changes visibility or mesh residency.
    [[nodiscard]] inline Status Decide(double pixels, Options options, Cut current, Action& out) noexcept
    {
        double lower, upper;
        if (!(pixels >= 0.0) || !Detail::Thresholds(options, current, lower, upper))
            return Status::InvalidInput;
        out = Detail::Choose(pixels, current, lower, upper);
        return Status::Ok;
    }

    // All inputs use metres in a common double-precision frame. At large world
    // coordinates, apply a shared PlanetFrame anchor before constructing box
    // and camera coordinates so small deltas are still representable.
    //
    // Project an authored geometric deviation at the AABB's nearest radial
    // distance, like the engine's perspective virtual-geometry policy. This
    // is an SSE heuristic, not a certified screen-space bound for arbitrary
    // off-axis projection. Culling and actual 2:1-safe committed LOD cuts are
    // caller concerns. This returns a requested action only; failure leaves
    // the previous result intact. At/inside the near radial limit, a nonzero
    // geometric error has unbounded refinement priority.
    [[nodiscard]] inline Status Evaluate(const Aabb& box, Vec3 camera, double geometricErrorMetres,
                                         Perspective lens, Options options, Cut current, Result& out) noexcept
    {
        double lower, upper;
        if (!UnifiedField::Detail::Finite(box.min) || !UnifiedField::Detail::Finite(box.max) ||
            !UnifiedField::Detail::Finite(camera) ||
            box.min.x > box.max.x || box.min.y > box.max.y || box.min.z > box.max.z ||
            !(geometricErrorMetres >= 0.0) || !std::isfinite(geometricErrorMetres) ||
            !lens.viewportHeightPixels || !(lens.verticalFovRadians > 0.0 && lens.verticalFovRadians < Detail::Pi) ||
            !UnifiedField::Detail::PositiveLength(lens.nearMetres) ||
            !Detail::Thresholds(options, current, lower, upper))
            return Status::InvalidInput;
        const double tanHalfFov = std::tan(lens.verticalFovRadians * 0.5);
        if (!UnifiedField::Detail::PositiveLength(tanHalfFov))
            return Status::InvalidInput;

        Result result;
        result.nearestPoint = {std::clamp(camera.x, box.min.x, box.max.x),
                               std::clamp(camera.y, box.min.y, box.max.y),
                               std::clamp(camera.z, box.min.z, box.max.z)};
        const Vec3 delta{std::abs(result.nearestPoint.x - camera.x),
                         std::abs(result.nearestPoint.y - camera.y),
                         std::abs(result.nearestPoint.z - camera.z)};
        if (!UnifiedField::Detail::Finite(delta))
            return Status::OutOfRange;

        result.nearestMetres = std::hypot(delta.x, delta.y, delta.z);
        if (!std::isfinite(result.nearestMetres))
            return Status::OutOfRange;
        const Vec3 deltaLower{Detail::DeltaLower(result.nearestPoint.x, camera.x, delta.x),
                              Detail::DeltaLower(result.nearestPoint.y, camera.y, delta.y),
                              Detail::DeltaLower(result.nearestPoint.z, camera.z, delta.z)};
        result.nearestLowerMetres = (std::min)(result.nearestMetres, Detail::NormLower(deltaLower));
        if (delta.x == 0.0 && delta.y == 0.0 && delta.z == 0.0)
            result.proximity = Proximity::Inside;
        else if (result.nearestLowerMetres <= lens.nearMetres)
            result.proximity = Proximity::NearPlane;

        if (geometricErrorMetres > 0.0)
        {
            result.projectedPixels = result.proximity == Proximity::Outside ?
                Detail::Project(geometricErrorMetres, result.nearestLowerMetres, tanHalfFov, lens.viewportHeightPixels) :
                std::numeric_limits<double>::infinity();
        }
        result.action = Detail::Choose(result.projectedPixels, current, lower, upper);
        out = result;
        return Status::Ok;
    }
}
