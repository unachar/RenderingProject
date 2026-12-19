#ifdef NDEBUG
#error This standalone test requires assertions to be enabled.
#endif

#include "rendering/field/fieldgraph.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <span>
#include <string>
#include <string_view>

namespace
{
    using namespace UnifiedField;
    using namespace UnifiedField::FieldGraph;

    Node Leaf(NodeId id, Op op, std::uint32_t material = 0,
              std::array<double, 4> a = {}, std::array<double, 4> b = {})
    {
        return {id, op, FieldKind::SignedSurface, material, NoNode, NoNode, a, b};
    }

    Node Pair(NodeId id, Op op, NodeId a, NodeId b)
    {
        return {id, op, FieldKind::SignedSurface, 0, a, b, {}, {}};
    }

    void Agree(Sample actual, double value, std::uint32_t material, DistanceQuality quality)
    {
        assert(actual.IsValid() && actual.kind == FieldKind::SignedSurface);
        assert(std::abs(actual.value - value) <= 1e-12 && actual.material == material && actual.quality == quality);
    }

    void Agree(Sample actual, Sample expected)
    {
        assert(expected.IsValid());
        Agree(actual, expected.value, expected.material, expected.quality);
    }

    bool SameProgram(const Program& a, const Program& b)
    {
        const auto x = std::as_bytes(a.Nodes()), y = std::as_bytes(b.Nodes());
        return x.size() == y.size() && (x.empty() || std::memcmp(x.data(), y.data(), x.size()) == 0);
    }

    void CheckHlslContract(const char* path)
    {
        std::ifstream shaderFile(path, std::ios::binary);
        assert(shaderFile);
        std::string s{std::istreambuf_iterator<char>(shaderFile), {}};
        assert(s.find("#include \"UnifiedFieldOps.hlsli\"") != std::string::npos);
        const auto opsPath = std::filesystem::path(path).parent_path() / "UnifiedFieldOps.hlsli";
        std::ifstream opsFile(opsPath, std::ios::binary);
        assert(opsFile);
        s.append(std::istreambuf_iterator<char>(opsFile), std::istreambuf_iterator<char>());
        std::erase_if(s, [](char ch) { return ch == ' ' || ch == '\n' || ch == '\r' || ch == '\t'; });
        constexpr std::array<std::pair<std::string_view, Op>, 8> ops{{
            {"Sphere", Op::Sphere}, {"Box", Op::Box}, {"RoundedBox", Op::RoundedBox}, {"Capsule", Op::Capsule},
            {"Plane", Op::Plane}, {"Gyroid", Op::Gyroid}, {"Union", Op::Union}, {"Difference", Op::Difference}
        }};
        for (const auto& [name, id] : ops)
            assert(s.find("staticconstuintUnifiedField" + std::string(name) +
                          "Op=" + std::to_string(static_cast<unsigned>(id)) + "u;") != std::string::npos);
        assert(s.find("staticconstuintUnifiedFieldMaxNodes=" + std::to_string(MaxProgramNodes) + "u;") !=
               std::string::npos);
        assert(s.find("structUnifiedFieldNode{float4a;float4b;uint4meta;};") != std::string::npos);
        assert(s.find("stride!=" + std::to_string(sizeof(PackedNode)) + "u") != std::string::npos);
        for (const auto expected : {
            "constuintmaterial=node.meta.y;",
            "UnifiedFieldSphere(p,node.a.xyz,node.a.w,material)",
            "UnifiedFieldRoundedBox(p,node.a.xyz,node.b.xyz,0.0f,material)",
            "UnifiedFieldRoundedBox(p,node.a.xyz,node.b.xyz,node.a.w,material)",
            "UnifiedFieldCapsule(p,node.a.xyz,node.b.xyz,node.a.w,material)",
            "UnifiedFieldPlane(p,node.a.xyz,node.b.xyz,material)",
            "UnifiedFieldGyroid(p,node.a.xyz,node.a.w,node.b.x,material)",
            "UnifiedFieldCombine(values[node.meta.z],values[node.meta.w],node.meta.x==UnifiedFieldDifferenceOp)",
            "returnvalues[nodeCount-1u];"
        })
            assert(s.find(expected) != std::string::npos);
    }

