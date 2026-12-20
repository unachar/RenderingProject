#pragma once

#include "planetframe.h"
#include "planetlod.h"
#include "planetpatchstream.h"

#include <cmath>
#include <cstdint>
#include <new>
#include <optional>
#include <utility>

namespace UnifiedField::PlanetPatchCohort
{
    // A bounded window around the spherical point directly below the camera.
    // These are planet-centred Cartesian keys, not a full visible globe cut.
    // Every request is a single LOD: it has no transitions, morph or far mesh.
    using PlanetField::Index3;

    inline constexpr unsigned TileCount = 8;
    inline constexpr double TileHysteresis = 0.55;
    // A retained centre is at most 0.55 widths from the footprint on each
    // axis, leaving a 0.45 margin to its outer face; keep strict guard room.
    inline constexpr double MinCoverageRadiusInTiles = 0.4375;
    static_assert(TileCount <= PlanetPatchStream::MaxPatches);

    struct Settings
    {
        std::uint32_t cellsPerAxis = 16;
        double finestSpacing = 2048.0;
        std::uint32_t coarseLod = 2;
        double coarseErrorMetres = 512.0; // Authored SSE estimate, not measured reconstruction error.
        PlanetLod::Options error{};
    };

    struct Key
    {
        Index3 centre{}; // Grid corner. Resident chunks range from centre-1 through centre inclusive.
        std::uint32_t lod = 0;
        friend bool operator==(Key a, Key b) noexcept
        {
            return a.lod == b.lod && a.centre.x == b.centre.x && a.centre.y == b.centre.y && a.centre.z == b.centre.z;
        }
        friend bool operator!=(Key a, Key b) noexcept { return !(a == b); }
    };

    struct Selection
    {
        Key key{};
        Vec3 referenceSurface{};
        double altitude = 0.0;
        double projectedPixels = 0.0;
    };

    enum class Status { Ok, InvalidSettings, InvalidView, OutOfRange, PrecisionLoss, AllocationFailed };

    namespace Detail
    {
        inline bool ValidSettings(const PlanetField::Planet& planet, const Settings& s) noexcept
        {
            const auto cells = s.cellsPerAxis;
            if (!PlanetPatch::Detail::ValidPlanet(planet) || !cells || cells > PlanetPatch::MaxCellsPerAxis ||
                (cells & (cells - 1u)) || TileCount * cells * cells * cells > PlanetPatchStream::MaxBatchCells ||
                !(s.finestSpacing >= PlanetPatch::MinCellSizeMetres && s.finestSpacing <= PlanetPatch::MaxCellSizeMetres) ||
                !s.coarseLod || s.coarseLod >= 52 ||
                !UnifiedField::Detail::PositiveLength(s.coarseErrorMetres))
                return false;
            int exponent{};
            if (std::frexp(s.finestSpacing, &exponent) != 0.5 ||
                std::ldexp(s.finestSpacing, static_cast<int>(s.coarseLod)) > PlanetPatch::MaxCellSizeMetres ||
                !(planet.maxDisplacement < (cells * s.finestSpacing) * MinCoverageRadiusInTiles))
                return false;
            PlanetLod::Action test{};
            return PlanetLod::Decide(0.0, s.error, PlanetLod::Cut::Coarse, test) == PlanetLod::Status::Ok;
        }

        // Both extreme endpoints of the cohort must fit PlanetPatch, not
        // just the centre. Validation precedes any centre +/- 1 arithmetic.
        inline std::int64_t CentreLimit(const Settings& s, std::uint32_t lod) noexcept
        {
            const auto stride = std::int64_t{1} << lod;
            return PlanetPatch::MaxFinestIndex / (s.cellsPerAxis * stride) - 1;
        }

        inline bool Fits(const Settings& s, Key key) noexcept
        {
            if (key.lod != 0 && key.lod != s.coarseLod)
                return false;
            const auto bound = CentreLimit(s, key.lod);
            const auto valid = [bound](std::int64_t i) { return i >= -bound && i <= bound; };
            return valid(key.centre.x) && valid(key.centre.y) && valid(key.centre.z);
        }

        inline bool ChooseAxis(double units, std::optional<std::int64_t> previous, std::int64_t bound,
                               std::int64_t& out) noexcept
        {
            if (previous && std::abs(units - static_cast<double>(*previous)) <= TileHysteresis)
            {
                out = *previous;
                return true;
            }
            const double rounded = std::round(units);
            if (!(rounded >= -static_cast<double>(bound) && rounded <= static_cast<double>(bound)))
                return false;
            out = static_cast<std::int64_t>(rounded);
            return true;
        }
    }

