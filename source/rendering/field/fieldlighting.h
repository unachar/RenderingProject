#pragma once

#include "fieldtrace.h"

#include <cmath>
#include <cstddef>
#include <cstdint>

namespace UnifiedField::FieldLighting
{
    struct Receiver { Vec3 position; Vec3 outwardNormal; };
    struct Rectangle
    {
        Vec3 center, halfU, halfV;
        std::uint32_t columns = 8, rows = 8;
    };
    struct Hemisphere
    {
        double maxDistance = 1.0; // Same metre metric as the field.
        std::uint32_t samples = 64;
    };

    inline constexpr std::uint32_t HardRayLimit = 4096;
    inline constexpr std::uint64_t HardEvaluationLimit = 1u << 20;
    struct Options
    {
        std::uint32_t maxRays = 512;
        std::uint64_t maxEvaluations = 131072;
        std::uint32_t maxStepsPerRay = 256;
        std::uint32_t maxRefineSteps = 64;
        double hitTolerance = 1.0e-6;
        double normalOffset = 1.0e-4;
    };

    enum class Status { Ok, InvalidInput, InvalidSample, BudgetExceeded, Indeterminate };
    struct Result
    {
        double visibility = 1;
        std::uint32_t raysTraced = 0;
        std::uint64_t fieldEvaluations = 0;
    };

    namespace Detail
    {
        inline double Dot(Vec3 a, Vec3 b) noexcept
        {
            return std::fma(a.x, b.x, std::fma(a.y, b.y, a.z * b.z));
        }

        inline Vec3 Cross(Vec3 a, Vec3 b) noexcept
        {
            return {a.y*b.z-a.z*b.y, a.z*b.x-a.x*b.z, a.x*b.y-a.y*b.x};
        }

        inline Vec3 AddScaled(Vec3 p, Vec3 v, double t) noexcept
        {
            return {std::fma(t, v.x, p.x), std::fma(t, v.y, p.y), std::fma(t, v.z, p.z)};
        }

        inline bool Contained(Vec3 p, FieldTrace::Bounds bounds) noexcept
        {
            return p.x >= bounds.min.x && p.y >= bounds.min.y && p.z >= bounds.min.z &&
                   p.x <= bounds.max.x && p.y <= bounds.max.y && p.z <= bounds.max.z;
        }

        inline bool GeometryValid(FieldTrace::Bounds b) noexcept
        {
            return UnifiedField::Detail::Finite(b.min) && UnifiedField::Detail::Finite(b.max) &&
                   b.min.x <= b.max.x && b.min.y <= b.max.y && b.min.z <= b.max.z;
        }

        struct Frame { Vec3 offset, normal; };

        inline Status Setup(Receiver r, FieldTrace::Bounds bounds, const Options& o, Frame& out) noexcept
        {
            if (!UnifiedField::Detail::Finite(r.position) || !GeometryValid(bounds) ||
                !FieldTrace::Detail::Unit(r.outwardNormal, out.normal) ||
                !UnifiedField::Detail::PositiveLength(o.hitTolerance) ||
                !UnifiedField::Detail::PositiveLength(o.normalOffset) || !(o.normalOffset > o.hitTolerance) ||
                !o.maxStepsPerRay || !o.maxRefineSteps || !o.maxRays || !o.maxEvaluations)
                return Status::InvalidInput;
            if (o.maxRays > HardRayLimit || o.maxEvaluations > HardEvaluationLimit ||
                o.maxStepsPerRay > 4096u || o.maxRefineSteps > 256u)
                return Status::BudgetExceeded;
            out.offset = AddScaled(r.position, out.normal, o.normalOffset);
            const double moved = Dot(UnifiedField::Detail::Relative(out.offset, r.position), out.normal);
            if (!UnifiedField::Detail::Finite(out.offset) || !std::isfinite(moved) || !(moved > o.hitTolerance))
                return Status::Indeterminate;
            return Status::Ok;
        }

