#pragma once

#include "fieldcore.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <type_traits>

namespace UnifiedField::FieldGrid
{
    enum class Boundary
    {
        Reject, // Invalid outside the inclusive first/last sample positions.
        Zero,   // Immediately return zero (material ID 0) outside, without reading storage.
        Clamp   // Evaluate on the nearest point of the inclusive sample domain.
    };

    struct Layout
    {
        Vec3 origin{};                  // Metres; position of sample (0,0,0), not a cell boundary.
        Vec3 spacing{1.0, 1.0, 1.0};   // Positive metres per axis; dimension 1 has zero extent.
        std::array<std::size_t, 3> shape{};
    };

    namespace Detail
    {
        inline bool IsContinuous(FieldKind kind) noexcept
        {
            switch (kind)
            {
            case FieldKind::Density:
            case FieldKind::Scalar:
            case FieldKind::Temperature:
            case FieldKind::Pressure:
            case FieldKind::Moisture:
            case FieldKind::Emission:
            case FieldKind::Extinction:
                return true;
            default:
                return false;
            }
        }

        inline double Blend(double a, double b, double t) noexcept
        {
            if (!std::isfinite(a) || !std::isfinite(b))
                return std::numeric_limits<double>::quiet_NaN();
            // Avoid an overflowing (b-a) for large scalars of opposite sign.
            const double v = std::signbit(a) != std::signbit(b) ?
                std::fma(t, b, (1.0 - t) * a) : std::fma(t, b - a, a);
            // Preserve the convex range despite rounding near equal endpoints.
            return (std::max)((std::min)(a, b), (std::min)((std::max)(a, b), v));
        }
    }

    // A domain can read any existing backing whose dimensions match its Layout.
    // Fetch(x,y,z) returns a typed Sample or VectorSample by value, including an explicit
    // in-domain background where appropriate. A missing/invalid *weighted*
    // corner rejects the query. No periodic wrap, allocation or traversal
    // beyond the immediate cell is done by the domain.
    class Domain
    {
    public:
        explicit Domain(const Layout& layout) noexcept
            : m_Start{layout.origin.x, layout.origin.y, layout.origin.z},
              m_Spacing{layout.spacing.x, layout.spacing.y, layout.spacing.z}, m_Shape(layout.shape)
        {
            std::size_t count = 1;
            for (std::size_t axis = 0; axis < 3; ++axis)
            {
                const auto n = m_Shape[axis];
                const auto start = m_Start[axis];
                const auto step = m_Spacing[axis];
                if (!n || n - 1 > (std::uint64_t{1} << 52) ||
                    count > (std::numeric_limits<std::size_t>::max)() / n ||
                    !std::isfinite(start) || !UnifiedField::Detail::PositiveLength(step))
                    return;
                count *= n;
                m_End[axis] = Node(axis, n - 1);
                if (!std::isfinite(m_End[axis]) || !std::isfinite(step * static_cast<double>(n - 1)))
                    return;
                if (n > 1)
                {
                    // Reject a grid whose spacing is too fine to represent
                    // distinct sample positions over the whole metre extent.
                    const double far = (std::max)(std::abs(start), std::abs(m_End[axis]));
                    const double granularity = std::nextafter(far, std::numeric_limits<double>::infinity()) - far;
                    // Equal-to-ULP spacing can still collapse adjacent
                    // half-way nodes when both round to the same even result.
                    if (step <= granularity || !(m_End[axis] > start))
                        return;
                }
            }
            m_Size = count;
        }

        [[nodiscard]] bool IsValid() const noexcept
        {
            return m_Size != 0;
        }

        [[nodiscard]] std::size_t Size() const noexcept
        {
            return m_Size;
        }

        template<class Fetch>
        [[nodiscard]] Sample Linear(Vec3 p, FieldKind kind, Boundary boundary, Fetch&& fetch) const
        {
            if (!Detail::IsContinuous(kind))
                return {};
            std::array<Axis, 3> axes{};
            const auto mapped = Map(p, boundary, axes);
            if (mapped == Mapping::Invalid)
                return {};
            if (mapped == Mapping::Zero)
                return {0.0, 0, kind, DistanceQuality::None};
            const auto read = [&](std::size_t i, std::size_t j, std::size_t k)
            {
                const Sample v = fetch(i, j, k);
                return v.kind == kind && v.IsValid() ? v.value : std::numeric_limits<double>::quiet_NaN();
            };
            const double value = Trilinear<double>(axes, read, Detail::Blend);
            // A discrete material is not interpolated as continuous metadata.
            const Sample result{value, 0, kind, DistanceQuality::None};
            return result.IsValid() ? result : Sample{};
        }

