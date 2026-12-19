#pragma once

#include "fieldshapes.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <type_traits>

namespace UnifiedField::FieldGraph
{
    using NodeId = std::uint32_t;
    inline constexpr NodeId NoNode = (std::numeric_limits<NodeId>::max)();
    // Authoring can have dormant nodes. Only the selected output's subgraph is executable.
    inline constexpr std::size_t MaxSourceNodes = 256;
    inline constexpr std::uint32_t MaxProgramNodes = 32;

    // Must match shader/hlsl/UnifiedFieldEvaluation.hlsli.
    enum class Op : std::uint32_t
    {
        Sphere = 0, Box = 1, RoundedBox = 2, Capsule = 3, Plane = 4, Gyroid = 5, Union = 6, Difference = 7
    };

    struct Node
    {
        NodeId id = NoNode;
        Op op = Op::Sphere;
        FieldKind kind = FieldKind::SignedSurface;
        std::uint32_t material = 0;
        NodeId first = NoNode;
        NodeId second = NoNode;
        // CPU authoring precision. Uses the same parameter lanes as the packed node.
        std::array<double, 4> a{};
        std::array<double, 4> b{};
    };

    // Float4 a, float4 b, uint4 meta = {opcode, material, first-local-index, second-local-index}.
    // Leaf child lanes and all unused parameter lanes are canonical positive zero.
    struct PackedNode
    {
        std::array<float, 4> a{};
        std::array<float, 4> b{};
        std::array<std::uint32_t, 4> meta{};
    };

    static_assert(sizeof(float) == 4 && std::numeric_limits<float>::is_iec559);
    static_assert(std::endian::native == std::endian::little);
    static_assert(std::is_standard_layout_v<PackedNode> && std::is_trivially_copyable_v<PackedNode>);
    static_assert(sizeof(PackedNode) == 48 && offsetof(PackedNode, a) == 0 &&
                  offsetof(PackedNode, b) == 16 && offsetof(PackedNode, meta) == 32);

    enum class CompileStatus
    {
        Ok, SourceLimit, ProgramLimit, InvalidId, DuplicateId, MissingOutput, MissingInput,
        UnexpectedInput, Cycle, UnknownOp, TypeMismatch, InvalidParameter
    };

    struct CompileResult
    {
        CompileStatus status = CompileStatus::Ok;
        NodeId node = NoNode;
        NodeId input = NoNode;

        bool Succeeded() const noexcept { return status == CompileStatus::Ok; }
    };

    class Program
    {
      public:
        // Local node indices are zero-based within this exact span; its last node is the selected output.
        std::span<const PackedNode> Nodes() const noexcept { return {m_Nodes.data(), m_Count}; }

      private:
        std::array<PackedNode, MaxProgramNodes> m_Nodes{};
        std::uint32_t m_Count = 0;

        friend CompileResult Compile(std::span<const Node>, NodeId, Program&) noexcept;
    };

    namespace Detail
    {
        inline bool Binary(Op op) noexcept { return op == Op::Union || op == Op::Difference; }

        // Reject nonzero values that would become zero or subnormal: some GPU
        // operations flush subnormals. Exact signed zero is canonicalized.
        inline bool ToFloat(double value, float& packed) noexcept
        {
            constexpr double max = (std::numeric_limits<float>::max)();
            if (!std::isfinite(value) || std::abs(value) > max)
                return false;
            packed = value == 0.0 ? 0.0f : static_cast<float>(value);
            return value == 0.0 || std::abs(packed) >= (std::numeric_limits<float>::min)();
        }

        inline bool PackParameters(const Node& node, unsigned usedA, unsigned usedB, PackedNode& packed) noexcept
        {
            for (unsigned i = 0; i < 4; ++i)
            {
                const unsigned lane = 1u << i;
                if ((usedA & lane) ? !ToFloat(node.a[i], packed.a[i]) : node.a[i] != 0.0)
                    return false;
                if ((usedB & lane) ? !ToFloat(node.b[i], packed.b[i]) : node.b[i] != 0.0)
                    return false;
            }
            return true;
        }

