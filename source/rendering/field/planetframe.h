#pragma once

#include "planetfield.h"

#include <cmath>
#include <limits>

namespace UnifiedField::PlanetFrame
{
    using PlanetField::Index3;
    using PlanetField::Lattice;

    // Lattice key plus residual in [-spacing/2, spacing/2) on each axis.
    // Canonical, absolute identity stays in this form when the render origin
    // changes; no enormous absolute vector is first rounded then subtracted.
    struct Position
    {
        Index3 key{};
        Vec3 metres{};
    };

    struct Exposure
    {
        Vec3 current{};
        Vec3 previous{};
    };

    struct RenderVec3 { float x = 0.0f, y = 0.0f, z = 0.0f; };

    enum class Status { Ok, InvalidLattice, InvalidPosition, InvalidPrecision, OutOfRange, PrecisionLoss };

    namespace FrameDetail
    {
        // Same metre scale as the finest lattice used by PlanetPatch.
        inline bool Valid(Lattice lattice) noexcept
        {
            return lattice.spacing >= 0x1p-30 && lattice.spacing <= 0x1p24;
        }

        inline bool Valid(Index3 key) noexcept
        {
            constexpr auto m = Lattice::MaxIndex;
            return key.x >= -m && key.x <= m && key.y >= -m && key.y <= m && key.z >= -m && key.z <= m;
        }

        inline bool Valid(Lattice lattice, Position position) noexcept
        {
            const double half = lattice.spacing * 0.5;
            const auto withinCell = [half](double offset) { return offset >= -half && offset < half; };
            return Valid(position.key) && withinCell(position.metres.x) && withinCell(position.metres.y) &&
                   withinCell(position.metres.z);
        }

        template<class Float>
        inline bool HasStep(Float value, double minimumStepMetres) noexcept
        {
            const Float magnitude = std::abs(value);
            const auto next = std::nextafter(magnitude, std::numeric_limits<Float>::infinity());
            // With ties-to-even, two points exactly one ULP apart can
            // round toward the same even value. Require strict headroom.
            return static_cast<double>(next) - static_cast<double>(magnitude) < minimumStepMetres;
        }

        inline double AxisDelta(std::int64_t aKey, double aOffset, std::int64_t bKey, double bOffset,
                                double spacing) noexcept
        {
            // Valid keys have difference <= 2^53-2, representable as int64 and
            // as double without converting either absolute position to metres.
            const double cells = static_cast<double>(aKey - bKey);
            const double residual = aOffset - bOffset;
            // Include the subtraction residual when the lattice step almost
            // cancels it, for example between neighbouring half-cell endpoints.
            const double bVirtual = residual - aOffset;
            const double error = (aOffset - (residual - bVirtual)) + (-bOffset - bVirtual);
            return std::fma(cells, spacing, residual) + error;
        }
    }

    // All world-space reductions use metres. Zero requiredStepMetres permits
    // ordinary double precision; request a positive value when geometry or
    // motion needs a specific local resolution. Failure preserves outputs.
    inline Status Difference(Lattice lattice, Position a, Position b, Vec3& out,
                             double requiredStepMetres = 0.0) noexcept
    {
        static_assert(std::numeric_limits<double>::digits >= 53, "Exact lattice deltas need binary64 precision");
        if (!FrameDetail::Valid(lattice))
            return Status::InvalidLattice;
        if (!FrameDetail::Valid(lattice, a) || !FrameDetail::Valid(lattice, b))
            return Status::InvalidPosition;
        if (!std::isfinite(requiredStepMetres) || requiredStepMetres < 0.0)
            return Status::InvalidPrecision;

        const Vec3 delta{
            FrameDetail::AxisDelta(a.key.x, a.metres.x, b.key.x, b.metres.x, lattice.spacing),
            FrameDetail::AxisDelta(a.key.y, a.metres.y, b.key.y, b.metres.y, lattice.spacing),
            FrameDetail::AxisDelta(a.key.z, a.metres.z, b.key.z, b.metres.z, lattice.spacing)};
        if (!UnifiedField::Detail::Finite(delta))
            return Status::OutOfRange;
        if ((delta.x == 0 && (a.key.x != b.key.x || a.metres.x != b.metres.x)) ||
            (delta.y == 0 && (a.key.y != b.key.y || a.metres.y != b.metres.y)) ||
            (delta.z == 0 && (a.key.z != b.key.z || a.metres.z != b.metres.z)))
            return Status::PrecisionLoss;
        if (requiredStepMetres > 0.0 &&
            (!FrameDetail::HasStep(delta.x, requiredStepMetres) ||
             !FrameDetail::HasStep(delta.y, requiredStepMetres) ||
             !FrameDetail::HasStep(delta.z, requiredStepMetres)))
            return Status::PrecisionLoss;
        out = delta;
        return Status::Ok;
    }

    inline Status Distance(Lattice lattice, Position a, Position b, double& out,
                           double requiredStepMetres = 0.0) noexcept
    {
        Vec3 delta;
        const auto status = Difference(lattice, a, b, delta, requiredStepMetres);
        if (status != Status::Ok)
            return status;
        const double distance = std::hypot(delta.x, delta.y, delta.z);
        if (!std::isfinite(distance))
            return Status::OutOfRange;
        if (requiredStepMetres > 0 && !FrameDetail::HasStep(distance, requiredStepMetres))
            return Status::PrecisionLoss;
        out = distance;
        return Status::Ok;
    }