        inline bool CertifiedSigned(Sample s) noexcept
        {
            return s.kind == FieldKind::SignedSurface && s.quality != DistanceQuality::None && s.IsValid();
        }

        template<class Evaluate>
        struct Probe
        {
            Evaluate& field;
            std::uint64_t limit, evaluations = 0;
            bool exhausted = false, invalid = false;

            Sample operator()(Vec3 p)
            {
                if (evaluations == limit)
                {
                    exhausted = true;
                    return {};
                }
                if (invalid)
                    return {};
                ++evaluations;
                const Sample s = field(p);
                if (!CertifiedSigned(s))
                {
                    invalid = true;
                    return {};
                }
                return s;
            }
        };

        template<class Evaluate>
        Status CheckStart(Probe<Evaluate>& probe, Frame frame, FieldTrace::Bounds bounds, double tolerance)
        {
            // The bounds enclose ALL surfaces for this query. Outside their
            // domain there is no reason to evaluate the field.
            if (!Contained(frame.offset, bounds))
                return Status::Ok;
            const Sample s = probe(frame.offset);
            if (probe.exhausted) return Status::BudgetExceeded;
            if (probe.invalid) return Status::InvalidSample;
            if (s.value <= 0 || (s.quality == DistanceQuality::Exact && s.value <= tolerance))
                return Status::Indeterminate;
            return Status::Ok;
        }

        template<class Evaluate>
        Status TraceVisibility(Frame frame, Vec3 direction, double maxDistance, FieldTrace::Bounds bounds,
                               const Options& o, Probe<Evaluate>& probe, unsigned& visible)
        {
            FieldTrace::Options trace;
            trace.maxDistance = maxDistance;
            trace.hitTolerance = o.hitTolerance;
            trace.normalStep = o.normalOffset;
            trace.maxSteps = o.maxStepsPerRay;
            trace.maxRefineSteps = o.maxRefineSteps;
            const auto hit = FieldTrace::Trace({frame.offset, direction}, bounds, probe, trace);
            // Count all actual evaluations, including the tracer's refinement
            // and normal probes. A bad sample invalidates the whole result.
            if (probe.exhausted) return Status::BudgetExceeded;
            if (probe.invalid || hit.status == FieldTrace::Status::Invalid)
                return Status::InvalidSample;
            if (hit.status == FieldTrace::Status::StepBudget)
                return Status::Indeterminate;
            if (hit.status == FieldTrace::Status::Miss)
                ++visible;
            return Status::Ok;
        }
    }

    // Uniform equal-area samples on a rectangle. Visibility is a geometric
    // fraction, not irradiance: directions below the receiving surface count
    // as invisible; distance falloff, BRDF and emitter cosine are not applied.
    //
    // The field and bounds must contain every relevant blocker and support a
    // signed distance (exact or conservative) in metres. Contact uses the
    // tracer hit tolerance. The receiver normal offset and the light endpoint
    // exclusion (2*tolerance) may ignore blockers lying within those scales.
    // Choose much smaller values than the thinnest relevant geometry. If a ray
    // is unresolved or any check fails, out is unchanged, never assumed dark.
    template<class Evaluate>
    [[nodiscard]] Status RectangleVisibility(Receiver receiver, Rectangle light, FieldTrace::Bounds bounds,
                                             Evaluate&& evaluate, const Options& opts, Result& out)
    {
        Vec3 u, v;
        Detail::Frame frame;
        const auto geometry = Detail::Setup(receiver, bounds, opts, frame);
        if (geometry != Status::Ok) return geometry;
        if (!UnifiedField::Detail::Finite(light.center) || !FieldTrace::Detail::Unit(light.halfU, u) ||
            !FieldTrace::Detail::Unit(light.halfV, v) || std::abs(Detail::Dot(u,v)) > 1.0e-10 ||
            !light.rows || !light.columns)
            return Status::InvalidInput;
        if (light.rows > opts.maxRays / light.columns)
            return Status::BudgetExceeded;

        Detail::Probe<Evaluate> probe{evaluate, opts.maxEvaluations};
        const auto start = Detail::CheckStart(probe, frame, bounds, opts.hitTolerance);
        if (start != Status::Ok) return start;
        unsigned visible = 0, traced = 0;
        for (std::uint32_t y = 0; y < light.rows; ++y)
            for (std::uint32_t x = 0; x < light.columns; ++x)
            {
                const double s = 2.0 * (x + 0.5) / light.columns - 1.0;
                const double t = 2.0 * (y + 0.5) / light.rows - 1.0;
                const Vec3 emitter = Detail::AddScaled(Detail::AddScaled(light.center, light.halfU, s), light.halfV, t);
                Vec3 geometric;
                if (!FieldTrace::Detail::Unit(UnifiedField::Detail::Relative(emitter, receiver.position), geometric))
                    return Status::InvalidInput;
                if (Detail::Dot(frame.normal, geometric) <= 0)
                    continue;
                const Vec3 ray = UnifiedField::Detail::Relative(emitter, frame.offset);
                const double distance = std::hypot(ray.x, ray.y, ray.z);
                const double end = distance - 2.0 * opts.hitTolerance;
                // Terminate before the emitter. If this is not distinguishable
                // in the current coordinate frame, do not classify the ray.
                if (!std::isfinite(distance) || !(end > 0 && end < distance))
                    return Status::Indeterminate;
                const auto status = Detail::TraceVisibility(frame, ray, end, bounds, opts, probe, visible);
                if (status != Status::Ok) return status;
                ++traced;
            }
        out = {double(visible) / (light.rows*light.columns), traced, probe.evaluations};
        return Status::Ok;
    }

