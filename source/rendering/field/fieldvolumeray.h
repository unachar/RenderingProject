#pragma once

#include "fieldcore.h"
#include "volumeoptics.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <new>
#include <vector>

namespace UnifiedField::FieldVolumeRay
{
    struct Ray { Vec3 origin; Vec3 direction; }; // One local, metre-based metric; a direction need not be normalized.
    struct Interval { double nearMetres = 0; double farMetres = 0; };
    struct Options
    {
        double maxStepMetres = 1;
        std::size_t maxSegments = 1024;
        std::size_t maxCertifiedIntervals = 1024;
    };

    // The caller certifies both upper bounds over the entire closed interval:
    // for example, from conservative storage and interpolation bounds. Values
    // at sampled points alone cannot establish this guarantee. Wrong bounds
    // supplied by a caller cannot be detected without violating the fast path.
    struct CertifiedEmptyInterval
    {
        Interval range;
        double extinctionUpperPerMetre = std::numeric_limits<double>::quiet_NaN();
        double emissionUpperPerMetre = std::numeric_limits<double>::quiet_NaN();
    };

    // Sorted by increasing ray distance. Intervals may touch but not overlap.
    // The caller owns this read-only storage for the duration of Integrate.
    struct CertifiedEmptyIntervals
    {
        const CertifiedEmptyInterval* data = nullptr;
        std::size_t count = 0;
    };

    struct OpticalSample
    {
        Sample extinction = Sample::ExtinctionPerMetre(0);
        Sample emission = Sample::EmissionCoefficient(0);
        double singleScatterAlbedo = 0; // σs / σt.
        double lightIncident = 0;       // Angularly integrated unoccluded incident radiance.
        double lightThroughput = 1;     // Light-path transmittance times visibility.
        Vec3 toLight{0, 0, 1};          // Local sample-to-light direction, not light propagation.
        double asymmetry = 0;
    };

    enum class Status
    {
        Ok, InvalidInput, InvalidSample, InvalidCertificate, BudgetExceeded, PrecisionInsufficient, NonRepresentable
    };

    namespace Detail
    {
        inline bool Normalize(Vec3 v, Vec3& unit) noexcept
        {
            if (!UnifiedField::Detail::Finite(v))
                return false;
            const double m = (std::max)({std::abs(v.x), std::abs(v.y), std::abs(v.z)});
            if (m == 0)
                return false;
            const Vec3 reduced{v.x / m, v.y / m, v.z / m};
            const double length = std::sqrt(reduced.x * reduced.x + reduced.y * reduced.y + reduced.z * reduced.z);
            unit = {reduced.x / length, reduced.y / length, reduced.z / length};
            return true;
        }

        inline Vec3 Point(Vec3 origin, Vec3 direction, double distance) noexcept
        {
            return {std::fma(direction.x, distance, origin.x), std::fma(direction.y, distance, origin.y),
                    std::fma(direction.z, distance, origin.z)};
        }

        inline bool ValidCertificates(CertifiedEmptyIntervals certificates, Interval interval) noexcept
        {
            if (certificates.count && !certificates.data)
                return false;
            double previousEnd = interval.nearMetres;
            for (std::size_t i = 0; i < certificates.count; ++i)
            {
                const auto& c = certificates.data[i];
                // Equality to zero excludes nonzero, NaN, and infinities.
                if (c.extinctionUpperPerMetre != 0 || c.emissionUpperPerMetre != 0 ||
                    !(c.range.nearMetres >= previousEnd && c.range.farMetres > c.range.nearMetres &&
                      c.range.farMetres <= interval.farMetres))
                    return false;
                previousEnd = c.range.farMetres;
            }
            return true;
        }

        inline bool Convert(const OpticalSample& m, Vec3 view, double length,
                            VolumeOptics::Segment& out) noexcept
        {
            Vec3 light;
            if (m.extinction.kind != FieldKind::Extinction || !m.extinction.IsValid() ||
                m.emission.kind != FieldKind::Emission || !m.emission.IsValid() ||
                !(m.singleScatterAlbedo >= 0 && m.singleScatterAlbedo <= 1) ||
                !(m.lightIncident >= 0 && std::isfinite(m.lightIncident)) ||
                !(m.lightThroughput >= 0 && m.lightThroughput <= 1) ||
                !(m.asymmetry > -1 && m.asymmetry < 1) || !Normalize(m.toLight, light))
                return false;

            const double scattering = m.extinction.value * m.singleScatterAlbedo;
            const double cosine = std::fma(view.x, light.x, std::fma(view.y, light.y, view.z * light.z));
            // Both inputs are normalized. Clamp numerical roundoff in the cosine only.
            out = {length, m.extinction.value - scattering, scattering, m.emission.value,
                   m.lightIncident, m.lightThroughput, std::clamp(cosine, -1.0, 1.0), m.asymmetry};
            return true;
        }
    }

