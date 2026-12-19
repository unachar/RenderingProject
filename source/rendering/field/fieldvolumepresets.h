#pragma once

#include "fieldvolumeray.h"
#include "../../procedural/noise.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace UnifiedField::FieldVolumePresets
{
    inline constexpr char NebulaName[] = "Glowing Nebula";
    inline constexpr double NebulaPeakExtinctionPerMetre = 0.10;
    inline constexpr double NebulaSourceRadiance = 3.0;
    inline constexpr double NebulaMaxEmissionIntensity = 8.0;

    enum class ColorChannel : std::uint8_t { Red, Green, Blue };

    struct NebulaSettings
    {
        Vec3 centre{};
        Vec3 halfExtentMetres{48.0, 30.0, 34.0};
        std::uint32_t seed = 23u;
        double emissionIntensity = 1.0; // Multiplies emission only; not an image exposure control.
    };

    struct NebulaSample
    {
        Sample extinction = Sample::ExtinctionPerMetre(0.0);
        std::array<Sample, 3> emission{Sample::EmissionCoefficient(0.0), Sample::EmissionCoefficient(0.0),
                                       Sample::EmissionCoefficient(0.0)};

        static NebulaSample Invalid() noexcept
        {
            const auto bad = Sample::EmissionCoefficient(-1.0);
            return {Sample::ExtinctionPerMetre(-1.0), {bad, bad, bad}};
        }

        FieldVolumeRay::OpticalSample Optical(ColorChannel channel) const noexcept
        {
            FieldVolumeRay::OpticalSample optical;
            const auto i = static_cast<std::size_t>(channel);
            if (i >= emission.size())
            {
                optical.extinction = Sample::ExtinctionPerMetre(-1.0);
                optical.emission = Sample::EmissionCoefficient(-1.0);
                return optical;
            }
            optical.extinction = extinction;
            optical.emission = emission[i];
            return optical;
        }
    };

    namespace NebulaDetail
    {
        inline double Smooth(double lo, double hi, double x) noexcept
        {
            const double t = std::clamp((x - lo) / (hi - lo), 0.0, 1.0);
            return t * t * (3.0 - 2.0 * t);
        }

        inline double Noise(Vec3 p, std::uint32_t seed, float frequency, int octaves,
                            ProcStudio::FractalType fractal = ProcStudio::FractalType::FBm) noexcept
        {
            ProcStudio::NoiseParams params;
            params.Seed = seed;
            params.Fractal = fractal;
            params.Frequency = frequency;
            params.Octaves = octaves;
            return ProcStudio::FractalNoise(params, static_cast<float>(p.x), static_cast<float>(p.y),
                                           static_cast<float>(p.z), false);
        }

        inline bool ValidExtent(double x) noexcept
        {
            return x >= 0.5 && x <= 8192.0;
        }
    }

    // Stylized scene-scale emissive dust, not a model of ionized gas. Samples
    // carry absorption and independent emitted radiance; there is no incident
    // lighting, scattering, or volume integration in this sampler. Support
    // is an ellipsoid in a local metre-based frame, exactly vacuum at its edge.
    class GlowingNebula
    {
      public:
        explicit GlowingNebula(NebulaSettings settings = {}) noexcept : settings_(settings)
        {
            const Vec3 c = settings_.centre, h = settings_.halfExtentMetres;
            if (!UnifiedField::Detail::Finite(c) || !NebulaDetail::ValidExtent(h.x) ||
                !NebulaDetail::ValidExtent(h.y) || !NebulaDetail::ValidExtent(h.z) ||
                !(settings_.emissionIntensity >= 0.0 && settings_.emissionIntensity <= NebulaMaxEmissionIntensity))
                return;
            lo_ = {c.x - h.x, c.y - h.y, c.z - h.z};
            hi_ = {c.x + h.x, c.y + h.y, c.z + h.z};
            valid_ = UnifiedField::Detail::Finite(lo_) && UnifiedField::Detail::Finite(hi_) &&
                     lo_.x < c.x && c.x < hi_.x && lo_.y < c.y && c.y < hi_.y && lo_.z < c.z && c.z < hi_.z;
        }

        bool IsValid() const noexcept { return valid_; }

        bool Bounds(Vec3& lower, Vec3& upper) const noexcept
        {
            if (!valid_)
                return false;
            lower = lo_;
            upper = hi_;
            return true;
        }

        NebulaSample Evaluate(Vec3 p) const noexcept
        {
            if (!valid_ || !UnifiedField::Detail::Finite(p))
                return NebulaSample::Invalid();
            if (p.x <= lo_.x || p.x >= hi_.x || p.y <= lo_.y || p.y >= hi_.y || p.z <= lo_.z || p.z >= hi_.z)
                return {};
            const Vec3 c = settings_.centre, h = settings_.halfExtentMetres;
            const Vec3 d{(p.x - c.x) / h.x, (p.y - c.y) / h.y, (p.z - c.z) / h.z};
            const double edge = 1.0 - (d.x * d.x + d.y * d.y + d.z * d.z);
            if (!(edge > 0.0))
                return {};
            const double envelope = NebulaDetail::Smooth(0.0, 0.48, edge);
            const auto seed = settings_.seed;
            constexpr double warp = 0.19;
            const Vec3 q{d.x + warp * (2.0 * NebulaDetail::Noise(d, seed ^ 0x31ac4e71u, 2.2f, 2) - 1.0),
                         d.y + warp * (2.0 * NebulaDetail::Noise(d, seed ^ 0x5c9e3109u, 2.2f, 2) - 1.0),
                         d.z + warp * (2.0 * NebulaDetail::Noise(d, seed ^ 0xa33b7685u, 2.2f, 2) - 1.0)};
            const double broad = NebulaDetail::Noise(q, seed ^ 0xf17d2b13u, 2.75f, 4);
            const double wisps = NebulaDetail::Noise(q, seed ^ 0x92c478e9u, 7.0f, 4, ProcStudio::FractalType::Ridged);
            const double ribbonAxis = q.y + 0.34 * std::sin(4.2 * q.x - 2.8 * q.z) + 0.27 * q.x * q.z;
            const double ribbon = 1.0 - NebulaDetail::Smooth(0.03, 0.51, std::abs(ribbonAxis));
            const double density = std::clamp(envelope * (0.07 + 0.22 * broad + 0.71 * ribbon * (0.27 + 0.73 * wisps)),
                                              0.0, 1.0);
            const double extinction = NebulaPeakExtinctionPerMetre * density;

            // A cool dusty tail and warm luminous knots share optical density.
            // Clamp the palette blend so each emitted channel is bounded by
            // extinction * NebulaSourceRadiance * emissionIntensity.
            const double hue = NebulaDetail::Smooth(0.40, 0.81, 0.45 * broad + 0.55 * (0.5 + 0.5 * q.x));
            const std::array<double, 3> palette{0.18 + 0.82 * hue, 0.45 - 0.19 * hue, 1.0 - 0.87 * hue};
            const double glow = (0.26 + 0.74 * ribbon) *
                                (0.34 + 0.66 * NebulaDetail::Smooth(0.15, 0.80, 0.62 * wisps + 0.38 * broad));
            const double emission = extinction * (NebulaSourceRadiance * settings_.emissionIntensity) * glow;
            return {Sample::ExtinctionPerMetre(extinction),
                    {Sample::EmissionCoefficient(emission * palette[0]), Sample::EmissionCoefficient(emission * palette[1]),
                     Sample::EmissionCoefficient(emission * palette[2])}};
        }

      private:
        NebulaSettings settings_;
        Vec3 lo_{}, hi_{};
        bool valid_ = false;
    };
}
