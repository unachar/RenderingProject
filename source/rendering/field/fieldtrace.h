#pragma once

#include "fieldcore.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>

// CPU reference. This is not a DXR intersection shader. Input and tolerances
// are in one caller-owned local metric; large world coordinates should be rebased.
namespace UnifiedField::FieldTrace
{
    struct Ray { Vec3 origin; Vec3 direction; }; // Any finite, nonzero direction.
    struct Bounds { Vec3 min; Vec3 max; };       // Closed AABB; allows flat slabs.

    struct Options
    {
        double minDistance = 0.0;                // Nonnegative world distance along the ray.
        double maxDistance = std::numeric_limits<double>::infinity();
        double hitTolerance = 1.0e-6;             // Surface proximity or final bracket width.
        double normalStep = 1.0e-4;               // Finite differences, clipped to the AABB.
        std::uint32_t maxSteps = 256;             // Plus at most one verification probe per step.
        std::uint32_t maxRefineSteps = 64;         // Up to three evaluations per iteration.
    };

    // StepBudget also covers precision/no progress or a collapsed lower bound.
    enum class Status { Hit, Miss, Invalid, StepBudget };
    enum class HitKind { None, ExactProximity, Bracket };

    struct Result
    {
        Status status = Status::Invalid;
        HitKind kind = HitKind::None;
        double distance = 0.0;
        Vec3 position{};
        Vec3 normal{};
        std::uint32_t material = 0;
        bool hasNormal = false;
        std::uint64_t evaluations = 0;
    };

    namespace Detail
    {
        inline Result Report(Status status, std::uint64_t count = 0)
        {
            Result result;
            result.status = status;
            result.evaluations = count;
            return result;
        }

        using Axes = std::array<double, 3>;
        inline Axes Components(Vec3 p) { return {p.x, p.y, p.z}; }
        inline Vec3 AsVector(Axes p) { return {p[0], p[1], p[2]}; }

        inline bool Unit(Vec3 value, Vec3& out)
        {
            if (!UnifiedField::Detail::Finite(value))
                return false;
            const double scale = (std::max)({std::abs(value.x), std::abs(value.y), std::abs(value.z)});
            if (scale == 0.0)
                return false;
            const Vec3 scaled{value.x / scale, value.y / scale, value.z / scale};
            const double size = std::sqrt(scaled.x * scaled.x + scaled.y * scaled.y + scaled.z * scaled.z);
            out = {scaled.x / size, scaled.y / size, scaled.z / size};
            return true;
        }

        struct Segment
        {
            Ray ray;
            Bounds bounds;
            double nearDistance;
            double farDistance;
        };

        inline Status Clip(Ray ray, Bounds bounds, const Options& opts, Segment& out)
        {
            if (!UnifiedField::Detail::Finite(ray.origin) || !UnifiedField::Detail::Finite(bounds.min) ||
                !UnifiedField::Detail::Finite(bounds.max) || !std::isfinite(opts.minDistance) ||
                opts.minDistance < 0.0 || !(opts.maxDistance >= opts.minDistance) ||
                !UnifiedField::Detail::PositiveLength(opts.hitTolerance) ||
                !UnifiedField::Detail::PositiveLength(opts.normalStep) || !opts.maxSteps || !opts.maxRefineSteps ||
                !Unit(ray.direction, ray.direction))
                return Status::Invalid;

            out = {ray, bounds, opts.minDistance, opts.maxDistance};
            const auto origins = Components(ray.origin);
            const auto directions = Components(ray.direction);
            const auto lower = Components(bounds.min);
            const auto upper = Components(bounds.max);
            for (unsigned axis = 0; axis < 3; ++axis)
                if (lower[axis] > upper[axis])
                    return Status::Invalid;

            for (unsigned axis = 0; axis < 3; ++axis)
            {
                const double d = directions[axis], o = origins[axis];
                if (d == 0.0)
                {
                    if (o < lower[axis] || o > upper[axis])
                        return Status::Miss;
                    continue;
                }
                double a = (lower[axis] - o) / d;
                double b = (upper[axis] - o) / d;
                if (a > b) std::swap(a, b);
                out.nearDistance = (std::max)(out.nearDistance, a);
                out.farDistance = (std::min)(out.farDistance, b);
            }
            if (out.nearDistance > out.farDistance)
                return Status::Miss;
            if (!std::isfinite(out.nearDistance) || !std::isfinite(out.farDistance))
                return Status::StepBudget;
            return Status::Hit; // Internal success means a nonempty interval, not an actual surface hit.
        }

        inline Vec3 Point(const Segment& s, double t)
        {
            // Clamp rounded face/edge samples to the closed AABB. Callers
            // should rebase if a coordinate ULP exceeds the desired accuracy.
            return {std::clamp(std::fma(t, s.ray.direction.x, s.ray.origin.x), s.bounds.min.x, s.bounds.max.x),
                    std::clamp(std::fma(t, s.ray.direction.y, s.ray.origin.y), s.bounds.min.y, s.bounds.max.y),
                    std::clamp(std::fma(t, s.ray.direction.z, s.ray.origin.z), s.bounds.min.z, s.bounds.max.z)};
        }