    // previous is the caller's last desired key for the same planet/settings,
    // not proof of residency. The Coordinator alone tracks committed batches.
    // Translate the supplied camera/centre as a pair, not via absolute floats.
    // A rounded double delta does not recover arbitrary sub-ULP detail.
    [[nodiscard]] inline Status Select(const PlanetField::Planet& planet, PlanetField::Lattice worldLattice,
                                       PlanetFrame::Position camera, PlanetFrame::Position centre,
                                       PlanetLod::Perspective lens, const Settings& settings,
                                       std::optional<Key> previous, Selection& out) noexcept
    {
        if (!Detail::ValidSettings(planet, settings))
            return Status::InvalidSettings;
        if (previous && !Detail::Fits(settings, *previous))
            return Status::OutOfRange;

        Vec3 eye, direction;
        switch (PlanetFrame::Difference(worldLattice, camera, centre, eye))
        {
        case PlanetFrame::Status::Ok: break;
        case PlanetFrame::Status::PrecisionLoss: return Status::PrecisionLoss;
        case PlanetFrame::Status::OutOfRange: return Status::OutOfRange;
        default: return Status::InvalidView;
        }
        const double radius = PlanetField::Detail::RadialLength(eye, direction);
        if (!(radius > 0.0))
            return Status::InvalidView;
        if (!std::isfinite(radius))
            return Status::OutOfRange;

        Selection selected;
        selected.referenceSurface = {planet.radius * direction.x, planet.radius * direction.y, planet.radius * direction.z};
        selected.altitude = PlanetField::Detail::Altitude(eye, planet.radius, radius);
        if (!UnifiedField::Detail::Finite(selected.referenceSurface) || !std::isfinite(selected.altitude))
            return Status::OutOfRange;

        // Along the look point's radial axis, distance to the highest possible
        // terrain is conservative. Under the shell keep the finest choice.
        const auto cut = previous && !previous->lod ? PlanetLod::Cut::Refined : PlanetLod::Cut::Coarse;
        const double height = planet.maxDisplacement;
        PlanetLod::Result lod;
        switch (PlanetLod::Evaluate({{-height, 0, 0}, {height, 0, 0}},
                                   {(std::max)(selected.altitude, -height), 0, 0},
                                   settings.coarseErrorMetres, lens, settings.error, cut, lod))
        {
        case PlanetLod::Status::Ok: break;
        case PlanetLod::Status::OutOfRange: return Status::OutOfRange;
        default: return Status::InvalidView;
        }
        selected.projectedPixels = lod.projectedPixels;
        const bool refined = lod.action == PlanetLod::Action::Split ||
                             (cut == PlanetLod::Cut::Refined && lod.action != PlanetLod::Action::Merge);
        selected.key.lod = refined ? 0 : settings.coarseLod;

        const double width = std::ldexp(settings.finestSpacing * settings.cellsPerAxis,
                                        static_cast<int>(selected.key.lod));
        const auto prior = previous && previous->lod == selected.key.lod ? previous : std::nullopt;
        const auto bound = Detail::CentreLimit(settings, selected.key.lod);
        const auto& p = selected.referenceSurface;
        auto& k = selected.key.centre;
        if (bound < 0 ||
            !Detail::ChooseAxis(p.x / width, prior ? std::optional<std::int64_t>(prior->centre.x) : std::nullopt, bound, k.x) ||
            !Detail::ChooseAxis(p.y / width, prior ? std::optional<std::int64_t>(prior->centre.y) : std::nullopt, bound, k.y) ||
            !Detail::ChooseAxis(p.z / width, prior ? std::optional<std::int64_t>(prior->centre.z) : std::nullopt, bound, k.z))
            return Status::OutOfRange;
        out = selected;
        return Status::Ok;
    }

    [[nodiscard]] inline Status MakeRequest(const PlanetField::Planet& planet, const Settings& settings, Key key,
                                            PlanetPatchStream::Request& out)
    {
        if (!Detail::ValidSettings(planet, settings))
            return Status::InvalidSettings;
        if (!Detail::Fits(settings, key))
            return Status::OutOfRange;

        PlanetPatchStream::Request request;
        request.planet = planet;
        request.patch.cellsPerAxis = settings.cellsPerAxis;
        request.patch.finestSpacing = settings.finestSpacing;
        request.patch.lod = key.lod;
        try
        {
            request.chunks.reserve(TileCount);
            for (unsigned n = 0; n < TileCount; ++n)
            {
                request.chunks.push_back({key.centre.x - 1 + ((n >> 0u) & 1u),
                                          key.centre.y - 1 + ((n >> 1u) & 1u),
                                          key.centre.z - 1 + ((n >> 2u) & 1u)});
            }
        }
        catch (const std::bad_alloc&)
        {
            return Status::AllocationFailed;
        }
        out = std::move(request);
        return Status::Ok;
    }
}
