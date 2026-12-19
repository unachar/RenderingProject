#include "rendering/field/fieldgraphhlsl.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstdio>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace Field = UnifiedField;
namespace Graph = Field::FieldGraph;
namespace Hlsl = Graph::Hlsl;

void Check(bool success, const char* what)
{
    if (!success)
        throw std::runtime_error(what);
}

Graph::Node Make(Graph::NodeId id, Graph::Op op, std::array<double, 4> a = {},
                 std::array<double, 4> b = {}, std::uint32_t material = 0)
{
    Graph::Node node;
    node.id = id;
    node.op = op;
    node.a = a;
    node.b = b;
    node.material = material;
    return node;
}

Graph::Node Binary(Graph::NodeId id, Graph::Op op, Graph::NodeId a, Graph::NodeId b)
{
    auto node = Make(id,op);
    node.first = a;
    node.second = b;
    return node;
}

void ValidateTextGeneration()
{
    using enum Graph::Op;
    const float nextOne = std::bit_cast<float>(0x3f800001u);
    const std::vector<Graph::Node> graph{
        Make(5000, Sphere, {0,-0.0,0,nextOne}, {}, 0xffffffffu),
        Make(1, static_cast<Graph::Op>(0xffffff00u)), // dormant damaged branch
        Make(72, Box, {-2,0,0}, {1,1,1}, 881),
        Binary(90, Union, 5000, 72),
        Binary(99, Difference, 90, 5000),           // shared sphere, must evaluate once
    };
    Graph::Program p;
    std::string text = "unchanged sentinel";
    auto result = Hlsl::Generate(p, text);
    Check(result.status == Hlsl::Status::EmptyProgram && text == "unchanged sentinel",
          "Empty graph did not reject atomically");
    Check(Graph::Compile(graph, 99, p).Succeeded() && p.Nodes().size() == 4, "Compile selected graph");
    Check(Hlsl::Generate(p,text).Succeeded(), "Valid graph code generation failed");
    Check(text.find("#include \"UnifiedFieldEvaluation.hlsli\"") != std::string::npos &&
          text.find("UnifiedFieldSample UnifiedFieldGeneratedEvaluate(float3 fieldPosition)") != std::string::npos,
          "Generated HLSL public ABI missing");
    Check(text.find("0x3f800001u") != std::string::npos && text.find("0xffffffffu") != std::string::npos &&
          text.find("0x80000000u") == std::string::npos, "Packed bit lane missing or negative zero not canonical");
    Check(text.find("0xffffff00u") == std::string::npos && text.find("fieldValue4") == std::string::npos,
          "Unreachable or shared field emitted incorrectly");

    auto reversed = graph;
    std::reverse(reversed.begin(), reversed.end());
    Graph::Program reordered;
    std::string reorderedText;
    Check(Graph::Compile(reversed,99,reordered).Succeeded() &&
          Hlsl::Generate(reordered,reorderedText).Succeeded() && reorderedText == text,
          "Canonical program depends on source order");
    Graph::Program other;
    std::string otherText;
    Check(Graph::Compile(graph,72,other).Succeeded() && Hlsl::Generate(other,otherText).Succeeded() &&
          other.Nodes().size() == 1 && otherText != text &&
          otherText.find("UnifiedFieldCombine(") == std::string::npos,
          "Alternate output retained unrelated operations");
    Check(Graph::Compile(graph,1,p).status == Graph::CompileStatus::UnknownOp &&
          Hlsl::Generate(p,reorderedText).Succeeded() && reorderedText == text,
          "Unknown authoring op displaced the prior valid program");

    const auto slots = p.Nodes();
    const auto rejected = [&](std::span<const Graph::PackedNode> bad, Hlsl::Status status, std::uint32_t slot) {
        const auto badResult = Hlsl::Detail::GenerateSlots(bad, text);
        Check(badResult.status == status && badResult.slot == slot && text == reorderedText,
              "Malformed packed slot was generated or replaced prior text");
    };
    std::vector<Graph::PackedNode> corrupted(slots.begin(),slots.end());
    corrupted[0].meta[0] = 239;
    rejected(corrupted, Hlsl::Status::UnknownOp, 0);
    corrupted.assign(slots.begin(),slots.end());
    corrupted[2].meta[2] = 2; // self/rightward edge
    rejected(corrupted, Hlsl::Status::InvalidDependency, 2);
    corrupted.assign(slots.begin(),slots.end());
    corrupted[0].b[3] = -0.0f;
    rejected(corrupted, Hlsl::Status::InvalidPackedNode, 0);
    corrupted.assign(slots.begin(),slots.end());
    corrupted[0].a[3] = std::numeric_limits<float>::infinity();
    rejected(corrupted, Hlsl::Status::InvalidPackedNode, 0);
    corrupted.assign(slots.begin(),slots.end());
    corrupted[0].meta[2] = 1; // noncanonical leaf input channel
    rejected(corrupted, Hlsl::Status::InvalidPackedNode, 0);
    corrupted.assign(slots.begin(),slots.end());
    corrupted[3].meta[2] = 0;
    corrupted[3].meta[3] = 0;
    rejected(corrupted, Hlsl::Status::UnreachableSlot, 1);
    corrupted.resize(Graph::MaxProgramNodes+1);
    rejected(corrupted, Hlsl::Status::ProgramLimit, Graph::NoNode);

    std::vector<Graph::Node> limit{Make(0, Sphere, {0,0,0,1}, {}, 1)};
    for (auto i=1u; i<=Graph::MaxProgramNodes; ++i)
        limit.push_back(Binary(i,Union,i-1,0));
    Graph::Program max;
    Check(Graph::Compile(limit,Graph::MaxProgramNodes-1,max).Succeeded() &&
          max.Nodes().size() == Graph::MaxProgramNodes && Hlsl::Generate(max,otherText).Succeeded() &&
          otherText.find("return fieldValue31;") != std::string::npos,
          "Full-cap node chain was not generated");
    auto sourceLimit = limit;
    for (auto i=static_cast<std::uint32_t>(sourceLimit.size()); i<Graph::MaxSourceNodes; ++i)
        sourceLimit.push_back(Make(i, Sphere, {0,0,0,1}, {}, 1));
    Check(Graph::Compile(sourceLimit,Graph::MaxProgramNodes-1,max).Succeeded() && max.Nodes().size() == 32,
          "Dormant source limit changed executable cap");
    const auto maxText = otherText;
    Check(Graph::Compile(limit,Graph::MaxProgramNodes,max).status == Graph::CompileStatus::ProgramLimit &&
          Hlsl::Generate(max,otherText).Succeeded() && maxText == otherText,
          "Oversize selected output replaced prior valid output");
    std::ofstream("graph_9.hlsli") << otherText;
}