    void CheckLeaves()
    {
        const auto exact = DistanceQuality::Exact;
        const auto none = DistanceQuality::None;
        struct Case
        {
            Node leaf;
            Vec3 point;
            double expected;
            DistanceQuality quality;
        };
        const std::array<Case, 7> cases{{
            {Leaf(27, Op::Sphere, 18, {1.5, 0, 0, .75}), {2, 0, 0}, -.25, exact},
            {Leaf(88, Op::Box, 57, {-.5, 0, 0, 0}, {1, .5, 2, 0}), {0, .25, 0}, -.25, exact},
            {Leaf(1, Op::RoundedBox, 0xfedcba98u, {1, 0, 0, .25}, {1, 1, 1, 0}), {2.5, 0, 0}, .25, exact},
            {Leaf(128, Op::Capsule, 333, {0, -1, 0, .5}, {0, 1, 0, 0}), {1, .5, 0}, .5, exact},
            {Leaf(0, Op::Capsule, 13, {1, .5, 0, .25}, {1, .5, 0, 0}), {1, .5, 0}, -.25, exact},
            {Leaf(59, Op::Plane, 998, {0, 1, 0, 0}, {0, 7, 0, 0}), {0, -.25, 0}, -1.25, exact},
            {Leaf(4, Op::Gyroid, 46, {0, 0, 0, 1}, {.25, 0, 0, 0}),
             {.5, 0, 0}, std::sin(.5) - .25, none}
        }};
        Program compiled;
        assert(!Evaluate(compiled, {}).IsValid());
        for (const auto& expected : cases)
        {
            assert(Compile(std::span(&expected.leaf, 1), expected.leaf.id, compiled).Succeeded());
            assert(compiled.Nodes().size() == 1);
            const auto& node = compiled.Nodes()[0];
            assert(node.meta[0] == static_cast<std::uint32_t>(expected.leaf.op) &&
                   node.meta[1] == expected.leaf.material && node.meta[2] == 0 && node.meta[3] == 0);
            Agree(Evaluate(compiled, expected.point), expected.expected, expected.leaf.material, expected.quality);
        }

        const auto integerLeaf = Leaf(0xabcd, Op::Sphere, 0x89abcdefu, {1.0, -2.0, 0.5, 2.0});
        assert(Compile(std::span(&integerLeaf, 1), integerLeaf.id, compiled).Succeeded());
        constexpr std::array<unsigned char, 48> expectedBytes{
            0, 0, 0x80, 0x3f, 0, 0, 0, 0xc0, 0, 0, 0, 0x3f, 0, 0, 0, 0x40,
            0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
            0, 0, 0, 0, 0xef, 0xcd, 0xab, 0x89, 0, 0, 0, 0, 0, 0, 0, 0
        };
        const auto bytes = std::as_bytes(compiled.Nodes());
        assert(bytes.size() == expectedBytes.size() &&
               std::memcmp(bytes.data(), expectedBytes.data(), expectedBytes.size()) == 0);

        const auto fractional = Leaf(47, Op::Sphere, 99, {0.1, -0.0, 0.0, 0.3});
        assert(Compile(std::span(&fractional, 1), fractional.id, compiled).Succeeded());
        const auto& packed = compiled.Nodes()[0];
        assert(packed.a[0] == 0.1f && packed.a[3] == 0.3f && !std::signbit(packed.a[1]));
        Agree(Evaluate(compiled, {}), Sphere({}, {double(0.1f), 0, 0}, double(0.3f), 99));
        assert(!Evaluate(compiled, {(std::numeric_limits<double>::quiet_NaN)(), 0, 0}).IsValid());
    }

