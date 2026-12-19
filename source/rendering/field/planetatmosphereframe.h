#pragma once

#include "planetframe.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>

namespace UnifiedField::PlanetAtmosphereFrame
{
    struct Float3 { float x = 0, y = 0, z = 0; };

    struct Shell
    {
        double groundRadiusMetres = 6360000.0;
        double thicknessMetres = 100000.0;
        double metresPerWorldUnit = 1.0;
    };

    // Matches the two sixteen-byte rows in UnifiedPlanetAtmosphereFrame.hlsli.
    // Origin's altitude is separate from the radius; never form R+h on the
    // CPU then try to recover a centimetre altitude from FP32.
    struct alignas(16) ShaderFrame
    {
        Float3 up{0, 1, 0};
        float altitudeMetres = 0;
        float groundRadiusMetres = 6360000.0f;
        float thicknessMetres = 100000.0f;
        float metresPerWorldUnit = 1.0f;
        std::uint32_t enabled = 0;
    };
    static_assert(sizeof(ShaderFrame) == 32 && alignof(ShaderFrame) == 16);

    struct Mapped
    {
        Float3 view, sun;
        Float3 legacyOrigin;
        bool legacyLutCompatible = false;
    };

    struct Interval
    {
        float startMetres = 0, endMetres = 0;
        bool groundHit = false;
    };

    enum class Status : std::uint32_t
    {
        Ok = 0, Legacy = 1, Miss = 2, AmbiguousLimb = 3, BelowGround = 4, GroundBlocked = 5,
        InvalidInput = 6, PrecisionLoss = 7
    };

    namespace Detail
    {
        template<class T>
        inline bool Geometry(T r, T height, T metresPerUnit) noexcept
        {
            return r >= 1.0 && r <= 1e9 && height >= static_cast<T>(0.01) && height <= r &&
                   metresPerUnit >= static_cast<T>(1e-6) && metresPerUnit <= 1e6;
        }

        inline bool Geometry(const ShaderFrame& f) noexcept
        {
            return f.enabled == 1 && Geometry(f.groundRadiusMetres, f.thicknessMetres, f.metresPerWorldUnit) &&
                   std::abs(f.altitudeMetres) <= 1e12f;
        }