int main()
{
    try
    {
        ValidateTextGeneration();
        using enum Graph::Op;
        const float nextOne = std::bit_cast<float>(0x3f800001u);
        const std::vector<Graph::Node> graph{
            Make(0, Sphere, {0,0,0,nextOne}, {}, 0xffffffffu),
            Make(1, Box, {2,-1,1}, {.75,.5,.25}, 10),
            Make(2, RoundedBox, {.8,.25,-.5,.4}, {.9,.3,.5}, 11),
            Make(3, Capsule, {1,-1,-1,.5}, {1,2,0}, 12),
            Make(4, Plane, {-1,0,.25}, {.5,1,.25}, 13),
            Make(5, Gyroid, {.25,0,.25,.75}, {.125}, 14),
            Binary(6, Union, 0, 1),
            Binary(7, Difference, 6, 2),
            Binary(8, Union, 7, 5),                 // implicit propagation
        };
        const float inf = std::numeric_limits<float>::infinity();
        const std::array<std::array<float,3>,9> points{{
            {0,0,0}, {.25,.5,.75}, {1.27f,-.3f,-.14f}, {1.5f,2.25f,0},
            {-3,-2,1}, {2,-1,1}, {3,-1,1}, {1,0,0}, {0,inf,0}
        }};
        for (auto id=0u; id<=9; ++id)
        {
            Graph::Program program;
            if (id<graph.size())
            {
                Check(Graph::Compile(graph,id,program).Succeeded(), "Compile oracle preset");
                std::string hlsl;
                Check(Hlsl::Generate(program,hlsl).Succeeded(), "Generate oracle preset");
                std::ofstream output("graph_"+std::to_string(id)+".hlsli");
                Check(bool(output << hlsl), "Write shader fixture");
            }
            else
            {
                std::vector<Graph::Node> max{Make(0,Sphere,{0,0,0,1},{},1)};
                for (auto i=1u; i<Graph::MaxProgramNodes; ++i)
                    max.push_back(Binary(i, Union, i-1,0));
                Check(Graph::Compile(max,Graph::MaxProgramNodes-1,program).Succeeded(), "Compile max oracle");
            }
            for (unsigned i=0; i<points.size(); ++i)
            {
                const auto p = points[i];
                const auto value = Graph::Evaluate(program,{p[0],p[1],p[2]});
                const bool valid = value.IsValid();
                std::printf("%u %u %08x %08x %08x %.17g %u %u %u\n", id, i,
                    std::bit_cast<std::uint32_t>(p[0]), std::bit_cast<std::uint32_t>(p[1]),
                    std::bit_cast<std::uint32_t>(p[2]), valid ? value.value : 0.0, valid ? value.material : 0u,
                    valid ? static_cast<std::uint32_t>(value.kind) : 0xffffffffu,
                    valid ? static_cast<std::uint32_t>(value.quality) : 0u);
            }
        }
    }
    catch (const std::exception& error)
    {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