        inline bool ResolutionSufficient(Vec3 point, double distance, double tolerance)
        {
            const auto within = [tolerance](double v) {
                const double magnitude = std::abs(v);
                return std::nextafter(magnitude, std::numeric_limits<double>::infinity()) - magnitude <= tolerance;
            };
            return within(distance) && within(point.x) && within(point.y) && within(point.z);
        }

        inline bool CanStep(Sample s)
        {
            return s.IsValid() && (s.kind == FieldKind::SignedSurface || s.kind == FieldKind::UnsignedDistance) &&
                   s.quality != DistanceQuality::None;
        }

        inline bool IsSigned(Sample s) { return s.IsValid() && s.kind == FieldKind::SignedSurface; }

        inline bool Opposite(Sample a, Sample b)
        {
            return IsSigned(a) && IsSigned(b) &&
                   ((a.value < 0.0 && b.value > 0.0) || (a.value > 0.0 && b.value < 0.0));
        }

        template<class Evaluate>
        bool Normal(const Bounds& bounds, Vec3 point, double h, Evaluate& eval, Vec3& out)
        {
            const auto p = Components(point);
            const auto lower = Components(bounds.min);
            const auto upper = Components(bounds.max);
            Axes minus{}, plus{}, spans{};
            double valueScale = 0.0;
            double spanScale = (std::numeric_limits<double>::max)();
            for (unsigned axis = 0; axis < 3; ++axis)
            {
                if (lower[axis] == upper[axis])
                    return false; // A flat evaluation domain cannot establish a 3D gradient.
                Axes a = p, b = p;
                a[axis] = (std::max)(lower[axis], (std::min)(p[axis] - h, std::nextafter(p[axis], lower[axis])));
                b[axis] = (std::min)(upper[axis], (std::max)(p[axis] + h, std::nextafter(p[axis], upper[axis])));
                spans[axis] = b[axis] - a[axis];
                if (!UnifiedField::Detail::PositiveLength(spans[axis]))
                    return false;
                const Sample lo = eval(AsVector(a)), hi = eval(AsVector(b));
                if (!IsSigned(lo) || !IsSigned(hi))
                    return false;
                minus[axis] = lo.value;
                plus[axis] = hi.value;
                valueScale = (std::max)({valueScale, std::abs(lo.value), std::abs(hi.value)});
                spanScale = (std::min)(spanScale, spans[axis]);
            }
            if (valueScale == 0.0)
                return false;
            Axes gradient{};
            for (unsigned axis = 0; axis < 3; ++axis)
                gradient[axis] = (plus[axis] / valueScale - minus[axis] / valueScale) * (spanScale / spans[axis]);
            return Unit(AsVector(gradient), out);
        }

        template<class Evaluate>
        Result MakeHit(const Segment& segment, double t, Sample s, HitKind kind, Evaluate& eval,
                       std::uint64_t& count, const Options& opts)
        {
            auto result = Report(Status::Hit);
            result.kind = kind;
            result.distance = t;
            result.position = Point(segment, t);
            result.material = s.material;
            result.hasNormal = IsSigned(s) && Normal(segment.bounds, result.position, opts.normalStep, eval, result.normal);
            result.evaluations = count;
            return result;
        }

        template<class Evaluate>
        Result Bisect(const Segment& segment, double lo, Sample a, double hi, Sample b, Evaluate& eval,
                      std::uint64_t& count, const Options& opts, bool stepCertified)
        {
            if (!Opposite(a, b))
                return Report(Status::Invalid, count);
            if (!ResolutionSufficient(Point(segment, lo), lo, opts.hitTolerance) ||
                !ResolutionSufficient(Point(segment, hi), hi, opts.hitTolerance))
                return Report(Status::StepBudget, count);
            const auto acceptable = [stepCertified](Sample s) {
                return IsSigned(s) && (!stepCertified || CanStep(s));
            };
            for (std::uint32_t i = 0; i < opts.maxRefineSteps && hi - lo > opts.hitTolerance; ++i)
            {
                const double mid = lo + (hi - lo) * 0.5;
                if (!(mid > lo && mid < hi))
                    return Report(Status::StepBudget, count);
                const Sample m = eval(Point(segment, mid));
                if (!acceptable(m))
                    return Report(Status::Invalid, count);
                if (m.value == 0.0 && m.quality != DistanceQuality::Conservative)
                    return MakeHit(segment, mid, m, HitKind::Bracket, eval, count, opts);
                if (Opposite(a, m))
                {
                    hi = mid;
                    b = m;
                }
                else if (Opposite(m, b))
                {
                    lo = mid;
                    a = m;
                }
                else
                {
                    // A conservative zero might be a flat lower-bound plateau.
                    // Only shrink when we recover a genuine opposite-sign pair.
                    const auto narrow = [&](double t, Sample probe) {
                        if (Opposite(a, probe)) { hi = t; b = probe; return true; }
                        if (Opposite(probe, b)) { lo = t; a = probe; return true; }
                        return false;
                    };
                    const double left = lo + (mid - lo) * 0.5;
                    const double right = mid + (hi - mid) * 0.5;
                    if (!(left > lo && right < hi))
                        return Report(Status::StepBudget, count);
                    const Sample l = eval(Point(segment, left));
                    if (!acceptable(l))
                        return Report(Status::Invalid, count);
                    if (!narrow(left, l))
                    {
                        const Sample r = eval(Point(segment, right));
                        if (!acceptable(r))
                            return Report(Status::Invalid, count);
                        if (!narrow(right, r))
                            return Report(Status::StepBudget, count);
                    }
                }
            }
            if (hi - lo > opts.hitTolerance)
                return Report(Status::StepBudget, count);
            // Take the solid-side sample for material. The full bracket is
            // within tolerance, so proximity is established without trusting
            // even a vanishing lower bound as a distance-to-surface estimate.
            return a.value < 0.0 ? MakeHit(segment, lo, a, HitKind::Bracket, eval, count, opts)
                                 : MakeHit(segment, hi, b, HitKind::Bracket, eval, count, opts);
        }
    }

