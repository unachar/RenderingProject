#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>

// Portable CPU reference for one linear radiance channel along a view ray.
// Grey or RGB applications may evaluate the channel independently. This is not
// a renderer and neither samples fields nor traces light/visibility itself.
namespace VolumeOptics
{
    struct Segment
    {
        double lengthMetres = 0;
        double absorptionPerMetre = 0;
        double scatteringPerMetre = 0;
        // Emission source (radiance / m), independent of absorption/scattering.
        double emissionPerMetre = 0;
        // Angularly integrated unoccluded incident radiance of a directional light.
        double incident = 0;
        // Light-path transmittance times visibility, supplied by the caller.
        double lightThroughput = 1;
        // Dot(camera-to-sample unit direction, sample-to-light unit direction).
        double cosTheta = 0;
        double asymmetry = 0;
    };

    struct Result
    {
        double transmittance = 1;
        double mediumRadiance = 0;
        double radiance = 0; // mediumRadiance + transmittance × background (before rounding)
    };

    inline constexpr std::size_t MaxSegments = 65536;
    enum class Status { Ok, InvalidInput, BudgetExceeded, NonRepresentable };

    // Normalized per steradian. Signs match CloudHGg (CloudMedium.hlsli) and
    // PrepareFogHG (AdvancedEffectsCS.hlsl). The reference does not clamp valid g.
    inline double HenyeyGreenstein(double cosTheta, double g) noexcept
    {
        if (!(cosTheta >= -1 && cosTheta <= 1 && g > -1 && g < 1))
            return std::numeric_limits<double>::quiet_NaN();
        constexpr double invFourPi = 0.07957747154594766788444188;
        const double magnitude = std::abs(g);
        const double aligned = g < 0 ? -cosTheta : cosTheta;
        const double delta = 1 - magnitude;
        const double denominator = std::fma(2 * magnitude, 1 - aligned, delta * delta);
        return invFourPi * delta * (1 + magnitude) / (denominator * std::sqrt(denominator));
    }

    namespace Detail
    {
        inline bool Nonnegative(double value) noexcept { return value >= 0 && std::isfinite(value); }

        inline bool Valid(const Segment& s) noexcept
        {
            return Nonnegative(s.lengthMetres) && Nonnegative(s.absorptionPerMetre) &&
                   Nonnegative(s.scatteringPerMetre) && Nonnegative(s.emissionPerMetre) &&
                   Nonnegative(s.incident) && s.lightThroughput >= 0 && s.lightThroughput <= 1 &&
                   s.cosTheta >= -1 && s.cosTheta <= 1 && s.asymmetry > -1 && s.asymmetry < 1;
        }

        // Keep normalized exponents until the final rounding. This multiplies
        // large sources by small throughput without overflow, and avoids rounding
        // camera T to zero before applying it to the local source.
        template<class... Factors>
        inline double AttenuatedProduct(double depth, Factors... factors) noexcept
        {
            // With at most five finite binary64 factors, exp(-8192) times
            // their maximum product still rounds to zero.
            static_assert(sizeof...(Factors) <= 5, "attenuation cutoff assumes at most five factors");
            if (depth > 8192 || ((factors == 0) || ...))
                return 0;
            int exponent = 0;
            double mantissa = 1;
            if (depth > 600)
            {
                constexpr double log2 = 0.6931471805599453094172321;
                const auto power = static_cast<int>(depth / log2);
                exponent = -power;
                mantissa = std::exp(-std::fma(-double(power), log2, depth));
            }
            else
                mantissa = std::exp(-depth);
            const auto multiply = [&](double value)
            {
                int e;
                mantissa *= std::frexp(value, &e);
                exponent += e;
            };
            (multiply(factors), ...);
            return std::scalbn(mantissa, exponent);
        }

        struct CompensatedSum
        {
            double value = 0;
            double residual = 0;

            void Add(double term) noexcept
            {
                if (!std::isfinite(term) || !std::isfinite(value))
                {
                    value += term;
                    return;
                }
                const double corrected = term - residual;
                const double next = value + corrected;
                if (std::isfinite(next))
                    residual = (next - value) - corrected;
                value = next;
            }
        };
    }

    // Ordered camera-to-background. Each segment uses constant local coefficients
    // (e.g. midpoint samples of spatially varying fields). Beer–Lambert attenuation
    // and single scattering are integrated analytically within each segment.
    // All lengths/coefficients and radiances must be finite/nonnegative.
    // O(count), no allocations; output is unchanged if validation fails.
    inline Status Integrate(const Segment* segments, std::size_t count, double background, Result& out) noexcept
    {
        if (count > MaxSegments)
            return Status::BudgetExceeded;
        if ((!segments && count) || !Detail::Nonnegative(background))
            return Status::InvalidInput;

        Detail::CompensatedSum depth, radiance;
        for (std::size_t i = 0; i < count; ++i)
        {
            const auto& s = segments[i];
            if (!Detail::Valid(s))
                return Status::InvalidInput;
            if (s.lengthMetres == 0)
                continue;

            const double extinction = s.absorptionPerMetre + s.scatteringPerMetre;
            double tau = extinction * s.lengthMetres;
            // Only needed when the two finite coefficients overflow their sum.
            double peak = 0, scaledExtinction = 1;
            if (!std::isfinite(extinction))
            {
                peak = (std::max)(s.absorptionPerMetre, s.scatteringPerMetre);
                scaledExtinction = 1 + (std::min)(s.absorptionPerMetre, s.scatteringPerMetre) / peak;
                tau = (peak * s.lengthMetres) * scaledExtinction;
            }

            // Integral of exp(-σt * l) from 0 to length. expm1 avoids cancellation
            // as σt→0; the τ=0 branch yields emission * length in a vacuum.
            const double opacity = -std::expm1(-tau);
            double integratedLength = s.lengthMetres;
            if (tau > 1)
                integratedLength = peak > 0 ? (opacity / scaledExtinction) / peak : opacity / extinction;
            else if (tau > 0)
                integratedLength *= opacity / tau;

            radiance.Add(Detail::AttenuatedProduct(depth.value, s.emissionPerMetre, integratedLength));
            if (s.incident > 0 && s.lightThroughput > 0 && s.scatteringPerMetre > 0)
                radiance.Add(Detail::AttenuatedProduct(depth.value, s.scatteringPerMetre, integratedLength,
                    s.incident, s.lightThroughput, HenyeyGreenstein(s.cosTheta, s.asymmetry)));
            depth.Add(tau); // An infinite optical depth is optically opaque, not an invalid ray.
        }

        const double total = radiance.value + Detail::AttenuatedProduct(depth.value, background);
        if (!std::isfinite(total))
            return Status::NonRepresentable;
        out = {std::exp(-depth.value), radiance.value, total};
        return Status::Ok;
    }
}
