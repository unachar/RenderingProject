#pragma once

#include "fieldcore.h"
#include "fieldsurface.h"

#include <limits>

namespace FieldPresets
{
    enum class Preset { RoundedArch, CarvedRock, OrganicRing, Count };

    inline constexpr double MinX = -3.5, MaxX = 3.5;
    inline constexpr double MinY = -1.6, MaxY = 3.6;
    inline constexpr double MinZ = -3.5, MaxZ = 3.5;

    inline const char* Name(Preset preset)
    {
        switch (preset)
        {
        case Preset::RoundedArch: return "Rounded Arch";
        case Preset::CarvedRock: return "Carved Rock";
        case Preset::OrganicRing: return "Organic Ring";
        default: return "";
        }
    }

    inline UnifiedField::Sample Evaluate(Preset preset, UnifiedField::Vec3 p)
    {
        using namespace UnifiedField;
        switch (preset)
        {
        case Preset::RoundedArch:
        {
            const auto wall = Box(p, {0.0, 1.19, 0.0}, {2.41, 1.21, 0.79});
            const auto passage = Box(p, {0.0, -0.38, 0.0}, {1.06, 1.06, 1.72});
            const auto vault = Sphere(p, {0.0, 0.68, 0.0}, 1.33);
            return Difference(wall, Union(passage, vault));
        }
        case Preset::CarvedRock:
        {
            const auto body = Union(Sphere(p, {-0.44, 0.15, 0.02}, 1.45),
                                    Sphere(p, {0.56, 0.34, 0.13}, 1.18));
            const auto cut = Union(Sphere(p, {0.17, 0.98, -0.96}, 0.85),
                                   Sphere(p, {1.47, 0.29, 0.78}, 0.77));
            return Difference(body, cut);
        }
        case Preset::OrganicRing:
        {
            const Vec3 vertical{p.x, p.z, 1.2 - p.y};
            const auto ring = Torus(vertical, {0.0, 0.0, 0.0}, 1.36, 0.37);
            const auto ornamentA = Sphere(p, {-1.12, 0.51, 0.03}, 0.51);
            const auto ornamentB = Sphere(p, {0.89, 2.15, 0.08}, 0.44);
            return Union(ring, Union(ornamentA, ornamentB));
        }
        default:
            return Sphere(p, {}, -1.0);
        }
    }

    inline FieldSurface::Status Build(Preset preset, unsigned resolution, FieldSurface::Mesh& mesh)
    {
        if (Name(preset)[0] == '\0' || resolution < 16 || resolution > 48)
        {
            mesh = {};
            return FieldSurface::Status::InvalidGrid;
        }
        const FieldSurface::Grid grid{{MinX, MinY, MinZ}, {MaxX, MaxY, MaxZ}, resolution, resolution, resolution};
        return FieldSurface::Extract(grid, [preset](FieldSurface::Vec3 p)
        {
            const auto sample = Evaluate(preset, {p.x, p.y, p.z});
            return sample.IsValid() ? sample.value : std::numeric_limits<double>::quiet_NaN();
        }, mesh);
    }
}