    inline Status RadialAltitude(Lattice lattice, Position point, Position centre, double radius, double& out,
                                 double requiredStepMetres = 0.0) noexcept
    {
        Vec3 relative;
        const auto status = Difference(lattice, point, centre, relative, requiredStepMetres);
        if (status != Status::Ok)
            return status;
        const double altitude = PlanetField::RadialAltitude(relative, radius);
        if (!std::isfinite(altitude))
            return Status::OutOfRange;
        if (requiredStepMetres > 0 && !FrameDetail::HasStep(altitude, requiredStepMetres))
            return Status::PrecisionLoss;
        out = altitude;
        return Status::Ok;
    }

    // Convert only already-relative metre coordinates. A far surface may
    // require its own chunk origin or a coarser declared precision; silently
    // collapsing its requested local step at float precision is not allowed.
    inline Status ToRenderFloat(Vec3 relative, double requiredStepMetres, RenderVec3& out) noexcept
    {
        if (!std::isfinite(requiredStepMetres) || !(requiredStepMetres > 0.0))
            return Status::InvalidPrecision;
        constexpr double limit = static_cast<double>((std::numeric_limits<float>::max)()) * 0.25;
        if (!(std::abs(relative.x) <= limit && std::abs(relative.y) <= limit && std::abs(relative.z) <= limit))
            return Status::OutOfRange;
        const RenderVec3 value{static_cast<float>(relative.x), static_cast<float>(relative.y),
                               static_cast<float>(relative.z)};
        if (!FrameDetail::HasStep(value.x, requiredStepMetres) ||
            !FrameDetail::HasStep(value.y, requiredStepMetres) ||
            !FrameDetail::HasStep(value.z, requiredStepMetres) ||
            (value.x == 0.0f && relative.x != 0.0) || (value.y == 0.0f && relative.y != 0.0) ||
            (value.z == 0.0f && relative.z != 0.0))
            return Status::PrecisionLoss;
        out = value;
        return Status::Ok;
    }

    // Translation only. Projection, orientation and camera cuts remain with
    // the caller. A rebase never advances or rolls back the temporal history.
    class Frame
    {
      public:
        Status Init(Lattice lattice, Index3 anchor, Position camera) noexcept
        {
            if (!FrameDetail::Valid(lattice))
                return Status::InvalidLattice;
            if (!FrameDetail::Valid(anchor) || !FrameDetail::Valid(lattice, camera))
                return Status::InvalidPosition;
            lattice_ = lattice;
            anchor_ = anchor;
            current_ = previous_ = camera;
            return Status::Ok;
        }

        Status Rebase(Index3 anchor) noexcept
        {
            if (!FrameDetail::Valid(lattice_))
                return Status::InvalidLattice;
            if (!FrameDetail::Valid(anchor))
                return Status::InvalidPosition;
            anchor_ = anchor;
            return Status::Ok;
        }

        Status Advance(Position camera) noexcept
        {
            if (!FrameDetail::Valid(lattice_))
                return Status::InvalidLattice;
            if (!FrameDetail::Valid(lattice_, camera))
                return Status::InvalidPosition;
            previous_ = current_;
            current_ = camera;
            return Status::Ok;
        }

        Status InAnchor(Position point, Vec3& out, double requiredStepMetres = 0.0) const noexcept
        {
            return Difference(lattice_, point, {anchor_, {}}, out, requiredStepMetres);
        }

        // Both exposures in the same *current* anchor, including after a
        // rebase. Comparing independently anchored history injects false motion.
        Status CamerasInAnchor(Exposure& out, double requiredStepMetres = 0.0) const noexcept
        {
            Exposure exposure;
            const auto currentStatus = InAnchor(current_, exposure.current, requiredStepMetres);
            if (currentStatus != Status::Ok)
                return currentStatus;
            const auto previousStatus = InAnchor(previous_, exposure.previous, requiredStepMetres);
            if (previousStatus != Status::Ok)
                return previousStatus;
            out = exposure;
            return Status::Ok;
        }

        // Matching-time camera-relative transforms for motion vectors.
        Status ObjectRelative(Position now, Position then, Exposure& out, double requiredStepMetres = 0.0) const noexcept
        {
            Exposure exposure;
            const auto currentStatus = Difference(lattice_, now, current_, exposure.current, requiredStepMetres);
            if (currentStatus != Status::Ok)
                return currentStatus;
            const auto previousStatus = Difference(lattice_, then, previous_, exposure.previous, requiredStepMetres);
            if (previousStatus != Status::Ok)
                return previousStatus;
            out = exposure;
            return Status::Ok;
        }

        Status CameraMotion(Vec3& out, double requiredStepMetres = 0.0) const noexcept
        {
            return Difference(lattice_, current_, previous_, out, requiredStepMetres);
        }

      private:
        Lattice lattice_{0.0};
        Index3 anchor_{};
        Position current_{};
        Position previous_{};
    };
}
