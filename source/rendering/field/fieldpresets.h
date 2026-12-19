#pragma once

#include "fieldcore.h"
#include "fieldshapes.h"
#include "fieldsurface.h"

#include <limits>

namespace FieldPresets
{
    // Keep the existing IDs stable; append new presets before Count.
    enum class Preset { RoundedArch = 0, CarvedRock = 1, OrganicRing = 2, ProceduralCave, FloatingIsland, Count };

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
        case Preset::ProceduralCave: return "Procedural Cave";
        case Preset::FloatingIsland: return "Floating Island";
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
        case Preset::ProceduralCave:
        {
            using namespace Shapes;
            const auto mass = Ellipsoid(p, {-0.29, 0.56, 0.04}, {2.40, 1.59, 2.54});
            const auto outcrop = Ellipsoid(p, {0.80, 0.94, 0.06}, {1.52, 1.49, 1.87});
            const auto ribs = RoundedBox(p, {-1.36, 0.87, -0.38}, {0.62, 0.51, 0.98}, 0.28);
            const auto rock = SmoothUnion(SmoothUnion(mass, outcrop, 0.28), ribs, 0.17);
            const auto ground = Plane(p, {0.0, -0.89, 0.0}, {0.03, -1.0, 0.07});
            const auto shell = SmoothIntersection(rock, ground, 0.12);

            // Two connected tunnel segments open onto opposite sides.
            // A third portal meets them through a side gallery, rather than intersecting a hollow shell.
            const Vec3 junction{-0.22, 0.54, -0.45}, bend{1.06, 0.60, 0.19};
            const auto entrance = Capsule(p, {-0.82, 0.54, -3.56}, junction, 0.64);
            const auto exit = Capsule(p, junction, {0.54, 0.70, 3.56}, 0.64);
            const auto gallery = Capsule(p, junction, bend, 0.56);
            const auto sideExit = Capsule(p, bend, {3.55, 0.60, 0.94}, 0.56);
            const auto passages = SmoothUnion(SmoothUnion(entrance, exit, 0.22),
                                               SmoothUnion(gallery, sideExit, 0.18), 0.25);
            return SmoothDifference(shell, passages, 0.12);
        }
        case Preset::FloatingIsland:
        {
            using namespace Shapes;
            const auto table = RoundedBox(p, {-0.35, 0.77, 0.03}, {1.57, 0.25, 1.03}, 0.34);
            const auto ledge = Ellipsoid(p, {1.12, 0.80, 0.18}, {1.36, 0.64, 1.26});
            const auto shelf = SmoothUnion(table, ledge, 0.33);
            const auto spire = CappedConeY(p, {-0.47, -0.17, 0.10}, 1.081, 0.21, 1.49);
            const auto buttress = Capsule(p, {-1.43, -0.44, 0.24}, {-0.88, 0.39, 0.15}, 0.33);
            const auto body = SmoothUnion(shelf, SmoothUnion(spire, buttress, 0.30), 0.37);

            // The strip facing negative Z has a concave, roofed notch.
            const auto undercut = Capsule(p, {0.94, -0.48, -1.88}, {0.16, 0.04, -0.30}, 0.62);
            return SmoothDifference(body, undercut, 0.13);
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
