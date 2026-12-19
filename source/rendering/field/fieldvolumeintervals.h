#pragma once

#include "fieldbrickbounds.h"
#include "fieldvolumeray.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <new>
#include <utility>
#include <vector>

namespace UnifiedField::FieldVolumeIntervals
{
    inline constexpr std::size_t MaxVisits = 2 * FieldBrickBounds::MaxBricks;
    struct Options
    {
        std::size_t maxVisits = 4096;
        std::size_t maxCertificates = 1024;
    };

    enum class Status { Ok, InvalidInput, IncompatibleDirectories, BudgetExceeded };

    namespace Detail
    {
        using Index = FieldBrickBounds::Index;
        using Certificate = FieldVolumeRay::CertifiedEmptyInterval;
        using Interval = FieldVolumeRay::Interval;
        using Axes = std::array<double, 3>;

        inline Axes Components(Vec3 v) noexcept { return {v.x, v.y, v.z}; }

        inline bool Compatible(const FieldBrickBounds::Directory& a, const FieldBrickBounds::Directory& b,
                               std::uint64_t revision) noexcept
        {
            if (!a.IsValid() || !b.IsValid() || a.Kind() != FieldKind::Extinction || b.Kind() != FieldKind::Emission ||
                a.SourceRevision() != revision || b.SourceRevision() != revision ||
                a.ClippedCells().begin != b.ClippedCells().begin || a.ClippedCells().end != b.ClippedCells().end ||
                a.BrickShape() != b.BrickShape())
                return false;
            const auto& p = a.GridLayout();
            const auto& q = b.GridLayout();
            if (p.shape != q.shape || Components(p.origin) != Components(q.origin) ||
                Components(p.spacing) != Components(q.spacing))
                return false;
            // Matching total clip, shape and extent of the first brick give
            // the same regular partition, including its potentially short tail.
            const auto x = a.BrickCellsAt({0, 0, 0});
            const auto y = b.BrickCellsAt({0, 0, 0});
            return x && y && x->begin == y->begin && x->end == y->end;
        }

        struct RayData
        {
            Axes origin, direction, gridOrigin, spacing;
        };

        inline bool BoundPlane(double world, double origin, double direction,
                               double& lower, double& upper) noexcept
        {
            // Express (world-origin)/direction with a positive denominator.
            if (direction < 0)
            {
                std::swap(world, origin);
                direction = -direction;
            }
            const double difference = world - origin;
            if (!std::isfinite(difference))
                return false;
            if (direction == 1.0)
            {
                // Error-free TwoSum(world, -origin) under default IEEE
                // arithmetic. Axial exact endpoints can stitch with no guard gap.
                const double b = difference - world;
                const double residual = (world - (difference - b)) + (-origin - b);
                if (residual == 0.0)
                {
                    lower = upper = difference;
                    return true;
                }
            }

            const double infinity = std::numeric_limits<double>::infinity();
            // Expand after subtraction and again after division. This encloses
            // the true plane distance without a scene-sized arbitrary epsilon.
            lower = std::nextafter(std::nextafter(difference, -infinity) / direction, -infinity);
            upper = std::nextafter(std::nextafter(difference, infinity) / direction, infinity);
            return lower <= upper;
        }

        // Outer clip is a traversal aid only. The certificate uses an inner clip:
        // emitted times are proven inside all closed slabs, even near corner hits.
        inline bool Clip(const RayData& ray, const FieldBrickBounds::CellBox& nodes, bool inner,
                         Interval& interval) noexcept
        {
            for (std::size_t axis = 0; axis < 3; ++axis)
            {
                const double lo = std::fma(ray.spacing[axis], static_cast<double>(nodes.begin[axis]),
                                           ray.gridOrigin[axis]);
                const double hi = std::fma(ray.spacing[axis], static_cast<double>(nodes.end[axis]),
                                           ray.gridOrigin[axis]);
                const double origin = ray.origin[axis], direction = ray.direction[axis];
                if (direction == 0.0)
                {
                    if (origin < lo || origin > hi)
                        return false;
                    continue;
                }
                double enterLow, enterHigh, exitLow, exitHigh;
                if (!BoundPlane(direction > 0 ? lo : hi, origin, direction, enterLow, enterHigh) ||
                    !BoundPlane(direction > 0 ? hi : lo, origin, direction, exitLow, exitHigh))
                {
                    if (inner)
                        return false;
                    continue;
                }
                interval.nearMetres = (std::max)(interval.nearMetres, inner ? enterHigh : enterLow);
                interval.farMetres = (std::min)(interval.farMetres, inner ? exitLow : exitHigh);
                if (!(interval.farMetres > interval.nearMetres))
                    return false;
            }
            return true;
        }