    // Portable CPU reference. The caller clips the interval against the field
    // domain and opaque geometry; it must not rely on the sampler outside the
    // interval. Each coefficient is evaluated at a segment midpoint. Arbitrary
    // fields are supported via the callback, but unresolved sub-segment details
    // can alias. No view rays, shadows or samples are generated beyond the interval.
    // If enabled, skip evaluator calls only when a certificate covers a full
    // representable step interval; the quadrature grid never changes. Vacuum
    // has identity transmission and zero source, so omit it in both paths.
    // Status failures leave out unchanged. Step and certificate iteration
    // budgets are checked before evaluating. No opacity-based early exit.
    template<class Evaluate>
    Status Integrate(Ray ray, Interval interval, Options options, Evaluate&& evaluate, double background,
                     VolumeOptics::Result& out, CertifiedEmptyIntervals certificates = {})
    {
        Vec3 unit;
        if (!UnifiedField::Detail::Finite(ray.origin) || !Detail::Normalize(ray.direction, unit) ||
            !std::isfinite(interval.nearMetres) || !std::isfinite(interval.farMetres) ||
            !(interval.nearMetres >= 0 && interval.farMetres >= interval.nearMetres) ||
            !UnifiedField::Detail::PositiveLength(options.maxStepMetres) || !options.maxSegments ||
            !(background >= 0 && std::isfinite(background)))
            return Status::InvalidInput;
        if (options.maxSegments > VolumeOptics::MaxSegments ||
            options.maxCertifiedIntervals > VolumeOptics::MaxSegments ||
            certificates.count > options.maxCertifiedIntervals)
            return Status::BudgetExceeded;
        if (!Detail::ValidCertificates(certificates, interval))
            return Status::InvalidCertificate;
        if (interval.farMetres == interval.nearMetres)
        {
            out = {1, 0, background};
            return Status::Ok;
        }

        const double length = interval.farMetres - interval.nearMetres;
        const double requested = (std::max)(1.0, std::ceil(length / options.maxStepMetres));
        if (requested > static_cast<double>(options.maxSegments))
            return Status::BudgetExceeded;
        auto count = static_cast<std::size_t>(requested);
        double step = length / static_cast<double>(count);
        // Honor the requested maximum even if the ratio rounded down to an integer.
        if (step > options.maxStepMetres)
        {
            if (count == options.maxSegments)
                return Status::BudgetExceeded;
            step = length / static_cast<double>(++count);
        }
        if (!(step > 0))
            return Status::PrecisionInsufficient;

        const auto dominant = [unit](Vec3 v)
        {
            if (std::abs(unit.x) >= std::abs(unit.y) && std::abs(unit.x) >= std::abs(unit.z))
                return unit.x < 0 ? -v.x : v.x;
            if (std::abs(unit.y) >= std::abs(unit.z))
                return unit.y < 0 ? -v.y : v.y;
            return unit.z < 0 ? -v.z : v.z;
        };
        const Vec3 start = Detail::Point(ray.origin, unit, interval.nearMetres);
        const Vec3 end = Detail::Point(ray.origin, unit, interval.farMetres);
        if (!UnifiedField::Detail::Finite(start) || !UnifiedField::Detail::Finite(end) ||
            !(dominant(end) > dominant(start)))
            return Status::PrecisionInsufficient;

        std::vector<VolumeOptics::Segment> segments;
        std::size_t certificate = 0;
        double left = interval.nearMetres;
        double previousPosition = dominant(start);
        double previousDistance = interval.nearMetres;
        for (std::size_t i = 0; i < count; ++i)
        {
            const double distance = std::fma(static_cast<double>(i) + 0.5, step, interval.nearMetres);
            if (!(distance > previousDistance && distance < interval.farMetres))
                return Status::PrecisionInsufficient;
            const Vec3 p = Detail::Point(ray.origin, unit, distance);
            const double d = dominant(p);
            if (!UnifiedField::Detail::Finite(p) || !(d > previousPosition && d < dominant(end)))
                return Status::PrecisionInsufficient;
            previousPosition = d;
            previousDistance = distance;

            if (certificate < certificates.count)
            {
                const double right = i + 1 == count ? interval.farMetres :
                    std::fma(static_cast<double>(i + 1), step, interval.nearMetres);
                while (certificate < certificates.count &&
                       certificates.data[certificate].range.farMetres <= left)
                    ++certificate;
                const bool verifiedEmpty = certificate < certificates.count &&
                    certificates.data[certificate].range.nearMetres <= left &&
                    certificates.data[certificate].range.farMetres >= right &&
                    left <= distance && distance <= right;
                left = right;
                if (verifiedEmpty)
                    continue;
            }

            VolumeOptics::Segment segment;
            if (!Detail::Convert(evaluate(p), unit, step, segment))
                return Status::InvalidSample;
            if (segment.absorptionPerMetre == 0 && segment.scatteringPerMetre == 0 &&
                segment.emissionPerMetre == 0)
                continue;
            try
            {
                if (segments.size() == segments.capacity())
                {
                    const auto next = (std::max)(std::size_t{1}, segments.size() * 2);
                    segments.reserve((std::min)(next, count));
                }
                segments.push_back(segment);
            }
            catch (const std::bad_alloc&)
            {
                return Status::BudgetExceeded;
            }
        }

        switch (VolumeOptics::Integrate(segments.data(), segments.size(), background, out))
        {
            case VolumeOptics::Status::Ok: return Status::Ok;
            case VolumeOptics::Status::InvalidInput: return Status::InvalidSample;
            case VolumeOptics::Status::BudgetExceeded: return Status::BudgetExceeded;
            case VolumeOptics::Status::NonRepresentable: return Status::NonRepresentable;
        }
        return Status::InvalidInput;
    }
}
