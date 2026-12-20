#pragma once

#include "fieldvolumeasset.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <new>
#include <utility>
#include <vector>

namespace UnifiedField::FieldOpticalTexture
{
    inline constexpr unsigned MaxNodes = 64;
    inline constexpr std::size_t MaxTexels = static_cast<std::size_t>(MaxNodes) * MaxNodes * MaxNodes;
    inline constexpr std::size_t MaxBytes = MaxTexels * 8;

    // RGB: emitted radiance per metre, A: total extinction in inverse metres.
    // This is not mass density or a phase function. The Nebula preset uses
    // extinction as absorption only, unlike NaturalScience condensate.
    struct Channels
    {
        Sample extinction = Sample::ExtinctionPerMetre(0);
        std::array<Sample, 3> emission{
            Sample::EmissionCoefficient(0), Sample::EmissionCoefficient(0), Sample::EmissionCoefficient(0)};

        FieldVolumeRay::OpticalSample Optical(unsigned channel) const noexcept
        {
            FieldVolumeRay::OpticalSample out;
            if (channel >= emission.size())
            {
                out.extinction = Sample::ExtinctionPerMetre(-1);
                out.emission = Sample::EmissionCoefficient(-1);
                return out;
            }
            out.extinction = extinction;
            out.emission = emission[channel];
            return out;
        }
    };

    struct Request
    {
        Vec3 minimumMetres{}, maximumMetres{};
        std::array<unsigned, 3> nodes{32, 32, 32};
        std::uint64_t revision = 0;
    };

    // Canonical endpoints are finite floats, rounded outward from the
    // requested double AABB. Cell positions and GPU UVs use those endpoints.
    struct TextureLayout
    {
        std::array<float, 3> minimumMetres{}, maximumMetres{};
        std::array<unsigned, 3> nodes{};
    };

    struct Texel { std::array<std::uint16_t, 4> rgba{}; };
    static_assert(sizeof(Texel) == 8);

    enum class Status
    {
        Ok, InvalidRequest, PrecisionLoss, InvalidSample, NonVacuumBoundary, NonRepresentable, LimitExceeded
    };

    // Positive binary16, RNE except preserving very small positive inputs
    // as the smallest nonzero half. The absolute uplift is less than 2^-24
    // (per metre) and does not turn genuinely nonempty coefficients into
    // vacuum certificates. Overflow is rejected, not saturated.
    inline bool EncodePositiveHalf(double value, std::uint16_t& out) noexcept
    {
        if (!(value >= 0 && value <= 65504.0))
            return false;
        if (value == 0)
        {
            out = 0;
            return true;
        }
        const auto nearestEven = [](double x)
        {
            const auto base = static_cast<unsigned>(x);
            const double fraction = x - base;
            return base + (fraction > 0.5 || (fraction == 0.5 && (base & 1u)) ? 1u : 0u);
        };
        if (value < 0x1p-14)
        {
            out = static_cast<std::uint16_t>((std::max)(1u, nearestEven(std::ldexp(value, 24))));
            return true;
        }
        int exponent;
        const double significand = std::frexp(value, &exponent);
        unsigned quantized = nearestEven(std::ldexp(significand, 11));
        if (quantized == 2048)
        {
            ++exponent;
            quantized = 1024;
        }
        out = static_cast<std::uint16_t>((static_cast<unsigned>(exponent + 14) << 10u) | (quantized - 1024u));
        return true;
    }

    inline double DecodePositiveHalf(std::uint16_t word) noexcept
    {
        if (word > 0x7bff)
            return std::numeric_limits<double>::quiet_NaN();
        const unsigned exponent = word >> 10u, mantissa = word & 1023u;
        return exponent == 0 ? std::ldexp(static_cast<double>(mantissa), -24) :
            std::ldexp(static_cast<double>(1024u + mantissa), static_cast<int>(exponent) - 25);
    }

