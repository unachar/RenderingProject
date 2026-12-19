#pragma once

#include "planetatmosphereframe.h"
#include "planetrelief.h"

#include <cmath>
#include <cstdint>

namespace UnifiedField::PlanetPreviewGeometry
{
    // Fixed scene convention for PlanetSurfaceWindow only. Not a global
    // engine units/planet setting: leave the legacy cap and flat media alone.
    inline constexpr PlanetField::Planet EarthSurfaceWindow{6371000.0, PlanetRelief::MaxHeightMetres, 23, 0};
    inline constexpr double MetresPerSceneUnit = 4096.0;
    inline constexpr PlanetField::Lattice SceneLattice{MetresPerSceneUnit};

    // Mean sea level on the +Y side sits at the scene origin. Everywhere
    // else uses the same centre and axes, not the camera's current local up.
    [[nodiscard]] constexpr Vec3 CentreScene() noexcept
    {
        return {0, -EarthSurfaceWindow.radius / MetresPerSceneUnit, 0};
    }

    // Convert absolute scene units to the shared integer key + metre residual.
    // This retains representable sub-cell displacements. It cannot recover
    // positions that were previously rounded away by an ECS float transform.
    [[nodiscard]] inline bool EncodeScenePosition(Vec3 scene, PlanetFrame::Position& out) noexcept
    {
        const auto axis = [](double value, std::int64_t& index, double& metres)
        {
            constexpr double bound = static_cast<double>(PlanetField::Lattice::MaxIndex);
            if (!std::isfinite(value))
                return false;
            double cell = std::floor(value);
            if (value - cell >= 0.5)
                ++cell;
            if (!(cell >= -bound && cell <= bound))
                return false;
            index = static_cast<std::int64_t>(cell);
            metres = (value - cell) * MetresPerSceneUnit;
            return true;
        };
        PlanetFrame::Position encoded;
        if (!axis(scene.x, encoded.key.x, encoded.metres.x) ||
            !axis(scene.y, encoded.key.y, encoded.metres.y) ||
            !axis(scene.z, encoded.key.z, encoded.metres.z))
            return false;
        out = encoded;
        return true;
    }

    // Clip-space projection is not involved. A generated mesh retains its
    // small local vertex offsets; this function places only its anchor.
    [[nodiscard]] inline bool MeshAnchorScene(Vec3 planetLocalMetres, double stepMetres,
                                              PlanetFrame::RenderVec3& out) noexcept
    {
        constexpr auto centre = CentreScene();
        const Vec3 sceneMetres{planetLocalMetres.x, planetLocalMetres.y + centre.y * MetresPerSceneUnit,
                               planetLocalMetres.z};
        PlanetFrame::RenderVec3 metres;
        if (PlanetFrame::ToRenderFloat(sceneMetres, stepMetres, metres) != PlanetFrame::Status::Ok)
            return false;
        constexpr float unitsPerMetre = 1.0f / static_cast<float>(MetresPerSceneUnit);
        out = {metres.x * unitsPerMetre, metres.y * unitsPerMetre, metres.z * unitsPerMetre};
        return true;
    }

    // This radius is the sea-level optical datum, not the guaranteed solid
    // inner sphere. Thickness is authored in metres, independent of relief.
    [[nodiscard]] constexpr PlanetAtmosphereFrame::Shell OpticalShell(double thicknessMetres) noexcept
    {
        return {EarthSurfaceWindow.radius, thicknessMetres, MetresPerSceneUnit};
    }

    // Explicit opt-in builder for an actual ray origin. It does not select a
    // render path or bind any LUT. A negative altitude is kept, and Clip will
    // report BelowGround rather than substitute a world-Y fallback.
    [[nodiscard]] inline PlanetAtmosphereFrame::Status BuildOpticalFrame(
        Vec3 sceneOrigin, double thicknessMetres, double requiredAltitudeStepMetres,
        PlanetAtmosphereFrame::ShaderFrame& out) noexcept
    {
        PlanetFrame::Position origin, centre;
        if (!EncodeScenePosition(sceneOrigin, origin) || !EncodeScenePosition(CentreScene(), centre))
            return PlanetAtmosphereFrame::Status::InvalidInput;
        return PlanetAtmosphereFrame::Build(OpticalShell(thicknessMetres), SceneLattice, origin, centre,
                                            requiredAltitudeStepMetres, out);
    }
}
