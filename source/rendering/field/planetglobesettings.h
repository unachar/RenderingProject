#pragma once

#include <algorithm>
#include <cmath>

namespace UnifiedField::PlanetGlobe
{
    enum class CameraNavigationMode : int
    {
        Standard = 0,
        Planet = 1,
    };

    struct Settings
    {
        float AtmosphereIntensity = 1.0f;
        float HazeDensity = 1.0f;
        float OrbitalCloudCoverage = 0.48f;
        float RiverStrength = 1.0f;
        float CliffStrataStrength = 1.0f;
        float RockDensity = 1.0f;
        float ForestDensity = 1.0f;
        float LodDetailPixels = 48.0f;
        float SeaLevelOffsetMetres = 0.0f;

        bool EnableWater = true;
        bool EnableRocks = true;
        bool EnableTrees = true;
        bool EnableAtmosphere = true;
        bool EnableOrbitalClouds = true;
        bool FreezeLod = false;
        CameraNavigationMode CameraMode = CameraNavigationMode::Planet;

        bool UseManualSun = false;
        float ManualSunElevationDeg = 18.0f;
        float ManualSunAzimuthDeg = 35.0f;
    };

    inline Settings& GetSettings() noexcept
    {
        static Settings instance{};
        return instance;
    }

    inline bool IsPlanetCameraModeEnabled() noexcept
    {
        return GetSettings().CameraMode == CameraNavigationMode::Planet;
    }

    inline void Sanitize(Settings& settings) noexcept
    {
        settings.AtmosphereIntensity = std::clamp(settings.AtmosphereIntensity, 0.0f, 3.0f);
        settings.HazeDensity = std::clamp(settings.HazeDensity, 0.0f, 3.0f);
        settings.OrbitalCloudCoverage = std::clamp(settings.OrbitalCloudCoverage, 0.0f, 1.0f);
        settings.RiverStrength = std::clamp(settings.RiverStrength, 0.0f, 1.5f);
        settings.CliffStrataStrength = std::clamp(settings.CliffStrataStrength, 0.0f, 1.5f);
        settings.RockDensity = std::clamp(settings.RockDensity, 0.0f, 2.0f);
        settings.ForestDensity = std::clamp(settings.ForestDensity, 0.0f, 2.0f);
        settings.LodDetailPixels = std::clamp(settings.LodDetailPixels, 18.0f, 128.0f);
        settings.SeaLevelOffsetMetres = std::clamp(settings.SeaLevelOffsetMetres, -500.0f, 500.0f);
        settings.ManualSunElevationDeg = std::clamp(settings.ManualSunElevationDeg, -20.0f, 89.0f);
        settings.ManualSunAzimuthDeg = std::clamp(settings.ManualSunAzimuthDeg, -180.0f, 180.0f);
    }

    inline void ResolveManualSunDirection(const Settings& settings, float& outX, float& outY, float& outZ) noexcept
    {
        constexpr float degreesToRadians = 0.017453292519943295f;
        const float elevation = settings.ManualSunElevationDeg * degreesToRadians;
        const float azimuth = settings.ManualSunAzimuthDeg * degreesToRadians;
        const float horizontal = std::cos(elevation);

        outX = horizontal * std::sin(azimuth);
        outY = std::sin(elevation);
        outZ = horizontal * std::cos(azimuth);
    }
}
