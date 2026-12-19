#pragma once

#include "fieldgraph.h"

#include <array>
#include <bit>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <new>
#include <span>
#include <stdexcept>
#include <string>

namespace UnifiedField::FieldGraph::Hlsl
{
    enum class Status
    {
        Ok, EmptyProgram, ProgramLimit, UnknownOp, InvalidDependency,
        InvalidPackedNode, UnreachableSlot, AllocationFailed
    };

    struct Result
    {
        Status status = Status::Ok;
        std::uint32_t slot = NoNode; // Zero-based Program slot, not authored node ID.
        bool Succeeded() const noexcept { return status == Status::Ok; }
    };

    namespace Detail
    {
        inline Result ValidateSlots(std::span<const PackedNode> nodes) noexcept
        {
            if (nodes.empty())
                return {Status::EmptyProgram};
            if (nodes.size() > MaxProgramNodes)
                return {Status::ProgramLimit};

            for (std::uint32_t i = 0; i < nodes.size(); ++i)
            {
                const auto& source = nodes[i];
                Node semantic;
                semantic.op = static_cast<Op>(source.meta[0]);
                semantic.material = source.meta[1];
                if (FieldGraph::Detail::Binary(semantic.op))
                {
                    if (source.meta[2] >= i || source.meta[3] >= i)
                        return {Status::InvalidDependency, i};
                    semantic.first = source.meta[2];
                    semantic.second = source.meta[3];
                }
                for (std::size_t lane = 0; lane < source.a.size(); ++lane)
                {
                    semantic.a[lane] = source.a[lane];
                    semantic.b[lane] = source.b[lane];
                }

                PackedNode canonical;
                const auto validation = FieldGraph::Detail::Pack(semantic, canonical);
                if (validation == CompileStatus::UnknownOp)
                    return {Status::UnknownOp, i};
                if (validation != CompileStatus::Ok)
                    return {Status::InvalidPackedNode, i};

                // The authoring compiler owns canonical lanes, finite values,
                // operation ranges and float conversion. Do not encode arbitrary
                // raw slots or silently repair them in the code generator.
                using Words = std::array<std::uint32_t, 12>;
                if (FieldGraph::Detail::Binary(semantic.op))
                {
                    canonical.meta[2] = source.meta[2];
                    canonical.meta[3] = source.meta[3];
                }
                if (std::bit_cast<Words>(canonical) != std::bit_cast<Words>(source))
                    return {Status::InvalidPackedNode, i};
            }

            std::array<bool, MaxProgramNodes> reachable{};
            reachable[nodes.size() - 1] = true;
            for (std::size_t i = nodes.size(); i-- > 0;)
            {
                if (reachable[i] && FieldGraph::Detail::Binary(static_cast<Op>(nodes[i].meta[0])))
                {
                    reachable[nodes[i].meta[2]] = true;
                    reachable[nodes[i].meta[3]] = true;
                }
            }
            for (std::uint32_t i = 0; i < nodes.size(); ++i)
                if (!reachable[i])
                    return {Status::UnreachableSlot, i};
            return {};
        }

        inline void AppendIndex(std::string& text, std::uint32_t slot)
        {
            // UInt32 fits in ten decimal digits. to_chars has no locale.
            char digits[10];
            const auto end = std::to_chars(digits, digits + sizeof(digits), slot);
            text.append(digits, end.ptr);
        }

        inline void AppendWord(std::string& text, std::uint32_t word)
        {
            constexpr char hex[] = "0123456789abcdef";
            text += "0x";
            for (unsigned i = 0; i < 8; ++i)
                text += hex[(word >> (28u - 4u * i)) & 15u];
            text += 'u';
        }

        template<typename Lane>
        inline void AppendBits(std::string& text, const std::array<Lane, 4>& lanes)
        {
            text += "uint4(";
            for (std::size_t i = 0; i < lanes.size(); ++i)
            {
                if (i != 0)
                    text += ", ";
                AppendWord(text, std::bit_cast<std::uint32_t>(lanes[i]));
            }
            text += ')';
        }

        inline void AppendValue(std::string& text, std::uint32_t slot)
        {
            text += "fieldValue";
            AppendIndex(text, slot);
        }

        inline void AppendLeaf(std::string& text, const PackedNode& node, std::uint32_t slot)
        {
            text += "    const UnifiedFieldNode fieldNode";
            AppendIndex(text, slot);
            text += " = {asfloat(";
            AppendBits(text, node.a);
            text += "), asfloat(";
            AppendBits(text, node.b);
            text += "), ";
            AppendBits(text, node.meta);
            text += "};\n    const UnifiedFieldSample ";
            AppendValue(text, slot);
            text += " = UnifiedFieldLeaf(fieldNode";
            AppendIndex(text, slot);
            text += ", fieldPosition);\n";
        }

        inline void AppendBinary(std::string& text, const PackedNode& node, std::uint32_t slot, Op op)
        {
            text += "    const UnifiedFieldSample ";
            AppendValue(text, slot);
            text += " = UnifiedFieldCombine(";
            AppendValue(text, node.meta[2]);
            text += ", ";
            AppendValue(text, node.meta[3]);
            text += op == Op::Difference ? ", true);\n" : ", false);\n";
        }

        [[nodiscard]] inline Result GenerateSlots(std::span<const PackedNode> nodes, std::string& output) noexcept
        {
            const auto validation = ValidateSlots(nodes);
            if (!validation.Succeeded())
                return validation;

            try
            {
                std::string text;
                text.reserve(256 + 424 * nodes.size());
                text += "// Generated from verified FieldGraph slots; one program per translation unit.\n"
                        "#include \"UnifiedFieldEvaluation.hlsli\"\n\n"
                        "UnifiedFieldSample UnifiedFieldGeneratedEvaluate(float3 fieldPosition)\n"
                        "{\n"
                        "    if (!UnifiedFieldFinite3(fieldPosition)) return UnifiedFieldInvalid();\n";
                for (std::uint32_t i = 0; i < nodes.size(); ++i)
                {
                    const auto& node = nodes[i];
                    const auto op = static_cast<Op>(node.meta[0]);
                    if (FieldGraph::Detail::Binary(op))
                        AppendBinary(text, node, i, op);
                    else
                        AppendLeaf(text, node, i);
                    text += "    if (!UnifiedFieldValid(";
                    AppendValue(text, i);
                    text += ")) return UnifiedFieldInvalid();\n";
                }
                text += "    return ";
                AppendValue(text, static_cast<std::uint32_t>(nodes.size() - 1));
                text += ";\n}\n";
                output.swap(text);
                return {};
            }
            catch (const std::bad_alloc&)
            {
                return {Status::AllocationFailed};
            }
            catch (const std::length_error&)
            {
                return {Status::AllocationFailed};
            }
        }
    }

    // Fixed HLSL API; include UnifiedFieldEvaluation.hlsli via the shader
    // include path. The function binds no global resources. It evaluates in
    // the packed local float metric, not the CPU evaluator's double arithmetic.
    // Failure leaves caller-owned output text unchanged.
    [[nodiscard]] inline Result Generate(const Program& program, std::string& output) noexcept
    {
        return Detail::GenerateSlots(program.Nodes(), output);
    }
}