        template<class Fetch>
        [[nodiscard]] VectorSample LinearVector(Vec3 p, FieldKind kind, Boundary boundary, Fetch&& fetch) const
        {
            if (kind != FieldKind::Vector && kind != FieldKind::Velocity)
                return {};
            std::array<Axis, 3> axes{};
            const auto mapped = Map(p, boundary, axes);
            if (mapped == Mapping::Invalid)
                return {};
            if (mapped == Mapping::Zero)
                return {{}, kind};

            const auto read = [&](std::size_t i, std::size_t j, std::size_t k)
            {
                const VectorSample v = fetch(i, j, k);
                return v.kind == kind && v.IsValid() ? v.value : VectorSample{}.value;
            };
            const auto blend = [](Vec3 a, Vec3 b, double t)
            {
                return Vec3{Detail::Blend(a.x, b.x, t), Detail::Blend(a.y, b.y, t), Detail::Blend(a.z, b.z, t)};
            };
            const VectorSample result{Trilinear<Vec3>(axes, read, blend), kind};
            return result.IsValid() ? result : VectorSample{};
        }

        template<class Fetch>
        [[nodiscard]] Sample NearestMaterial(Vec3 p, Boundary boundary, Fetch&& fetch) const
        {
            std::array<Axis, 3> axes{};
            const auto mapped = Map(p, boundary, axes);
            if (mapped == Mapping::Invalid)
                return {};
            if (mapped == Mapping::Zero)
                return Sample::Material(0);
            // Exact halfway case chooses the higher index.
            const auto pick = [](Axis a) { return a.t < 0.5 ? a.lo : a.hi; };
            const Sample result = fetch(pick(axes[0]), pick(axes[1]), pick(axes[2]));
            return result.kind == FieldKind::Material && result.IsValid() ? result : Sample{};
        }

    private:
        template<class T> friend class DenseView;
        struct Axis { std::size_t lo = 0, hi = 0; double t = 0.0; };
        enum class Mapping { Invalid, Zero, Inside };

        template<class Value, class Read, class Blend>
        static Value Trilinear(const std::array<Axis, 3>& axes, const Read& read, const Blend& blend)
        {
            const auto& x = axes[0];
            const auto& y = axes[1];
            const auto& z = axes[2];
            const auto alongX = [&](std::size_t j, std::size_t k)
            {
                const Value a = read(x.lo, j, k);
                return x.lo == x.hi ? a : blend(a, read(x.hi, j, k), x.t);
            };
            const auto alongY = [&](std::size_t k)
            {
                const Value a = alongX(y.lo, k);
                return y.lo == y.hi ? a : blend(a, alongX(y.hi, k), y.t);
            };
            const Value a = alongY(z.lo);
            return z.lo == z.hi ? a : blend(a, alongY(z.hi), z.t);
        }

        double Node(std::size_t axis, std::size_t index) const noexcept
        {
            return std::fma(m_Spacing[axis], static_cast<double>(index), m_Start[axis]);
        }

        Axis MapAxis(std::size_t axis, double p) const noexcept
        {
            const auto last = m_Shape[axis] - 1;
            if (p <= m_Start[axis] || last == 0)
                return {};
            if (p >= m_End[axis])
                return {last, last, 0.0};

            // Estimate a bracket in O(1), then use the actual, representable
            // node coordinates for interpolation to preserve exact node hits.
            const double q = (p - m_Start[axis]) / m_Spacing[axis];
            std::size_t lo = static_cast<std::size_t>((std::min)(q, static_cast<double>(last - 1)));
            std::size_t hi = lo + 1;
            double a = Node(axis, lo), b = Node(axis, hi);
            if (p < a || p > b)
            {
                // Rounding in a very large coordinate range can shift the
                // estimate by a cell. Fall back to the exact monotone bracket.
                lo = 0;
                hi = last;
                while (hi - lo > 1)
                {
                    const auto mid = lo + (hi - lo) / 2;
                    if (p < Node(axis, mid))
                        hi = mid;
                    else
                        lo = mid;
                }
                a = Node(axis, lo);
                b = Node(axis, hi);
            }
            if (p == a)
                return {lo, lo, 0.0};
            if (p == b)
                return {hi, hi, 0.0};
            const double t = (p - a) / (b - a);
            // Only exact geometric endpoint hits collapse the stencil. An
            // interior fraction can round to zero near extreme scales, but
            // the other corner is still a required part of the cell.
            return {lo, hi, std::clamp(t, 0.0, 1.0)};
        }

        Mapping Map(Vec3 p, Boundary boundary, std::array<Axis, 3>& axes) const noexcept
        {
            if (!IsValid() || !UnifiedField::Detail::Finite(p) ||
                (boundary != Boundary::Reject && boundary != Boundary::Zero && boundary != Boundary::Clamp))
                return Mapping::Invalid;
            const std::array<double, 3> positions{p.x, p.y, p.z};
            for (std::size_t axis = 0; axis < 3; ++axis)
            {
                const auto coordinate = positions[axis];
                if (coordinate < m_Start[axis] || coordinate > m_End[axis])
                {
                    if (boundary == Boundary::Reject)
                        return Mapping::Invalid;
                    if (boundary == Boundary::Zero)
                        return Mapping::Zero;
                }
                axes[axis] = MapAxis(axis, coordinate);
            }
            return Mapping::Inside;
        }

