#pragma once

#include "fieldrecipe.h"
#include "planetadaptivedemo.h"
#include "planetadaptiveearthwindow.h"
#include "planetclosedearth.h"
#include "planetnestedearth.h"
#include "planetpatchpreview.h"

#include <utility>

namespace UnifiedField::FieldStudioBake
{
    enum class Planet { Off, Baked, Thermal, Hydraulic, AdaptiveAsteroid, AdaptiveEarthWindow, ClosedEarthGlobe,
                       NestedEarthGlobe };

    constexpr bool IsFixedEarth(Planet mode) noexcept
    {
        return mode == Planet::AdaptiveEarthWindow || mode == Planet::ClosedEarthGlobe ||
               mode == Planet::NestedEarthGlobe;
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
        }
        return "";
    }

    [[nodiscard]] inline FieldSurface::Status Build(Planet mode, const FieldRecipes::Recipe& recipe,
                                                   FieldSurface::Mesh& output,
                                                   PlanetNestedEarth::Focus nestedFocus = {})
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
        {
            FieldSurface::Mesh mesh;
            PlanetClosedEarth::Status status;
            if (mode == Planet::NestedEarthGlobe)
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