    // Cosine-weighted deterministic hemisphere quadrature of binary ambient
    // visibility up to maxDistance. This is not bent normals, irradiance or GI.
    // Uses the same metric, offset and failure contract as RectangleVisibility.
    template<class Evaluate>
    [[nodiscard]] Status HemisphereVisibility(Receiver receiver, Hemisphere hemisphere, FieldTrace::Bounds bounds,
                                              Evaluate&& evaluate, const Options& opts, Result& out)
    {
        Detail::Frame frame;
        const auto geometry = Detail::Setup(receiver, bounds, opts, frame);
        if (geometry != Status::Ok) return geometry;
        if (!UnifiedField::Detail::PositiveLength(hemisphere.maxDistance) ||
            hemisphere.maxDistance <= opts.hitTolerance || !hemisphere.samples)
            return Status::InvalidInput;
        if (hemisphere.samples > opts.maxRays)
            return Status::BudgetExceeded;
        Detail::Probe<Evaluate> probe{evaluate, opts.maxEvaluations};
        const auto start = Detail::CheckStart(probe, frame, bounds, opts.hitTolerance);
        if (start != Status::Ok) return start;

        const Vec3 helper = std::abs(frame.normal.x) < .75 ? Vec3{1,0,0} : Vec3{0,1,0};
        Vec3 tangent;
        if (!FieldTrace::Detail::Unit(Detail::Cross(helper, frame.normal), tangent))
            return Status::InvalidInput;
        const Vec3 bitangent = Detail::Cross(frame.normal, tangent);
        constexpr double goldenAngle = 2.399963229728653322;
        unsigned visible = 0;
        for (std::uint32_t i = 0; i < hemisphere.samples; ++i)
        {
            const double u = (i + 0.5) / hemisphere.samples;
            const double mu = std::sqrt(1.0 - u);
            const double radius = std::sqrt(u);
            const double phi = goldenAngle * i;
            const Vec3 ray = Detail::AddScaled(Detail::AddScaled(Detail::AddScaled({}, frame.normal, mu),
                                    tangent, radius * std::cos(phi)), bitangent, radius * std::sin(phi));
            const auto status = Detail::TraceVisibility(frame, ray, hemisphere.maxDistance, bounds, opts, probe, visible);
            if (status != Status::Ok) return status;
        }
        out = {double(visible) / hemisphere.samples, hemisphere.samples, probe.evaluations};
        return Status::Ok;
    }
}