        std::size_t LoadIndex(std::size_t x, std::size_t y, std::size_t z) const noexcept
        {
            // Called only from a validated query. The checked shape product
            // bounds these multiplications and the result below Size().
            return (z * m_Shape[1] + y) * m_Shape[0] + x;
        }

        std::array<double, 3> m_Start, m_Spacing, m_End{};
        std::array<std::size_t, 3> m_Shape;
        std::size_t m_Size = 0;
    };

    // Nonowning, read-only, tightly packed XYZ view. The caller must keep the
    // (data,count) buffer alive and not resize it while the view is in use.
    // Float/double stores sample continuous values; uint32 stores only IDs;
    // Vec3 packs a vector at each node. The caller declares its units at query.
    template<class T>
    class DenseView
    {
        static_assert(std::is_same_v<T, float> || std::is_same_v<T, double> ||
                          std::is_same_v<T, std::uint32_t> || std::is_same_v<T, Vec3>,
                      "Dense field storage must be float, double, uint32_t material IDs, or Vec3.");

    public:
        DenseView(const Domain& domain, const T* data, std::size_t count) noexcept
            : m_Domain(domain), m_Data(data),
              m_Valid(domain.IsValid() && data && count >= domain.Size() &&
                      domain.Size() <= static_cast<std::size_t>((std::numeric_limits<std::ptrdiff_t>::max)()) / sizeof(T))
        {}

        [[nodiscard]] bool IsValid() const noexcept
        {
            return m_Valid;
        }

        [[nodiscard]] Sample Linear(Vec3 p, FieldKind kind, Boundary boundary) const
        {
            if constexpr (std::is_floating_point_v<T>)
            {
                if (IsValid())
                    return m_Domain.Linear(p, kind, boundary, [&](std::size_t x, std::size_t y, std::size_t z)
                    {
                        return Sample{static_cast<double>(m_Data[m_Domain.LoadIndex(x, y, z)]),
                                      0, kind, DistanceQuality::None};
                    });
            }
            return {};
        }

        [[nodiscard]] VectorSample LinearVector(Vec3 p, FieldKind kind, Boundary boundary) const
        {
            if constexpr (std::is_same_v<T, Vec3>)
            {
                if (IsValid())
                    return m_Domain.LinearVector(p, kind, boundary, [&](std::size_t x, std::size_t y, std::size_t z)
                    {
                        return VectorSample{m_Data[m_Domain.LoadIndex(x, y, z)], kind};
                    });
            }
            return {};
        }

        [[nodiscard]] Sample NearestMaterial(Vec3 p, Boundary boundary) const
        {
            if constexpr (std::is_same_v<T, std::uint32_t>)
            {
                if (IsValid())
                    return m_Domain.NearestMaterial(p, boundary, [&](std::size_t x, std::size_t y, std::size_t z)
                    {
                        return Sample::Material(m_Data[m_Domain.LoadIndex(x, y, z)]);
                    });
            }
            return {};
        }

    private:
        Domain m_Domain;
        const T* m_Data;
        bool m_Valid;
    };

    // Three signed scalar stores in m/s, with their respective first sample
    // locations explicitly defined by the caller. No inferred half-cell shift.
    // Reject provides a jointly sampled vector only in the common coverage
    // of all three components. Zero/Clamp extend each component independently.
    template<class T>
    class StaggeredVelocityView
    {
        static_assert(std::is_same_v<T, float> || std::is_same_v<T, double>,
                      "Staggered velocity component stores must be float or double.");

    public:
        StaggeredVelocityView(const DenseView<T>& u, const DenseView<T>& v, const DenseView<T>& w) noexcept
            : m_U(u), m_V(v), m_W(w)
        {}

        [[nodiscard]] bool IsValid() const noexcept
        {
            return m_U.IsValid() && m_V.IsValid() && m_W.IsValid();
        }

        [[nodiscard]] VectorSample SampleAt(Vec3 p, Boundary boundary) const
        {
            if (!IsValid())
                return {};
            const auto u = m_U.Linear(p, FieldKind::Scalar, boundary);
            if (!u.IsValid())
                return {};
            const auto v = m_V.Linear(p, FieldKind::Scalar, boundary);
            if (!v.IsValid())
                return {};
            const auto w = m_W.Linear(p, FieldKind::Scalar, boundary);
            if (!w.IsValid())
                return {};
            return VectorSample::VelocityMetresPerSecond({u.value, v.value, w.value});
        }

    private:
        DenseView<T> m_U, m_V, m_W;
    };
}