    void CheckDag()
    {
        const auto a = Leaf(100, Op::Sphere, 17, {0, 0, 0, 2});
        const auto b = Leaf(5, Op::Sphere, 24, {0, 0, 0, .75});
        const auto n = Leaf(61, Op::Gyroid, 8, {0, 0, 0, 1}, {.30, 0, 0, 0});
        const auto cut = Pair(20, Op::Difference, a.id, b.id);
        const auto layer = Pair(0, Op::Union, cut.id, a.id);
        const auto output = Pair(777, Op::Difference, layer.id, n.id);
        // The orphan is a malformed draft, intentionally excluded from the chosen output.
        const auto orphan = Pair(42, Op::Union, 42, NoNode);
        const std::array nodes{output, orphan, b, n, a, layer, cut};
        auto reversed = nodes;
        std::reverse(reversed.begin(), reversed.end());
        Program compiled, reordered;
        assert(Compile(nodes, output.id, compiled).Succeeded());
        assert(Compile(reversed, output.id, reordered).Succeeded() && SameProgram(compiled, reordered));
        const auto seq = compiled.Nodes();
        assert(seq.size() == 6 && seq[0].meta[1] == 17 && seq[1].meta[1] == 24 && seq[4].meta[1] == 8);
        assert((seq[2].meta == std::array<std::uint32_t, 4>{7, 0, 0, 1}));
        assert((seq[3].meta == std::array<std::uint32_t, 4>{6, 0, 2, 0})); // DAG reuses A.
        assert((seq[5].meta == std::array<std::uint32_t, 4>{7, 0, 3, 4})); // selected output is last.
        for (int z = -8; z <= 8; ++z)
        for (int y = -6; y <= 6; ++y)
        for (int x = -8; x <= 8; ++x)
        {
            const Vec3 p{x * .25, y * .25, z * .25};
            const auto body = Sphere(p, {}, 2, 17);
            const auto hole = Sphere(p, {}, .75, 24);
            const auto texture = Shapes::Gyroid(p, {}, 1, double(.30f), 8);
            Agree(Evaluate(compiled, p), Difference(Union(Difference(body, hole), body), texture));
        }

        assert(Compile(nodes, cut.id, compiled).Succeeded());
        assert(compiled.Nodes().size() == 3);
        Agree(Evaluate(compiled, {}), .75, 24, DistanceQuality::Conservative); // exposed cut uses B.
        Agree(Evaluate(compiled, {1.375, 0, 0}), -.625, 17, DistanceQuality::Conservative); // exact tie uses A.
        assert(Compile(nodes, a.id, compiled).Succeeded() && compiled.Nodes().size() == 1);
    }

