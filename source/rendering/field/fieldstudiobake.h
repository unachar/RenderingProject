#pragma once

#include "fieldrecipe.h"
#include "planetadaptivedemo.h"
#include "planetadaptiveearthwindow.h"
#include "planetclosedearth.h"
#include "planetnestedearth.h"
#include "planetmultifaceearth.h"
#include "planetpatchpreview.h"

#include <cmath>
#include <utility>

namespace UnifiedField::FieldStudioBake
{
    enum class Planet { Off, Baked, Thermal, Hydraulic, AdaptiveAsteroid, AdaptiveEarthWindow, ClosedEarthGlobe,
                       NestedEarthGlobe, CrossFaceEarthGlobe };

    struct GlobeFocus
    {
        // Right-handed editor convention: 0 longitude looks toward -Z, +90 toward +X.
        float longitude = 0.0f;
        float latitude = 0.0f;
    };

    inline bool SameFocus(GlobeFocus a, GlobeFocus b) noexcept
    {
        if (a.latitude != b.latitude) return false;
        if (a.latitude == 90.0f || a.latitude == -90.0f) return true;
        return a.longitude == b.longitude ||
               (std::abs(a.longitude) == 180.0f && std::abs(b.longitude) == 180.0f);
    }

    inline bool TryDirection(GlobeFocus focus, Vec3& direction) noexcept
    {
        if (!std::isfinite(focus.longitude) || !std::isfinite(focus.latitude) ||
            std::abs(focus.longitude) > 180.0f || std::abs(focus.latitude) > 90.0f)
            return false;
        if (std::abs(focus.latitude) == 90.0f)
            direction = {0, focus.latitude > 0 ? 1.0 : -1.0, 0};
        else
        {
            constexpr double radians = 0.01745329251994329577;
            const double lon = (focus.longitude == -180.0f ? 180.0f : focus.longitude) * radians;
            const double lat = focus.latitude * radians;
            const double horizontal = std::cos(lat);
            direction = {horizontal*std::sin(lon), std::sin(lat), -horizontal*std::cos(lon)};
        }
        return true;
    }

    constexpr bool IsFixedEarth(Planet mode) noexcept
    {
        return mode == Planet::AdaptiveEarthWindow || mode == Planet::ClosedEarthGlobe ||
               mode == Planet::NestedEarthGlobe || mode == Planet::CrossFaceEarthGlobe;
    }

    inline const char* Label(Planet mode, FieldPresets::Preset shape)
    {
        switch (mode)
        {
        case Planet::Off: return FieldPresets::Name(shape);
        case Planet::Baked: return PlanetPatchPreview::Name;
        case Planet::Thermal: return PlanetPatchPreview::ThermalName;
        case Planet::Hydraulic: return PlanetPatchPreview::HydraulicName;
        case Planet::AdaptiveAsteroid: return PlanetAdaptiveDemo::Name;
        case Planet::AdaptiveEarthWindow: return PlanetAdaptiveEarthWindow::Name;
        case Planet::ClosedEarthGlobe: return "Earth-like Globe (Fixed 2:1 LOD)";
        case Planet::NestedEarthGlobe: return "Earth-like Globe (Nested Ground Region)";
        case Planet::CrossFaceEarthGlobe: return "Earth-like Globe (Cross-Face Detail)";
        }
        return "";
    }

    [[nodiscard]] inline FieldSurface::Status Build(Planet mode, const FieldRecipes::Recipe& recipe,
                                                   FieldSurface::Mesh& output,
                                                   PlanetNestedEarth::Focus nestedFocus = {},
                                                   GlobeFocus globeFocus = {})
    {
        switch (mode)
        {
        case Planet::Off: return FieldRecipes::Build(recipe, output);
        case Planet::Baked: return PlanetPatchPreview::Build(output);
        case Planet::Thermal: return PlanetPatchPreview::BuildThermal(output);
        case Planet::Hydraulic: return PlanetPatchPreview::BuildHydraulic(output);
        case Planet::AdaptiveEarthWindow:
            // Show the land sample here, not the PositiveY sea-floor fixture.
            return PlanetAdaptiveEarthWindow::Build(output, PlanetAdaptiveEarthWindow::Orientation::NegativeZ);
        case Planet::ClosedEarthGlobe:
        case Planet::NestedEarthGlobe:
        case Planet::CrossFaceEarthGlobe:
        {
            FieldSurface::Mesh mesh;
            PlanetClosedEarth::Status status;
            if (mode == Planet::CrossFaceEarthGlobe)
            {
                PlanetMultiFaceEarth::Request request;
                if (!TryDirection(globeFocus, request.direction))
                    return FieldSurface::Status::InvalidGrid;
                PlanetMultiFaceEarth::Result result;
                status = PlanetMultiFaceEarth::Build(result, request);
                if (status == PlanetMultiFaceEarth::Status::Ok)
                    mesh = std::move(result.mesh);
            }
            else if (mode == Planet::NestedEarthGlobe)
            {
                PlanetNestedEarth::Result result;
                PlanetNestedEarth::Request request;
                request.focus = nestedFocus;
                status = PlanetNestedEarth::Build(result, request);
                if (status == PlanetNestedEarth::Status::Ok)
                    mesh = std::move(result.mesh);
            }
            else
            {
                PlanetClosedEarth::Result result;
                status = PlanetClosedEarth::Build(result);
                if (status == PlanetClosedEarth::Status::Ok)
                    mesh = std::move(result.mesh);
            }
            if (status != PlanetClosedEarth::Status::Ok)
                return status == PlanetClosedEarth::Status::LimitExceeded ? FieldSurface::Status::LimitExceeded
                                                                          : FieldSurface::Status::InvalidSample;
            // A small placeable model. Keep the physical-scale builder
            // untouched and never treat this mesh as the atmospheric datum.
            constexpr double meshRadius = PlanetPreviewGeometry::EarthSurfaceWindow.radius /
                                          PlanetPreviewGeometry::MetresPerSceneUnit;
            for (auto& vertex : mesh.vertices)
            {
                auto& pos = vertex.position;
                pos = {pos.x * (4.0 / meshRadius),pos.y * (4.0 / meshRadius),pos.z * (4.0 / meshRadius)};
            }
            output = std::move(mesh);
            return FieldSurface::Status::Ok;
        }
        case Planet::AdaptiveAsteroid:
        {
            using Adaptive = PlanetAdaptiveSurface::Status;
            PlanetAdaptiveSurface::Result result;
            const auto status = PlanetAdaptiveDemo::Build(result);
            if (status != Adaptive::Ok)
                return status == Adaptive::LimitExceeded ? FieldSurface::Status::LimitExceeded
                                                        : FieldSurface::Status::InvalidSample;
            output = std::move(result.mesh);
            return FieldSurface::Status::Ok;
        }
        }
        return FieldSurface::Status::InvalidGrid;
    }
}
