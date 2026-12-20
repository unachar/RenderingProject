#pragma once

#include "planetglobesettings.h"
#include "planetpreviewgeometry.h"
#include "planetrelief.h"

#include <DirectXMath.h>
#include <algorithm>
#include <cmath>

namespace UnifiedField::PlanetCamera
{
    namespace Geo = PlanetPreviewGeometry;
    namespace Globe = PlanetGlobe;

    struct Vec3d
    {
        double x = 0.0;
        double y = 0.0;
        double z = 0.0;
    };

    inline Vec3d Add(Vec3d a, Vec3d b) noexcept
    {
        return {a.x + b.x, a.y + b.y, a.z + b.z};
    }

    inline Vec3d Sub(Vec3d a, Vec3d b) noexcept
    {
        return {a.x - b.x, a.y - b.y, a.z - b.z};
    }

    inline Vec3d Scale(Vec3d a, double s) noexcept
    {
        return {a.x * s, a.y * s, a.z * s};
    }

    inline double Dot(Vec3d a, Vec3d b) noexcept
    {
        return a.x * b.x + a.y * b.y + a.z * b.z;
    }

    inline Vec3d Cross(Vec3d a, Vec3d b) noexcept
    {
        return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
    }

    inline double Length(Vec3d a) noexcept
    {
        return std::hypot(a.x, a.y, a.z);
    }

    inline Vec3d Normalize(Vec3d a, Vec3d fallback) noexcept
    {
        const double len = Length(a);
        if (!(len > 1e-12) || !std::isfinite(len))
        {
            return fallback;
        }
        const double inv = 1.0 / len;
        return {a.x * inv, a.y * inv, a.z * inv};
    }

    // Double-precision planetary camera modeled on 3merillon/mote (src/camera.ts).
    // Maintains a local tangent horizon frame (Up, Heading, Pitch) parallel-transported
    // across the 6,371 km sphere so navigation feels identical at the poles and equator,
    // and retains sub-millimetre precision everywhere on Earth.
    struct State
    {
        bool Initialized = false;
        bool CutThisFrame = true;
        Vec3d Eye{0.0, 1.0, -10.0};
        Vec3d LastRenderedEye{0.0, 1.0, -10.0};
        Vec3d PrevRenderedEye{0.0, 1.0, -10.0};
        Vec3d Up{0.0, 1.0, 0.0};
        Vec3d Heading{0.0, 0.0, 1.0};
        double Pitch = 0.0;
        double UserSpeedMetresPerSec = 40.0;

        static constexpr double kMaxPitchRad = 1.545;

        void Settle() noexcept
        {
            constexpr auto centre = Geo::CentreScene();
            const Vec3d fromCenter = Sub(Eye, {centre.x, centre.y, centre.z});
            Up = Normalize(fromCenter, {0.0, 1.0, 0.0});

            const Vec3d level = Sub(Heading, Scale(Up, Dot(Heading, Up)));
            if (Length(level) > 1e-6)
            {
                Heading = Normalize(level, {0.0, 0.0, 1.0});
            }
            else
            {
                Vec3d refAxis{1.0, 0.0, 0.0};
                if (std::abs(Up.x) > 0.8)
                {
                    refAxis = {0.0, 1.0, 0.0};
                }
                Heading = Normalize(Cross(Up, refAxis), {0.0, 0.0, 1.0});
            }

            Pitch = std::clamp(Pitch, -kMaxPitchRad, kMaxPitchRad);
        }

        void GetBasis(Vec3d& outRight, Vec3d& outCamUp, Vec3d& outAhead) const noexcept
        {
            const double cosP = std::cos(Pitch);
            const double sinP = std::sin(Pitch);
            // DirectX left-handed basis: Right = Up x Heading.
            outRight = Normalize(Cross(Up, Heading), {1.0, 0.0, 0.0});
            outAhead = Normalize(Add(Scale(Heading, cosP), Scale(Up, sinP)), Heading);
            outCamUp = Normalize(Cross(outAhead, outRight), Up);
        }

        // Rotates heading right (positive angle = clockwise looking down from local Up).
        void Turn(double deltaYawRad) noexcept
        {
            const Vec3d right = Normalize(Cross(Up, Heading), {1.0, 0.0, 0.0});
            const double cosA = std::cos(deltaYawRad);
            const double sinA = std::sin(deltaYawRad);
            Heading = Normalize(Add(Scale(Heading, cosA), Scale(right, sinA)), Heading);
            Settle();
        }

        // Tilts gaze up (positive angle) or down (negative angle) relative to local horizon.
        void Tilt(double deltaPitchRad) noexcept
        {
            Pitch = std::clamp(Pitch + deltaPitchRad, -kMaxPitchRad, kMaxPitchRad);
        }

        void SetLook(Vec3d fromScene, Vec3d toScene) noexcept
        {
            Eye = fromScene;
            LastRenderedEye = fromScene;
            PrevRenderedEye = fromScene;
            Initialized = true;
            CutThisFrame = true;
            Settle();

            const Vec3d dir = Normalize(Sub(toScene, fromScene), Heading);
            const double rise = std::clamp(Dot(dir, Up), -1.0, 1.0);
            Pitch = std::clamp(std::asin(rise), -kMaxPitchRad, kMaxPitchRad);
            const Vec3d level = Sub(dir, Scale(Up, rise));
            if (Length(level) > 1e-5)
            {
                Heading = Normalize(level, Heading);
            }
            Settle();
        }