        inline CompileStatus Pack(const Node& node, PackedNode& packed) noexcept
        {
            if (node.kind != FieldKind::SignedSurface)
                return CompileStatus::TypeMismatch;

            unsigned usedA = 0, usedB = 0;
            switch (node.op)
            {
            case Op::Sphere: usedA = 0b1111; break;
            case Op::Box: usedA = 0b0111; usedB = 0b0111; break;
            case Op::RoundedBox:
            case Op::Capsule: usedA = 0b1111; usedB = 0b0111; break;
            case Op::Plane: usedA = 0b0111; usedB = 0b0111; break;
            case Op::Gyroid: usedA = 0b1111; usedB = 0b0001; break;
            case Op::Union:
            case Op::Difference: break;
            default: return CompileStatus::UnknownOp;
            }
            if (!Binary(node.op) && (node.first != NoNode || node.second != NoNode))
                return CompileStatus::UnexpectedInput;
            if ((Binary(node.op) && node.material != 0) || !PackParameters(node, usedA, usedB, packed))
                return CompileStatus::InvalidParameter;
            packed.meta = {static_cast<std::uint32_t>(node.op), node.material, 0, 0};

            switch (node.op)
            {
            case Op::Sphere:
            case Op::Gyroid:
                return packed.a[3] > 0.0f ? CompileStatus::Ok : CompileStatus::InvalidParameter;
            case Op::Box:
            case Op::RoundedBox:
                return packed.b[0] > 0.0f && packed.b[1] > 0.0f && packed.b[2] > 0.0f && packed.a[3] >= 0.0f
                           ? CompileStatus::Ok : CompileStatus::InvalidParameter;
            case Op::Capsule:
            {
                // The shader accepts exactly coincident endpoints as a sphere.
                // But silently collapsing distinct authored endpoints is a bad conversion.
                const bool sameSource = node.a[0] == node.b[0] && node.a[1] == node.b[1] && node.a[2] == node.b[2];
                const double dx = double(packed.b[0]) - packed.a[0], dy = double(packed.b[1]) - packed.a[1],
                             dz = double(packed.b[2]) - packed.a[2];
                const double dominant = (std::max)({std::abs(dx), std::abs(dy), std::abs(dz)});
                const bool validAxis = dominant == 0.0 ? sameSource :
                    dominant >= (std::numeric_limits<float>::min)() &&
                    std::hypot(dx, dy, dz) <= (std::numeric_limits<float>::max)();
                return packed.a[3] > 0.0f && validAxis ? CompileStatus::Ok : CompileStatus::InvalidParameter;
            }
            case Op::Plane:
                return packed.b[0] != 0.0f || packed.b[1] != 0.0f || packed.b[2] != 0.0f
                           ? CompileStatus::Ok : CompileStatus::InvalidParameter;
            default:
                return CompileStatus::Ok;
            }
        }

        inline Sample EvaluateLeaf(const PackedNode& node, Vec3 p) noexcept
        {
            const Vec3 a{node.a[0], node.a[1], node.a[2]}, b{node.b[0], node.b[1], node.b[2]};
            const auto material = node.meta[1];
            switch (static_cast<Op>(node.meta[0]))
            {
            case Op::Sphere: return Sphere(p, a, node.a[3], material);
            case Op::Box: return Box(p, a, b, material);
            case Op::RoundedBox: return Shapes::RoundedBox(p, a, b, node.a[3], material);
            case Op::Capsule: return Shapes::Capsule(p, a, b, node.a[3], material);
            case Op::Plane: return Shapes::Plane(p, a, b, material);
            case Op::Gyroid: return Shapes::Gyroid(p, a, node.a[3], node.b[0], material);
            default: return {};
            }
        }
    }

