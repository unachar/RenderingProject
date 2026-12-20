#pragma once

#include "fieldvolumepresets.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <new>
#include <utility>
#include <vector>

namespace UnifiedField::FieldVolumePreview
{
    inline constexpr unsigned MaxDimension = 256;
    inline constexpr unsigned MaxSamplesPerRay = 128;
    inline constexpr unsigned MaxSampleEvaluations = 2u * 1024u * 1024u;

    enum class Projection { Orthographic, Perspective };
    enum class Status { Ok, InvalidRequest, LimitExceeded, InvalidSample, Cancelled };

    struct Request
    {
        unsigned width = 112, height = 72, samplesPerRay = 40;
        Projection projection = Projection::Orthographic;
        double yawRadians = 0.0, pitchRadians = 0.0;
        Vec3 halfExtentMetres{48.0, 30.0, 34.0};
        std::uint32_t seed = 23u;
        double emissionIntensity = 1.0;
        std::uint64_t revision = 0;
    };

    struct Pixel
    {
        // Black-background premultiplied emitted radiance.
        // Compose a linear background as RGB + (1 - opacity)*background.
        float r = 0, g = 0, b = 0, opacity = 0;
    };

    struct Image
    {
        unsigned width = 0, height = 0;
        std::uint64_t revision = 0;
        unsigned intersectedRays = 0, sampleEvaluations = 0;
        std::vector<Pixel> pixels; // Row-major, +camera up at the top.
    };

    struct DisplayPixel { std::uint8_t r = 0, g = 0, b = 0, a = 255; };

    struct DisplayImage
    {
        unsigned width = 0, height = 0;
        std::uint64_t revision = 0;
        // Opaque tone-mapped RGB over black. Alpha is not medium opacity.
        std::vector<DisplayPixel> pixels;
    };

    namespace Detail
    {
        inline bool Dimensions(unsigned width, unsigned height) noexcept
        {
            return width && height && width <= MaxDimension && height <= MaxDimension;
        }

        inline bool ClipAxis(double origin, double direction, double low, double high, double& entry,
                             double& exit) noexcept
        {
            if (direction == 0)
                return origin >= low && origin <= high;
            const double a = (low - origin) / direction, b = (high - origin) / direction;
            entry = (std::max)(entry, (std::min)(a, b));
            exit = (std::min)(exit, (std::max)(a, b));
            return exit > entry;
        }

        inline bool Clip(FieldVolumeRay::Ray ray, Vec3 lo, Vec3 hi, FieldVolumeRay::Interval& interval) noexcept
        {
            return ClipAxis(ray.origin.x, ray.direction.x, lo.x, hi.x, interval.nearMetres, interval.farMetres) &&
                   ClipAxis(ray.origin.y, ray.direction.y, lo.y, hi.y, interval.nearMetres, interval.farMetres) &&
                   ClipAxis(ray.origin.z, ray.direction.z, lo.z, hi.z, interval.nearMetres, interval.farMetres);
        }

        inline Vec3 AddScaled(Vec3 a, Vec3 b, double scale) noexcept
        {
            return {std::fma(b.x, scale, a.x), std::fma(b.y, scale, a.y), std::fma(b.z, scale, a.z)};
        }

        inline Vec3 Unit(Vec3 v) noexcept
        {
            const double length = std::sqrt(v.x*v.x + v.y*v.y + v.z*v.z);
            return {v.x / length, v.y / length, v.z / length};
        }

        struct Camera
        {
            Vec3 forward, right, up, eye;
            double distance;
            double halfWidth, halfHeight;
        };