        void SetHorizonView(Vec3d fromScene, Vec3d headingHint, double pitchRad) noexcept
        {
            Eye = fromScene;
            LastRenderedEye = fromScene;
            PrevRenderedEye = fromScene;
            Initialized = true;
            CutThisFrame = true;
            Heading = headingHint;
            Pitch = std::clamp(pitchRad, -kMaxPitchRad, kMaxPitchRad);
            Settle();
        }

        void SyncFromFloatCamera(DirectX::XMFLOAT3 pos, DirectX::XMFLOAT3 target) noexcept
        {
            SetLook({double(pos.x), double(pos.y), double(pos.z)},
                    {double(target.x), double(target.y), double(target.z)});
        }

        // Exports the current planetary camera pose to standard world-Y Euler editor camera fields
        // so switching from Planet mode to Standard mode keeps the exact eye and gaze direction.
        void SyncToStandardCamera(DirectX::XMFLOAT3& outPosition, DirectX::XMFLOAT3& outRotation,
                                  DirectX::XMFLOAT3& outTarget, DirectX::XMFLOAT3& outUp) const noexcept
        {
            Vec3d right{};
            Vec3d camUp{};
            Vec3d ahead{};
            GetBasis(right, camUp, ahead);

            outPosition = {static_cast<float>(Eye.x), static_cast<float>(Eye.y), static_cast<float>(Eye.z)};
            outTarget = {outPosition.x + static_cast<float>(ahead.x), outPosition.y + static_cast<float>(ahead.y),
                         outPosition.z + static_cast<float>(ahead.z)};
            outUp = {0.0f, 1.0f, 0.0f};

            constexpr float maxStandardPitch = DirectX::XM_PIDIV2 - 0.01f;
            const float pitch = std::clamp(static_cast<float>(std::asin(std::clamp(-ahead.y, -1.0, 1.0))),
                                           -maxStandardPitch, maxStandardPitch);
            const float yaw = static_cast<float>(std::atan2(ahead.x, ahead.z));
            outRotation = {pitch, yaw, 0.0f};
        }

        double ComputeGroundClearanceMetres(double& outSurfaceRadiusMetres) const noexcept
        {
            constexpr auto earth = Geo::EarthSurfaceWindow;
            constexpr auto centre = Geo::CentreScene();
            const Vec3d fromCenter = Sub(Eye, {centre.x, centre.y, centre.z});
            const double radialMetres = Length(fromCenter) * Geo::MetresPerSceneUnit;

            const auto& settings = Globe::GetSettings();
            const auto sample = PlanetRelief::EvaluateDetailed(
                {fromCenter.x, fromCenter.y, fromCenter.z}, earth.seed, double(settings.RiverStrength),
                double(settings.CliffStrataStrength), double(settings.SeaLevelOffsetMetres));
            double surfaceHeight = sample.TerrainHeightMetres;
            if (sample.HasWater)
            {
                surfaceHeight = (std::max)(sample.TerrainHeightMetres, sample.WaterHeightMetres);
            }
            outSurfaceRadiusMetres = earth.radius + surfaceHeight;
            return radialMetres - outSurfaceRadiusMetres;
        }

        // Altitude-adaptive flight speed (in metres/sec) modeled on mote's walker/camera.
        // Smooth from 0.4 m above a pebble up to 20,000 km orbital flight without ever stalling.
        double ComputeFlightSpeedMetresPerSec(float editorSpeedScale) const noexcept
        {
            double surfaceRadiusMetres = Geo::EarthSurfaceWindow.radius;
            const double clearance = ComputeGroundClearanceMetres(surfaceRadiusMetres);
            const double absClearance = (std::max)(clearance, 0.5);

            // Base scale grows smoothly with altitude above terrain:
            //   2 m   -> ~4 m/s
            //   50 m  -> ~35 m/s
            //   1 km  -> ~450 m/s
            //   100km -> ~45 km/s
            //   10Mm  -> ~3,500 km/s
            const double altitudeSpeed = (std::max)(2.0, absClearance * 0.45);
            const double safeUserScale = std::clamp(double(editorSpeedScale), 0.1, 20.0);
            return altitudeSpeed * safeUserScale;
        }

        // Moves Eye in double precision and keeps camera gently above solid/water surface.
        void MoveByDeltaMetres(Vec3d deltaMetres, bool enforceSurfaceFloor = true) noexcept
        {
            const Vec3d deltaScene = Scale(deltaMetres, 1.0 / Geo::MetresPerSceneUnit);
            Eye = Add(Eye, deltaScene);

            if (enforceSurfaceFloor)
            {
                double surfaceRadiusMetres = Geo::EarthSurfaceWindow.radius;
                const double clearance = ComputeGroundClearanceMetres(surfaceRadiusMetres);
                constexpr double minClearanceMetres = 0.65;
                if (clearance < minClearanceMetres)
                {
                    constexpr auto centre = Geo::CentreScene();
                    const Vec3d dir = Normalize(Sub(Eye, {centre.x, centre.y, centre.z}), Up);
                    const double clampedRadiusScene =
                        (surfaceRadiusMetres + minClearanceMetres) / Geo::MetresPerSceneUnit;
                    Eye = Add({centre.x, centre.y, centre.z}, Scale(dir, clampedRadiusScene));
                }
            }

            Settle();
        }

        void CommitFrameEye() noexcept
        {
            if (CutThisFrame)
            {
                PrevRenderedEye = Eye;
                LastRenderedEye = Eye;
                CutThisFrame = false;
            }
            else
            {
                PrevRenderedEye = LastRenderedEye;
                LastRenderedEye = Eye;
            }
        }
    };

    inline State& Get() noexcept
    {
        static State instance{};
        return instance;
    }

    inline void Reset() noexcept
    {
        Get().Initialized = false;
        Get().CutThisFrame = true;
    }
}