    namespace Detail
    {
        inline Status Axis(double lo, double hi, unsigned nodes, float& lower, float& upper) noexcept
        {
            constexpr double floatLimit = static_cast<double>((std::numeric_limits<float>::max)()) / 4;
            if (!(std::abs(lo) <= floatLimit && std::abs(hi) <= floatLimit && hi > lo))
                return Status::InvalidRequest;
            lower = static_cast<float>(lo);
            upper = static_cast<float>(hi);
            const float infinity = std::numeric_limits<float>::infinity();
            if (static_cast<double>(lower) > lo)
                lower = std::nextafter(lower, -infinity);
            if (static_cast<double>(upper) < hi)
                upper = std::nextafter(upper, infinity);
            const double span = static_cast<double>(upper) - lower;
            const float extreme = (std::max)(std::abs(lower), std::abs(upper));
            const float granularity = std::nextafter(extreme, infinity) - extreme;
            if (!(span >= 1e-5 && span / (nodes - 1u) > granularity))
                return Status::PrecisionLoss;
            return Status::Ok;
        }
    }

    class PackedTexture;

    template<class Evaluate>
    Status Build(const Request& request, Evaluate&& evaluate, PackedTexture& out);

    // CPU upload payload. X is fastest in the tightly packed RGBA16F rows
    // (a graphics backend can stage those rows into its required row pitch).
    class PackedTexture
    {
      public:
        const TextureLayout& Layout() const noexcept { return layout_; }
        const std::vector<Texel>& Texels() const noexcept { return texels_; }
        std::size_t Bytes() const noexcept { return texels_.size() * sizeof(Texel); }
        std::uint64_t Version() const noexcept { return revision_; }

        // Shader equivalent: u = (normalizedMetreCoordinate * (N - 1)
        // + 0.5) / N. First/last physical nodes map to texel centres, not
        // half a cell outside the published optical support.
        bool TextureUv(Vec3 p, Vec3& uv) const noexcept
        {
            Vec3 node;
            if (!NodeCoordinate(p, node))
                return false;
            uv = {(node.x + 0.5) / layout_.nodes[0], (node.y + 0.5) / layout_.nodes[1],
                  (node.z + 0.5) / layout_.nodes[2]};
            return true;
        }

        // Float texture filtering reference for the decoded coefficients.
        // Querying outside support returns exact zero of each correct type.
        // Invalid queries preserve the caller's sample.
        bool SampleAt(Vec3 p, Channels& out) const noexcept
        {
            if (texels_.empty() || !UnifiedField::Detail::Finite(p))
                return false;
            Vec3 node;
            if (!NodeCoordinate(p, node))
            {
                out = {};
                return true;
            }
            const std::array<double, 3> n{node.x, node.y, node.z};
            std::array<unsigned, 3> lo{}, hi{};
            std::array<double, 3> fraction{};
            for (unsigned axis = 0; axis < 3; ++axis)
            {
                lo[axis] = static_cast<unsigned>(n[axis]);
                hi[axis] = (std::min)(lo[axis] + 1, layout_.nodes[axis] - 1);
                fraction[axis] = n[axis] - lo[axis];
            }
            std::array<double, 4> v{};
            for (unsigned z = 0; z < 2; ++z)
                for (unsigned y = 0; y < 2; ++y)
                    for (unsigned x = 0; x < 2; ++x)
                    {
                        const double w = (x ? fraction[0] : 1.0 - fraction[0]) *
                                         (y ? fraction[1] : 1.0 - fraction[1]) *
                                         (z ? fraction[2] : 1.0 - fraction[2]);
                        if (w == 0)
                            continue;
                        const auto& sample = texels_[Index(x ? hi[0] : lo[0], y ? hi[1] : lo[1], z ? hi[2] : lo[2])];
                        for (unsigned c = 0; c < 4; ++c)
                            v[c] += w * DecodePositiveHalf(sample.rgba[c]);
                    }
            out = {Sample::ExtinctionPerMetre(v[3]), {Sample::EmissionCoefficient(v[0]),
                    Sample::EmissionCoefficient(v[1]), Sample::EmissionCoefficient(v[2])}};
            return true;
        }

      private:
        template<class Evaluate>
        friend Status Build(const Request&, Evaluate&&, PackedTexture&);

        std::size_t Index(unsigned x, unsigned y, unsigned z) const noexcept
        {
            return (static_cast<std::size_t>(z) * layout_.nodes[1] + y) * layout_.nodes[0] + x;
        }