        inline bool Normalize(Float3 p, Float3& out) noexcept
        {
            if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z))
                return false;
            const float magnitude = (std::max)({std::abs(p.x), std::abs(p.y), std::abs(p.z)});
            // Directions are normally unit scale. These bounds also keep
            // a shader reciprocal normal (no FTZ or overflow dependency).
            if (!(magnitude >= 1e-18f && magnitude <= 1e18f))
                return false;
            const Float3 v{p.x / magnitude, p.y / magnitude, p.z / magnitude};
            const float length = std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
            out = {v.x / length, v.y / length, v.z / length};
            return true;
        }

        inline float Dot(Float3 a, Float3 b) noexcept { return a.x*b.x + a.y*b.y + a.z*b.z; }
        inline Float3 Cross(Float3 a, Float3 b) noexcept
        {
            return {a.y*b.z - a.z*b.y, a.z*b.x - a.x*b.z, a.x*b.y - a.y*b.x};
        }

        struct Roots { float entry, exit; };

        inline Status Sphere(const ShaderFrame& f, Float3 unit, float height, Roots& out) noexcept
        {
            const float r = f.groundRadiusMetres, h = f.altitudeMetres;
            const float mu = unit.y;
            const float horizontal = (std::min)(1.0f, std::sqrt(unit.x * unit.x + unit.z * unit.z));
            // Sphere-radius minus impact parameter. Build 1-horizontal from
            // mu²/(1+horizontal), retaining its tiny near-tangent difference.
            const float uplift = r * (mu * mu / (1.0f + horizontal));
            const float altitudeTerm = h * horizontal;
            const float gap = uplift + (height - altitudeTerm);
            const float guard = (16.0f * std::numeric_limits<float>::epsilon()) *
                                (std::abs(uplift) + std::abs(height) + std::abs(altitudeTerm));
            if (gap < -guard)
                return Status::Miss;
            if (!(gap > guard))
                return Status::AmbiguousLimb;
            const float sum = (r + height) + (r * horizontal + altitudeTerm);
            const float root = std::sqrt(gap * sum);
            const float b = r * mu + h * mu;
            const float c = (h - height) * (2 * r + h + height);
            const float q = b >= 0 ? -b - root : -b + root;
            const float other = c / q;
            if (!std::isfinite(q) || !std::isfinite(other))
                return Status::PrecisionLoss;
            out = {(std::min)(q, other), (std::max)(q, other)};
            return Status::Ok;
        }
    }

    // Absolute positions are integer lattice keys plus metre offsets. This
    // may be used for any ray origin, not only a camera. The scene scaling
    // factor only converts distances passed to Clip from shader world units.
    // The world need not rotate and no lunar or solar ephemeris is implied.
    // Select a coarser altitude precision explicitly for higher orbits.
    inline Status Build(const Shell& shell, PlanetField::Lattice lattice, PlanetFrame::Position origin,
                        PlanetFrame::Position centre, double requiredAltitudeStepMetres, ShaderFrame& out) noexcept
    {
        if (!Detail::Geometry(shell.groundRadiusMetres, shell.thicknessMetres, shell.metresPerWorldUnit) ||
            !std::isfinite(requiredAltitudeStepMetres) || !(requiredAltitudeStepMetres > 0.0))
            return Status::InvalidInput;
        Vec3 radial;
        const auto status = PlanetFrame::Difference(lattice, origin, centre, radial, requiredAltitudeStepMetres);
        if (status != PlanetFrame::Status::Ok)
            return status == PlanetFrame::Status::PrecisionLoss ? Status::PrecisionLoss : Status::InvalidInput;

        const double length = std::hypot(radial.x, radial.y, radial.z);
        if (!(length > 0))
            return Status::InvalidInput;
        const double altitude = PlanetField::RadialAltitude(radial, shell.groundRadiusMetres);
        if (!(std::abs(altitude) <= 1e12))
            return Status::PrecisionLoss;
        ShaderFrame f{
            {static_cast<float>(radial.x / length), static_cast<float>(radial.y / length),
             static_cast<float>(radial.z / length)},
            static_cast<float>(altitude), static_cast<float>(shell.groundRadiusMetres),
            static_cast<float>(shell.thicknessMetres), static_cast<float>(shell.metresPerWorldUnit), 1u};
        if (!Detail::Geometry(f) ||
            !PlanetFrame::FrameDetail::HasStep(f.altitudeMetres, requiredAltitudeStepMetres) ||
            std::abs(f.groundRadiusMetres - shell.groundRadiusMetres) >= 0.5 * requiredAltitudeStepMetres ||
            std::abs(f.thicknessMetres - shell.thicknessMetres) >= 0.5 * requiredAltitudeStepMetres)
            return Status::PrecisionLoss;
        out = f;
        return Status::Ok;
    }

    // The legacy directions are exactly the values supplied by the old
    // consumer (whose existing normalization, if any, stays there). A
    // spherical sky/LUT can use the relative azimuth of mapped sun and view.
    // Do not use this local frame to rotate world stars/fog/history or use
    // the old fixed-radius LUT for a new planet, even if it can be sampled.
    inline Status Map(const ShaderFrame& f, float legacyCameraY, Float3 worldView, Float3 worldSun, Mapped& out) noexcept
    {
        if (f.enabled == 0)
        {
            out = {worldView, worldSun, {0, 6360000.0f + std::fmax(legacyCameraY, 2.0f), 0}, true};
            return Status::Ok;
        }
        Float3 up, view, sun;
        if (!Detail::Geometry(f) || !Detail::Normalize(f.up, up) || !Detail::Normalize(worldView, view) ||
            !Detail::Normalize(worldSun, sun))
            return Status::InvalidInput;
        Float3 x;
        const Float3 reference = std::abs(up.y) < 0.9f ? Float3{0, 1, 0} : Float3{0, 0, 1};
        if (!Detail::Normalize(Detail::Cross(up, reference), x))
            return Status::InvalidInput;
        const Float3 z = Detail::Cross(x, up);
        const auto rotate = [&](Float3 v)
        {
            return Float3{Detail::Dot(v, x), Detail::Dot(v, up), Detail::Dot(v, z)};
        };
        out = {rotate(view), rotate(sun), {}, false};
        return Status::Ok;
    }

    // Intersect only the medium's geometry. The existing scattering path
    // must start at startMetres, not integrate the vacuum before orbital entry.
    // No scene clipping beyond the supplied distance, and no cloud/fog model.
    // Return a keep/unsupported status at ambiguous limb or lost interval
    // precision, not an optimistic miss. All errors preserve the CPU output.
    inline Status Clip(const ShaderFrame& f, Float3 localRay, float maximumWorldDistance, Interval& out) noexcept
    {
        if (f.enabled == 0)
            return Status::Legacy;
        Float3 unit;
        if (!Detail::Geometry(f) || !Detail::Normalize(localRay, unit) ||
            !std::isfinite(maximumWorldDistance) || maximumWorldDistance < 0)
            return Status::InvalidInput;
        const float limit = maximumWorldDistance * f.metresPerWorldUnit;
        if (!std::isfinite(limit) || (limit == 0.0f && maximumWorldDistance > 0.0f))
            return Status::PrecisionLoss;
        if (f.altitudeMetres < 0)
            return Status::BelowGround;
        if (f.altitudeMetres == 0 && unit.y < 0)
            return Status::GroundBlocked;
        if (limit == 0 || (f.altitudeMetres >= f.thicknessMetres && unit.y >= 0))
            return Status::Miss;

        Detail::Roots outer;
        const auto throughAtmosphere = Detail::Sphere(f, unit, f.thicknessMetres, outer);
        if (throughAtmosphere != Status::Ok)
            return throughAtmosphere;
        if (!(outer.exit > outer.entry))
            return Status::PrecisionLoss;
        const float start = (std::max)(0.0f, outer.entry);
        float end = (std::min)(limit, outer.exit);
        bool hitGround = false;
        if (!(end > start))
            return Status::Miss;

        if (unit.y <= 0)
        {
            Detail::Roots ground;
            const auto throughGround = Detail::Sphere(f, unit, 0, ground);
            if (throughGround != Status::Ok && throughGround != Status::Miss)
                return throughGround;
            if (throughGround == Status::Ok && ground.entry >= 0 && ground.entry <= end)
            {
                end = ground.entry;
                hitGround = true;
                if (!(end > start))
                    return Status::PrecisionLoss;
            }
        }
        out = {start, end, hitGround};
        return Status::Ok;
    }
}