        struct Traversal
        {
            const FieldBrickBounds::Directory& extinction;
            const FieldBrickBounds::Directory& emission;
            const RayData& ray;
            std::size_t remaining;
            std::vector<Certificate> ranges;

            bool Visit(const Index& first, const Index& end, Interval outer)
            {
                if (!remaining)
                    return false;
                --remaining;
                const auto cornerA = extinction.BrickCellsAt(first);
                const auto cornerB = extinction.BrickCellsAt({end[0] - 1, end[1] - 1, end[2] - 1});
                if (!cornerA || !cornerB)
                    return true;
                const FieldBrickBounds::CellBox nodes{cornerA->begin, cornerB->end};
                if (!Clip(ray, nodes, false, outer))
                    return true;

                std::size_t split = 0;
                for (std::size_t axis = 1; axis < 3; ++axis)
                    if (end[axis] - first[axis] > end[split] - first[split])
                        split = axis;
                const std::size_t span = end[split] - first[split];
                if (span > 1)
                {
                    // Implicit balanced hierarchy over the existing directory.
                    // Each recursion halves an axis; no acceleration structure
                    // is allocated, and even missed child checks use the budget.
                    Index mid = end;
                    mid[split] = first[split] + span / 2;
                    if (!Visit(first, mid, outer))
                        return false;
                    mid = first;
                    mid[split] = first[split] + span / 2;
                    return Visit(mid, end, outer);
                }

                const auto* e = extinction.FindBrick(first);
                const auto* l = emission.FindBrick(first);
                if (e && l && e->IsExactlyZero() && l->IsExactlyZero() && Clip(ray, nodes, true, outer))
                    ranges.push_back({outer, 0, 0});
                return true;
            }
        };
    }

    // Source directories must refer to the same immutable trilinear lattice/frame
    // and expected revision as the downstream evaluator. This adapter does not
    // certify coordinate warps, additional sources, unsampled cells or tiles from
    // another frame. The ray uses the same metre-space normalization as FieldVolumeRay.
    // On failure, out is unchanged and the caller can run its ordinary dense path.
    [[nodiscard]] inline Status Build(const FieldBrickBounds::Directory& extinction,
                                      const FieldBrickBounds::Directory& emission, std::uint64_t revision,
                                      FieldVolumeRay::Ray ray, FieldVolumeRay::Interval interval, Options options,
                                      std::vector<FieldVolumeRay::CertifiedEmptyInterval>& out)
    {
        Vec3 unit;
        if (!UnifiedField::Detail::Finite(ray.origin) || !FieldVolumeRay::Detail::Normalize(ray.direction, unit) ||
            !std::isfinite(interval.nearMetres) || !std::isfinite(interval.farMetres) ||
            !(interval.nearMetres >= 0 && interval.farMetres >= interval.nearMetres))
            return Status::InvalidInput;
        if (!Detail::Compatible(extinction, emission, revision))
            return Status::IncompatibleDirectories;
        if (options.maxVisits > MaxVisits || options.maxCertificates > VolumeOptics::MaxSegments)
            return Status::BudgetExceeded;
        if (interval.nearMetres == interval.farMetres)
        {
            out.clear();
            return Status::Ok;
        }

        const auto& layout = extinction.GridLayout();
        const Detail::RayData data{Detail::Components(ray.origin), Detail::Components(unit),
                                  Detail::Components(layout.origin), Detail::Components(layout.spacing)};
        Detail::Traversal traversal{extinction, emission, data, options.maxVisits, {}};
        try
        {
            if (!traversal.Visit({0, 0, 0}, extinction.BrickShape(), interval))
                return Status::BudgetExceeded;
        }
        catch (const std::bad_alloc&)
        {
            return Status::BudgetExceeded;
        }

        // Traversal subdivision is spatial, not ray ordered. Merge only intervals
        // already proven to touch/overlap. Do not bridge roundoff guard gaps.
        auto& v = traversal.ranges;
        std::sort(v.begin(), v.end(), [](const Detail::Certificate& a, const Detail::Certificate& b)
        {
            return a.range.nearMetres < b.range.nearMetres;
        });
        std::size_t count = 0;
        for (const auto& cert : v)
        {
            if (count && v[count - 1].range.farMetres >= cert.range.nearMetres)
            {
                auto& far = v[count - 1].range.farMetres;
                far = (std::max)(far, cert.range.farMetres);
            }
            else
                v[count++] = cert;
        }
        if (count > options.maxCertificates)
            return Status::BudgetExceeded;
        v.resize(count);
        out = std::move(v);
        return Status::Ok;
    }
}