        inline Camera Frame(const Request& r, double radius) noexcept
        {
            const double yawSin = std::sin(r.yawRadians), yawCos = std::cos(r.yawRadians);
            const double pitchSin = std::sin(r.pitchRadians), pitchCos = std::cos(r.pitchRadians);
            const Vec3 forward{yawSin * pitchCos, pitchSin, yawCos * pitchCos};
            const Vec3 right{yawCos, 0, -yawSin};
            const Vec3 up{-yawSin * pitchSin, pitchCos, -yawCos * pitchSin};
            const double aspect = static_cast<double>(r.width) / r.height;
            const double framing = radius * 1.15;
            const double distance = radius * 3;
            return {forward, right, up, AddScaled({}, forward, -distance), distance,
                    framing * (std::max)(1.0, aspect), framing * (std::max)(1.0, 1 / aspect)};
        }

        inline FieldVolumeRay::Ray ViewRay(const Request& r, const Camera& f, unsigned x, unsigned y) noexcept
        {
            const double u = ((x + 0.5) * (2.0 / r.width) - 1.0) * f.halfWidth;
            const double v = (1.0 - (y + 0.5) * (2.0 / r.height)) * f.halfHeight;
            if (r.projection == Projection::Orthographic)
                return {AddScaled(AddScaled(f.eye, f.right, u), f.up, v), f.forward};
            return {f.eye, Unit(AddScaled(AddScaled(f.forward, f.right, u / f.distance),
                                          f.up, v / f.distance))};
        }

        inline std::uint8_t DisplayChannel(float radiance, double exposure) noexcept
        {
            const double exposed = radiance * exposure;
            const double mapped = exposed / (1.0 + exposed);
            const double srgb = mapped <= 0.0031308 ? 12.92 * mapped : 1.055 * std::pow(mapped, 1.0 / 2.4) - 0.055;
            return static_cast<std::uint8_t>(std::clamp(srgb, 0.0, 1.0) * 255.0 + 0.5);
        }
    }

