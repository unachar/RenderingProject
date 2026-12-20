#pragma once

#include <array>
#include <cmath>
#include <limits>

namespace UnifiedField::FieldPreviewDepth
{
    using Matrix = std::array<std::array<float, 4>, 4>;
    using Vec = std::array<float, 3>;

    struct Limits
    {
        // Absolute bound on the pixel ray's FLOAT32 origin, not camera position.
        double rayOriginMagnitude = 0;
        double maxRayParameter = 0;
        double directionComponent = 1.01;
        double maxBracketWidth = 0;
    };

    // Bounds the error of float clip.z/clip.w relative to the same ideal ray
    // formed by the already-reconstructed float origin and direction. The
    // caller must enforce the ray cap and isolate the first sphere intersection
    // within maxBracketWidth. No proof about scene geometry or a different
    // camera ray is implied by this projection allowance.
    //
    // Assumes IEEE arithmetic with errors at most one ulp per operation
    // and no reassociation of precise shader arithmetic. The finite caps keep
    // intermediate bounds representable. A geometric W bound across the whole
    // query sphere avoids assigning an arbitrary epsilon at the near plane.
    [[nodiscard]] inline bool ProjectionAllowance(const Matrix& view, const Matrix& projection,
                                                   Vec centre, float radius, const Limits& limits,
                                                   float& allowance) noexcept
    {
        constexpr double unit = 0x1p-23; // one IEEE binary32 ulp relative to magnitude
        constexpr double tiny = 0x1p-120;
        constexpr double gamma8 = (8 * unit) / (1 - 8 * unit);
        const auto finiteRange = [](double x, double max)
        {
            return std::isfinite(x) && std::abs(x) <= max;
        };
        if (!(radius > 0 && radius <= 128.0f) ||
            !(limits.rayOriginMagnitude >= 0 && limits.rayOriginMagnitude <= 1024) ||
            !(limits.maxRayParameter > 0 && limits.maxRayParameter <= 1024) ||
            !(limits.directionComponent > 0 && limits.directionComponent <= 2) ||
            !(limits.maxBracketWidth > 0 && limits.maxBracketWidth <= 1))
            return false;
        for (auto c : centre)
            if (!finiteRange(c, 1024))
                return false;
        for (const auto* matrix : {&view, &projection})
            for (const auto& row : *matrix)
                for (auto x : row)
                    if (!finiteRange(x, 4096))
                        return false;

        const double directionLengthCap = 1.733 * limits.directionComponent;
        const double boxRadius = radius + limits.maxBracketWidth * directionLengthCap;
        // Multiplication, addition, and absolute allowance for an FTZ result.
        const double pError = 4 * unit *
            (limits.rayOriginMagnitude + limits.maxRayParameter * limits.directionComponent) + tiny;
        std::array<double, 4> positionMax{0, 0, 0, 1};
        for (int i = 0; i < 3; ++i)
            positionMax[i] = std::abs(static_cast<double>(centre[i])) + boxRadius;
        std::array<double, 4> viewMax{}, viewError{};
        for (int j = 0; j < 4; ++j)
        {
            double sum = 0, inherited = 0;
            for (int i = 0; i < 4; ++i)
            {
                const auto weight = std::abs(static_cast<double>(view[i][j]));
                sum += weight * positionMax[i];
                if (i < 3)
                    inherited += weight * pError;
            }
            viewMax[j] = sum;
            viewError[j] = inherited + gamma8 * (sum + inherited) + tiny;
        }

        const auto clipError = [&](int j)
        {
            double sum = 0, inherited = 0;
            for (int i = 0; i < 4; ++i)
            {
                const auto weight = std::abs(static_cast<double>(projection[i][j]));
                sum += weight * viewMax[i];
                inherited += weight * viewError[i];
            }
            return inherited + gamma8 * (sum + inherited) + tiny;
        };

        // Sum absolute contributions for a safe denominator lower bound and
        // numerator upper bound on the entire coordinate box. A cube rather
        // than the exact ball is intentionally conservative.
        const auto centreAndRadius = [&](int j)
        {
            double midpoint = 0, extent = 0, magnitude = 0;
            for (int i = 0; i < 4; ++i)
            {
                double m = 0;
                for (int k = 0; k < 4; ++k)
                {
                    const double term = static_cast<double>(view[i][k]) * projection[k][j];
                    m += term;
                    magnitude += std::abs(term) * positionMax[i];
                }
                midpoint += i < 3 ? m * centre[i] : m;
                if (i < 3)
                    extent += std::abs(m) * boxRadius;
            }
            // Allow for the binary64 products/sums used to construct the interval.
            return std::array<double, 2>{midpoint, extent + magnitude * 0x1p-43 + tiny};
        };
        const auto z = centreAndRadius(2), w = centreAndRadius(3);
        const double minW = w[0] - w[1], maxZ = std::abs(z[0]) + z[1];
        const double ew = clipError(3), ez = clipError(2);
        if (!(minW > ew + 0.125))
            return false;
        const double error = (ez + (maxZ / minW) * ew) / (minW - ew);
        const double rounded = error + unit * (maxZ / minW + error) + tiny;
        // Far/near ambiguity should be rejected, not hidden by excessive bias.
        if (!(rounded > 0 && rounded < 0.01))
            return false;
        const float result = std::nextafter(static_cast<float>(rounded), (std::numeric_limits<float>::infinity)());
        if (!(result > 0.0f && result < 0.01f))
            return false;
        allowance = result;
        return true;
    }
}