    void CheckFailureAndBudgets()
    {
        const auto leaf = Leaf(11, Op::Sphere, 1, {0, 0, 0, 1});
        Program program;
        assert(Compile(std::span(&leaf, 1), leaf.id, program).Succeeded());
        const auto before = program;
        unsigned rejected = 0;
        const auto fails = [&](std::span<const Node> nodes, NodeId output, CompileStatus expected) {
            const auto result = Compile(nodes, output, program);
            assert(result.status == expected && SameProgram(program, before));
            ++rejected;
            return result;
        };
        const auto failsLeaf = [&](const Node& bad, CompileStatus expected) {
            return fails(std::span(&bad, 1), bad.id, expected);
        };
        const auto badId = Leaf(NoNode, Op::Sphere);
        fails(std::array{leaf, badId}, leaf.id, CompileStatus::InvalidId);
        fails(std::array{leaf, leaf}, leaf.id, CompileStatus::DuplicateId);
        fails(std::span(&leaf, 1), NoNode, CompileStatus::MissingOutput);
        fails(std::span(&leaf, 1), 999, CompileStatus::MissingOutput);

        auto result = fails(std::array{leaf, Pair(0, Op::Union, leaf.id, 99)}, 0, CompileStatus::MissingInput);
        assert(result.node == 0 && result.input == 99);
        result = fails(std::array{leaf, Pair(0, Op::Difference, leaf.id, NoNode)}, 0, CompileStatus::MissingInput);
        assert(result.node == 0 && result.input == NoNode);
        result = fails(std::array{leaf, Pair(44, Op::Union, 44, leaf.id)}, 44, CompileStatus::Cycle);
        assert(result.node == 44 && result.input == 44);
        result = fails(std::array{leaf, Pair(44, Op::Difference, 80, leaf.id), Pair(80, Op::Union, 44, leaf.id)},
                       44, CompileStatus::Cycle);
        assert(result.node == 80 && result.input == 44);

        auto bad = leaf;
        bad.first = leaf.id;
        failsLeaf(bad, CompileStatus::UnexpectedInput);
        bad = leaf;
        bad.kind = FieldKind::Density;
        failsLeaf(bad, CompileStatus::TypeMismatch);
        bad = Pair(0, Op::Union, leaf.id, leaf.id);
        bad.material = 99;
        fails(std::array{leaf, bad}, 0, CompileStatus::InvalidParameter);
        bad = Pair(0, Op::Difference, leaf.id, leaf.id);
        bad.kind = FieldKind::Scalar;
        fails(std::array{leaf, bad}, 0, CompileStatus::TypeMismatch);
        failsLeaf(Leaf(0, static_cast<Op>(255)), CompileStatus::UnknownOp);
        failsLeaf(Leaf(0, Op::Sphere, 0, {0, 0, 0, 1}, {0, 0, 0, 2}), CompileStatus::InvalidParameter);
        failsLeaf(Leaf(0, Op::Sphere, 0, {0, 0, 0, 0}), CompileStatus::InvalidParameter);
        constexpr auto floatMax = (std::numeric_limits<float>::max)();
        constexpr auto floatMin = (std::numeric_limits<float>::min)();
        constexpr auto denorm = std::numeric_limits<float>::denorm_min();
        constexpr auto nan = (std::numeric_limits<double>::quiet_NaN)();
        constexpr auto inf = std::numeric_limits<double>::infinity();
        for (const double invalid : {-1., static_cast<double>(denorm), 1e-300, double(floatMax) * 2, nan, inf})
            failsLeaf(Leaf(0, Op::Sphere, 0, {0, 0, 0, invalid}), CompileStatus::InvalidParameter);
        failsLeaf(Leaf(0, Op::Sphere, 0, {inf, 0, 0, 1}), CompileStatus::InvalidParameter);
        failsLeaf(Leaf(0, Op::Box, 0, {}, {1, 0, 1, 0}), CompileStatus::InvalidParameter);
        failsLeaf(Leaf(0, Op::RoundedBox, 0, {0, 0, 0, -1}, {1, 1, 1, 0}), CompileStatus::InvalidParameter);
        failsLeaf(Leaf(0, Op::Gyroid, 0, {0, 0, 0, 0}, {1, 0, 0, 0}), CompileStatus::InvalidParameter);
        failsLeaf(Leaf(0, Op::Plane), CompileStatus::InvalidParameter);
        failsLeaf(Leaf(0, Op::Plane, 0, {}, {denorm, 0, 0, 0}), CompileStatus::InvalidParameter);
        failsLeaf(Leaf(0, Op::Capsule, 0, {16777216, 0, 0, 1}, {16777217, 0, 0, 0}), CompileStatus::InvalidParameter);
        failsLeaf(Leaf(0, Op::Capsule, 0, {-floatMax, 0, 0, 1}, {floatMax, 0, 0, 0}), CompileStatus::InvalidParameter);
        failsLeaf(Leaf(0, Op::Capsule, 0, {floatMin, 0, 0, 1}, {double(floatMin) + denorm, 0, 0, 0}),
                  CompileStatus::InvalidParameter);

        std::array<Node, MaxSourceNodes + 1> source;
        source[0] = leaf;
        for (unsigned i = 1; i <= MaxSourceNodes; ++i)
            source[i] = Pair(100 + i, Op::Union, 100 + i - 1, leaf.id);
        source[1].first = leaf.id;
        fails(source, leaf.id, CompileStatus::SourceLimit);
        const auto bounded = std::span(source).first(MaxSourceNodes);
        Program small;
        assert(Compile(bounded, leaf.id, small).Succeeded() && small.Nodes().size() == 1);
        assert(Compile(bounded, source[MaxProgramNodes - 1].id, small).Succeeded() &&
               small.Nodes().size() == MaxProgramNodes);
        Agree(Evaluate(small, {}), -1, 1, DistanceQuality::Conservative);
        fails(bounded, source[MaxProgramNodes].id, CompileStatus::ProgramLimit);
        std::printf("Field graph: %u invalid graphs rejected transactionally; source and executable caps exercised\n",
                    rejected);
    }
}

int main(int argc, char** argv)
{
    assert(argc <= 2);
    CheckHlslContract(argc == 2 ? argv[1] : "shader/hlsl/UnifiedFieldEvaluation.hlsli");
    CheckLeaves();
    CheckDag();
    CheckFailureAndBudgets();
    std::puts("Field graph: HLSL opcode/lane/stride contract, exact packed bytes, deterministic DAG and 3,757 CPU field samples");
}