    // Synchronous worker routine with no global state, no scene access, and
    // no use of display exposure. The caller can own a thread-safe generation
    // check cancel(revision), and must publish only a still-current revision.
    // Cancellation can never replace out; we check during work and just
    // before handing back the completed image.
    template<class Cancel>
    Status Build(Request request, Cancel&& cancel, Image& out)
    {
        if (!request.width || !request.height || !request.samplesPerRay)
            return Status::InvalidRequest;
        if (!Detail::Dimensions(request.width, request.height) || request.samplesPerRay > MaxSamplesPerRay ||
            static_cast<std::uint64_t>(request.width) * request.height * request.samplesPerRay > MaxSampleEvaluations)
            return Status::LimitExceeded;
        constexpr double pi = 3.14159265358979323846;
        if ((request.projection != Projection::Orthographic && request.projection != Projection::Perspective) ||
            !(std::abs(request.yawRadians) <= pi) || !(std::abs(request.pitchRadians) <= 0.5 * pi))
            return Status::InvalidRequest;
        const FieldVolumePresets::GlowingNebula nebula(
            {{}, request.halfExtentMetres, request.seed, request.emissionIntensity});
        Vec3 lo, hi;
        if (!nebula.Bounds(lo, hi))
            return Status::InvalidRequest;
        if (cancel(request.revision))
            return Status::Cancelled;

        Image pending;
        pending.width = request.width;
        pending.height = request.height;
        pending.revision = request.revision;
        try
        {
            pending.pixels.resize(static_cast<std::size_t>(pending.width) * pending.height);
        }
        catch (const std::bad_alloc&)
        {
            return Status::LimitExceeded;
        }

        // Only optical transport is repeated per colour. Each spatial field
        // sample is evaluated exactly once, and the same segment coefficients
        // and integration routine are then reused for all three RGB channels.
        std::array<VolumeOptics::Segment, MaxSamplesPerRay> segments{};
        std::array<std::array<double, 3>, MaxSamplesPerRay> emissions{};
        const double radius = (std::max)({hi.x, hi.y, hi.z}); // Encloses the ellipsoidal non-vacuum support.
        const Detail::Camera view = Detail::Frame(request, radius);

        for (unsigned y = 0; y < pending.height; ++y)
        {
            for (unsigned x = 0; x < pending.width; ++x)
            {
                if ((x & 7u) == 0 && cancel(request.revision))
                    return Status::Cancelled;
                const FieldVolumeRay::Ray ray = Detail::ViewRay(request, view, x, y);
                FieldVolumeRay::Interval span{0.0, 8.0 * radius};
                if (!Detail::Clip(ray, lo, hi, span))
                    continue;
                ++pending.intersectedRays;
                const double step = (span.farMetres - span.nearMetres) / request.samplesPerRay;
                unsigned used = 0;
                for (unsigned i = 0; i < request.samplesPerRay; ++i)
                {
                    const double t = std::fma(static_cast<double>(i) + 0.5, step, span.nearMetres);
                    const auto sample = nebula.Evaluate(Detail::AddScaled(ray.origin, ray.direction, t));
                    ++pending.sampleEvaluations;
                    if (sample.extinction.kind != FieldKind::Extinction || !sample.extinction.IsValid())
                        return Status::InvalidSample;
                    for (const auto& emitted : sample.emission)
                        if (emitted.kind != FieldKind::Emission || !emitted.IsValid())
                            return Status::InvalidSample;
                    if (sample.extinction.value == 0.0 && sample.emission[0].value == 0.0 &&
                        sample.emission[1].value == 0.0 && sample.emission[2].value == 0.0)
                        continue;
                    segments[used].lengthMetres = step;
                    segments[used].absorptionPerMetre = sample.extinction.value;
                    emissions[used++] = {sample.emission[0].value, sample.emission[1].value, sample.emission[2].value};
                }
                if (used == 0)
                    continue;

                std::array<float, 3> rgb{};
                float opacity = 0;
                for (std::size_t c = 0; c < rgb.size(); ++c)
                {
                    for (unsigned i = 0; i < used; ++i)
                        segments[i].emissionPerMetre = emissions[i][c];
                    VolumeOptics::Result optics;
                    if (VolumeOptics::Integrate(segments.data(), used, 0.0, optics) != VolumeOptics::Status::Ok)
                        return Status::InvalidSample;
                    rgb[c] = static_cast<float>(optics.mediumRadiance);
                    if (c == 0)
                        opacity = static_cast<float>(1.0 - optics.transmittance);
                }
                pending.pixels[static_cast<std::size_t>(y) * pending.width + x] = {rgb[0], rgb[1], rgb[2], opacity};
            }
        }
        if (cancel(request.revision))
            return Status::Cancelled;
        out = std::move(pending);
        return Status::Ok;
    }

    inline Status Build(Request request, Image& out)
    {
        return Build(request, [](std::uint64_t) { return false; }, out);
    }

    // Display-only exposure and compression. Never replace the linear source
    // or treat display alpha as transmittance. Bounded storage like Build.
    inline Status MakeDisplay(const Image& source, double exposureEV, DisplayImage& out)
    {
        if (!Detail::Dimensions(source.width, source.height) ||
            source.pixels.size() != static_cast<std::size_t>(source.width) * source.height ||
            !(exposureEV >= -8.0 && exposureEV <= 8.0))
            return Status::InvalidRequest;
        const double exposure = std::exp2(exposureEV);
        DisplayImage pending;
        pending.width = source.width;
        pending.height = source.height;
        pending.revision = source.revision;
        try
        {
            pending.pixels.resize(source.pixels.size());
        }
        catch (const std::bad_alloc&)
        {
            return Status::LimitExceeded;
        }
        for (std::size_t i = 0; i < source.pixels.size(); ++i)
        {
            const auto p = source.pixels[i];
            const auto valid = [](float x) { return x >= 0 && std::isfinite(x); };
            if (!valid(p.r) || !valid(p.g) || !valid(p.b) || !(p.opacity >= 0 && p.opacity <= 1))
                return Status::InvalidSample;
            pending.pixels[i] = {Detail::DisplayChannel(p.r, exposure), Detail::DisplayChannel(p.g, exposure),
                                 Detail::DisplayChannel(p.b, exposure), 255};
        }
        out = std::move(pending);
        return Status::Ok;
    }
}