    // IDs must be globally unambiguous, but only the selected output must form a
    // valid executable subgraph. Build a separate program, then replace in one step.
    [[nodiscard]] inline CompileResult Compile(std::span<const Node> nodes, NodeId output, Program& program) noexcept
    {
        if (nodes.size() > MaxSourceNodes)
            return {CompileStatus::SourceLimit, output};
        if (output == NoNode)
            return {CompileStatus::MissingOutput, output};

        struct Reference
        {
            NodeId id;
            std::uint16_t index;
        };
        static_assert(MaxSourceNodes <= (std::numeric_limits<std::uint16_t>::max)());
        std::array<Reference, MaxSourceNodes> ids;
        for (std::size_t i = 0; i < nodes.size(); ++i)
        {
            if (nodes[i].id == NoNode)
                return {CompileStatus::InvalidId, nodes[i].id};
            ids[i] = {nodes[i].id, static_cast<std::uint16_t>(i)};
        }
        const auto end = ids.begin() + static_cast<std::ptrdiff_t>(nodes.size());
        std::sort(ids.begin(), end, [](Reference a, Reference b) { return a.id < b.id; });
        for (auto it = ids.begin(); it != end; ++it)
        {
            if (it != ids.begin() && it->id == (it - 1)->id)
                return {CompileStatus::DuplicateId, it->id};
        }
        const auto lookup = [&](NodeId id) {
            const auto it = std::lower_bound(ids.begin(), end, id, [](Reference candidate, NodeId wanted) {
                return candidate.id < wanted;
            });
            return it == end || it->id != id ? nodes.size() : static_cast<std::size_t>(it->index);
        };

        const auto root = lookup(output);
        if (root == nodes.size())
            return {CompileStatus::MissingOutput, output};
        enum class Mark : std::uint8_t { New, Visiting, Done };
        std::array<Mark, MaxSourceNodes> marks{};
        std::array<std::uint32_t, MaxSourceNodes> compiledIndex{};
        std::uint32_t reached = 0;
        Program candidate;

        const auto visit = [&](auto& self, std::size_t index, NodeId parent) -> CompileResult {
            const auto& node = nodes[index];
            if (marks[index] == Mark::Done)
                return {};
            if (marks[index] == Mark::Visiting)
                return {CompileStatus::Cycle, parent, node.id};
            if (++reached > MaxProgramNodes)
                return {CompileStatus::ProgramLimit, node.id};
            marks[index] = Mark::Visiting;
            PackedNode packed;
            const auto validation = Detail::Pack(node, packed);
            if (validation != CompileStatus::Ok)
                return {validation, node.id};
            if (Detail::Binary(node.op))
            {
                const std::array<NodeId, 2> inputs{node.first, node.second};
                for (unsigned i = 0; i < 2; ++i)
                {
                    const auto input = lookup(inputs[i]);
                    if (input == nodes.size())
                        return {CompileStatus::MissingInput, node.id, inputs[i]};
                    const auto result = self(self, input, node.id);
                    if (!result.Succeeded())
                        return result;
                    packed.meta[2 + i] = compiledIndex[input];
                }
            }
            compiledIndex[index] = candidate.m_Count;
            candidate.m_Nodes[candidate.m_Count++] = packed;
            marks[index] = Mark::Done;
            return {};
        };
        const auto result = visit(visit, root, NoNode);
        if (result.Succeeded())
            program = candidate;
        return result;
    }

    // Keep shared CPU shape semantics. Uses the uploaded program's already
    // narrowed parameters, but CPU double arithmetic is not a shader-bit oracle.
    [[nodiscard]] inline Sample Evaluate(const Program& program, Vec3 p) noexcept
    {
        const auto nodes = program.Nodes();
        if (nodes.empty() || !UnifiedField::Detail::Finite(p))
            return {};
        std::array<Sample, MaxProgramNodes> values;
        for (std::size_t i = 0; i < nodes.size(); ++i)
        {
            const auto& node = nodes[i];
            const auto op = static_cast<Op>(node.meta[0]);
            Sample value;
            if (Detail::Binary(op))
            {
                const auto a = node.meta[2], b = node.meta[3];
                if (a >= i || b >= i)
                    return {};
                value = op == Op::Union ? Union(values[a], values[b]) : Difference(values[a], values[b]);
            }
            else
                value = Detail::EvaluateLeaf(node, p);
            if (!value.IsValid())
                return {};
            values[i] = value;
        }
        return values[nodes.size() - 1];
    }
}