        bool NodeCoordinate(Vec3 p, Vec3& node) const noexcept
        {
            if (texels_.empty())
                return false;
            const std::array<double, 3> values{p.x, p.y, p.z};
            std::array<double, 3> coord{};
            for (unsigned i = 0; i < 3; ++i)
            {
                const double lo = layout_.minimumMetres[i], hi = layout_.maximumMetres[i];
                if (!(values[i] >= lo && values[i] <= hi))
                    return false;
                coord[i] = ((values[i] - lo) / (hi - lo)) * (layout_.nodes[i] - 1u);
            }
            node = {coord[0], coord[1], coord[2]};
            return true;
        }

        TextureLayout layout_;
        std::uint64_t revision_ = 0;
        std::vector<Texel> texels_;
    };

    // Only typed extinction/emission can enter the packed texture. A boundary
    // node carrying non-zero energy/extinction is rejected rather than
    // clamped or truncated, so linear interpolation approaches vacuum at
    // every outer face of the volume. Errors leave existing payload intact.
    template<class Evaluate>
    Status Build(const Request& request, Evaluate&& evaluate, PackedTexture& out)
    {
        if (*std::max_element(request.nodes.begin(), request.nodes.end()) > MaxNodes)
            return Status::LimitExceeded;
        if (*std::min_element(request.nodes.begin(), request.nodes.end()) < 2)
            return Status::InvalidRequest;

        PackedTexture pending;
        auto& layout = pending.layout_;
        layout.nodes = request.nodes;
        pending.revision_ = request.revision;
        const std::array<double, 3> low{request.minimumMetres.x, request.minimumMetres.y, request.minimumMetres.z};
        const std::array<double, 3> high{request.maximumMetres.x, request.maximumMetres.y, request.maximumMetres.z};
        for (unsigned axis = 0; axis < 3; ++axis)
        {
            const auto status = Detail::Axis(low[axis], high[axis], layout.nodes[axis], layout.minimumMetres[axis],
                                             layout.maximumMetres[axis]);
            if (status != Status::Ok)
                return status;
        }
        const auto nx = layout.nodes[0], ny = layout.nodes[1], nz = layout.nodes[2];
        const auto node = [&](unsigned axis, unsigned i)
        {
            const double lo = layout.minimumMetres[axis], hi = layout.maximumMetres[axis];
            const unsigned last = layout.nodes[axis] - 1u;
            return i == last ? hi : std::fma(hi - lo, static_cast<double>(i) / last, lo);
        };
        try
        {
            pending.texels_.resize(static_cast<std::size_t>(nx) * ny * nz);
        }
        catch (const std::bad_alloc&)
        {
            return Status::LimitExceeded;
        }
        for (unsigned z = 0; z < nz; ++z)
            for (unsigned y = 0; y < ny; ++y)
                for (unsigned x = 0; x < nx; ++x)
                {
                    const auto s = evaluate(Vec3{node(0,x), node(1,y), node(2,z)});
                    if (s.extinction.kind != FieldKind::Extinction || !s.extinction.IsValid())
                        return Status::InvalidSample;
                    for (const auto& e : s.emission)
                        if (e.kind != FieldKind::Emission || !e.IsValid())
                            return Status::InvalidSample;
                    const std::array<double, 4> values{s.emission[0].value, s.emission[1].value,
                                                       s.emission[2].value, s.extinction.value};
                    const bool boundary = x == 0 || y == 0 || z == 0 || x + 1 == nx || y + 1 == ny || z + 1 == nz;
                    auto& t = pending.texels_[pending.Index(x, y, z)];
                    for (unsigned c = 0; c < 4; ++c)
                    {
                        if (boundary && values[c] != 0)
                            return Status::NonVacuumBoundary;
                        if (!EncodePositiveHalf(values[c], t.rgba[c]))
                            return Status::NonRepresentable;
                    }
                }
        out = std::move(pending);
        return Status::Ok;
    }

    inline Status BakeNebula(const FieldVolumeAsset::Recipe& model, std::array<unsigned, 3> nodes,
                             std::uint64_t revision, PackedTexture& out)
    {
        const FieldVolumePresets::GlowingNebula nebula(FieldVolumeAsset::ModelSettings(model));
        Vec3 lo, hi;
        if (!nebula.Bounds(lo, hi))
            return Status::InvalidRequest;
        return Build({lo, hi, nodes, revision}, [&](Vec3 p) { return nebula.Evaluate(p); }, out);
    }
}