    // The evaluator must certify every step sample in this metric, including
    // |value| for a negative signed distance. For conservative fields sign
    // must be continuous and faithfully describe the same surface. The small
    // verification probe never advances the ray; it only tests for a bracket.
    // Exact proximity is not a proof the mathematical ray crosses the surface.
    template<class Evaluate>
    [[nodiscard]] Result Trace(Ray ray, Bounds bounds, Evaluate&& evaluate, const Options& opts = {})
    {
        using namespace Detail;
        Segment segment{};
        const Status clip = Clip(ray, bounds, opts, segment);
        if (clip != Status::Hit)
            return Report(clip);

        std::uint64_t count = 0;
        auto eval = [&](Vec3 p) { ++count; return evaluate(p); };
        double t = segment.nearDistance;
        double previousDistance = t;
        Sample previous{};
        for (std::uint32_t i = 0; i < opts.maxSteps; ++i)
        {
            const Vec3 point = Point(segment, t);
            if (!ResolutionSufficient(point, t, opts.hitTolerance))
                return Report(Status::StepBudget, count);
            const Sample sample = eval(point);
            if (!CanStep(sample))
                return Report(Status::Invalid, count);
            if (Opposite(previous, sample))
                return Bisect(segment, previousDistance, previous, t, sample, eval, count, opts, true);
            const double distance = std::abs(sample.value);
            if (sample.quality == DistanceQuality::Exact && distance <= opts.hitTolerance)
                return MakeHit(segment, t, sample, HitKind::ExactProximity, eval, count, opts);
            if (t == segment.farDistance)
                return Report(distance == 0.0 ? Status::StepBudget : Status::Miss, count);

            const double remaining = segment.farDistance - t;
            if (sample.quality == DistanceQuality::Conservative &&
                sample.kind == FieldKind::SignedSurface && distance <= opts.hitTolerance)
            {
                const double probe = (std::min)(segment.farDistance, t + opts.hitTolerance);
                const Vec3 probePoint = Point(segment, probe);
                if (probe > t && ResolutionSufficient(probePoint, probe, opts.hitTolerance))
                {
                    const Sample candidate = eval(probePoint);
                    if (!CanStep(candidate))
                        return Report(Status::Invalid, count);
                    if (Opposite(sample, candidate))
                        return Bisect(segment, t, sample, probe, candidate, eval, count, opts, true);
                }
            }

            // Never add a minimum step. Use only the certified magnitude,
            // with rounding headroom, and round the new parameter backward.
            const double step = distance * 0.875;
            const double next = step >= remaining ? segment.farDistance : std::nextafter(t + step, t);
            if (!(next > t))
                return Report(Status::StepBudget, count);
            previousDistance = t;
            previous = sample;
            t = next;
        }
        return Report(Status::StepBudget, count);
    }

    // Caller supplies a bounded interval of a continuous signed implicit
    // function with strict, opposite signs at the endpoints. Bisection proves
    // some crossing in the bracket, not first-hit ordering for a broad bracket.
    // The implicit function is never used as a step bound.
    template<class Evaluate>
    [[nodiscard]] Result RefineBracket(Ray ray, Bounds bounds, double left, double right,
                                        Evaluate&& evaluate, const Options& opts = {})
    {
        using namespace Detail;
        Segment segment{};
        const Status clip = Clip(ray, bounds, opts, segment);
        if (clip != Status::Hit)
            return Report(clip);
        if (!std::isfinite(left) || !std::isfinite(right) || !(left < right) ||
            left < segment.nearDistance || right > segment.farDistance)
            return Report(Status::Invalid);
        std::uint64_t count = 0;
        auto eval = [&](Vec3 p) { ++count; return evaluate(p); };
        const Vec3 leftPoint = Point(segment, left), rightPoint = Point(segment, right);
        if (!ResolutionSufficient(leftPoint, left, opts.hitTolerance) ||
            !ResolutionSufficient(rightPoint, right, opts.hitTolerance))
            return Report(Status::StepBudget);
        const Sample a = eval(leftPoint), b = eval(rightPoint);
        return Bisect(segment, left, a, right, b, eval, count, opts, false);
    }
}
