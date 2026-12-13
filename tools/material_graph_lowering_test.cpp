// C++20: link materialgraph, materialgraphcompiler, materialgraphevaluator,
// materialasset, proceduralstudio and JsonCpp (as for material_layer_test).
#include "../source/assets/materialgraphcompiler.h"
#include "../source/assets/materialgraphevaluator.h"
#include <algorithm>
#include <array>
#include <initializer_list>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace
{
    using Kind = MaterialNodeKind;
    using Pin = MaterialOutputPin;
    namespace Eval = MaterialGraphEval;
    namespace Vm = MaterialGraphVm;

    void Check(bool ok, const std::string& what)
    {
        if (!ok)
            throw std::runtime_error(what);
    }

    struct Fixture
    {
        MaterialGraph graph;
        uint64_t output = Add(Kind::Output);
        std::string error;

        uint64_t Add(Kind kind) { return graph.AddNode(kind, 0, 0); }

        void Link(uint64_t from, uint64_t to, size_t input = 0)
        {
            Check(graph.Connect(graph.FindNode(from)->OutputPin, graph.FindNode(to)->InputPins.at(input), error), error);
        }

        void Expect(uint64_t target, std::initializer_list<float> expected, bool timed = false)
        {
            const auto serialized = graph.Serialize();
            MaterialGraph saved;
            Check(MaterialGraph::Deserialize(serialized, saved, error), error);
            Check(saved.NeedsExpansion(), "Editor-only node was not scheduled for lowering");
            MaterialGraph lowered;
            Check(saved.Expand(lowered, error) && lowered.Validate(error), error);
            Check(!lowered.NeedsExpansion(), "Re-expanding a lowered graph would recurse");

            Eval::Topology topology;
            Eval::BuildTopology(saved, topology);
            Eval::Evaluator evaluate(saved, topology, {});
            Eval::Context context;
            context.Time = 2;
            context.UV[0] = .25f;
            context.UV[1] = .75f;
            context.Position[0] = -.5f;
            evaluate.Reset(context);
            const auto index = topology.Index.at(target);
            const auto value = evaluate.Node(index);
            Check(value.N == static_cast<int>(expected.size()) &&
                  std::equal(expected.begin(), expected.end(), value.V), "Wrong CPU value or dimensions");
            Check(bool(topology.TimeDependent.at(index)) == timed, "Stale CPU dependency");

            Vm::Options preview;
            preview.TargetNode = target;
            const auto vm = Vm::Compile(saved, {}, preview);
            const auto reference = Vm::Compile(lowered, {}, preview);
            Check(vm.Success && reference.Success, vm.Error + reference.Error);
            Check(vm.TargetDims == value.N && vm.UsesTime == timed && vm.Texels == reference.Texels &&
                  vm.InstructionDims == reference.InstructionDims, "Wrong VM preview");
            const auto shader = MaterialGraphCompiler::Generate(saved, target);
            Check(shader.Success, shader.Error);
            Check(shader.TargetDimensions == value.N && shader.Animated == timed &&
                  shader.Hlsl == MaterialGraphCompiler::Generate(lowered, target).Hlsl, "Wrong HLSL preview");
            Check(saved.Serialize() == serialized, "Evaluation modified the saved graph");
        }
    };
}

int main()
{
    {
        Fixture f;
        auto source = f.Add(Kind::Constant3Vector);
        f.graph.FindNode(source)->Value = {.125f, .5f, .875f, 0};
        auto id = f.Add(Kind::Swizzle);
        f.graph.FindNode(id)->Value = {2, 0, 2, -1};
        f.Link(source, id);
        f.Link(id, f.output, size_t(Pin::BaseColor));
        f.Expect(id, {.875f, .125f, .875f});
        const auto vm = Vm::Compile(f.graph, {});
        const auto shader = MaterialGraphCompiler::Generate(f.graph);
        Check(vm.Success && shader.Success, vm.Error + shader.Error);
    }
    {
        Fixture f;
        auto source = f.Add(Kind::Constant3Vector);
        f.graph.FindNode(source)->Value = {.125f, .5f, .875f, 0};
        auto id = f.Add(Kind::Swizzle);
        f.Link(source, id);
        Check(f.graph.SplitOutput(id, f.error), f.error);
        const auto split = f.graph.FindNode(id)->SplitPins.at(1);
        const auto metallic = f.graph.FindNode(f.output)->InputPins.at(size_t(Pin::Metallic));
        Check(f.graph.Connect(split, metallic, f.error), f.error);
        f.graph.FindNode(id)->Value = {2, -1, -1, -1}; // Shorten an already split Swizzle.
        f.Expect(id, {.875f});
        Check(Vm::Compile(f.graph, {}).Success && MaterialGraphCompiler::Generate(f.graph).Success,
              "Lost split links after changing the number of channels");
    }
    {
        Fixture f;
        auto id = f.Add(Kind::Multiply);
        auto factor = f.Add(Kind::Constant);
        f.graph.FindNode(factor)->Value[0] = 7;
        f.Link(f.Add(Kind::Time), id);
        f.Link(factor, id, 1);
        f.Link(id, f.output, size_t(Pin::Metallic));
        Check(f.graph.SetBypassed(id, true), "Bypass rejected");
        f.Expect(id, {2}, true);
        const auto vm = Vm::Compile(f.graph, {});
        Check(vm.Success && vm.Instructions == 1 && vm.UsesTime, "Bypass still executes the multiply");
        Check(f.graph.SetBypassed(id, false) && !f.graph.NeedsExpansion(), "Bypass did not turn off");
        Check(Vm::Compile(f.graph, {}).Instructions == 3, "Original links were not restored");
    }
    {
        Fixture f;
        auto id = f.Add(Kind::Multiply);
        f.Link(f.Add(Kind::Time), id, 1);
        Check(f.graph.SetBypassed(id, true), "Bypass rejected");
        f.Expect(id, {1}); // Multiply's first pin defaults to 1; the second no longer contributes time.
        f.graph.FindNode(id)->PinValues = {.625f};
        f.Expect(id, {.625f});
    }
    {
        Fixture f;
        auto id = f.Add(Kind::Swizzle);
        f.graph.FindNode(id)->PinValues = {.25f};
        f.Expect(id, {.25f, .25f, .25f});
        Check(f.graph.SetBypassed(id, true), "Swizzle bypass rejected");
        f.Expect(id, {.25f});
    }
    {
        Fixture f;
        auto uv = f.Add(Kind::Panner);
        auto time = f.Add(Kind::SinePulse);
        auto pos = f.Add(Kind::SolidCoordinate);
        for (auto id : {uv, time, pos})
            Check(f.graph.SetBypassed(id, true), "Default input bypass rejected");
        f.Expect(uv, {.25f, .75f});
        f.Expect(time, {2}, true);
        f.Expect(pos, {-.5f, 0, 0});
        Vm::Options preview;
        preview.TargetNode = pos;
        Check(Vm::Compile(f.graph, {}, preview).NeedsLocalPos, "Lost local solid coordinates");
        f.graph.Settings.SolidSpace = 1;
        Check(!Vm::Compile(f.graph, {}, preview).NeedsLocalPos, "Lost world solid coordinates");
    }
    {
        Fixture f;
        auto call = f.graph.AddFunctionCall(f.graph.CreateFunction("Pass"), 0, 0);
        auto decl = f.Add(Kind::NamedRerouteDeclaration);
        auto usage = f.graph.AddNamedRerouteUsage(decl, 0, 0);
        auto id = f.Add(Kind::Swizzle);
        f.graph.FindNode(id)->Value = {0, -1, -1, -1};
        f.Link(f.Add(Kind::Time), call);
        f.Link(call, decl);
        f.Link(usage, id);
        f.Link(id, f.output, size_t(Pin::Roughness));
        f.Expect(id, {2}, true);
    }
    {
        Fixture f;
        for (auto id : {f.output, f.Add(Kind::Constant), f.Add(Kind::Reroute), f.Add(Kind::BreakVector)})
        {
            Check(!f.graph.SetBypassed(id, true), "Accepted an invalid bypass");
            f.graph.FindNode(id)->Bypassed = true; // A stale flag in an imported document.
        }
        Check(!f.graph.NeedsExpansion() && !f.graph.UsesCustomHlsl(), "Invalid bypass triggered expansion");
        auto uv = f.Add(Kind::UV);
        f.graph.FindNode(uv)->InputPins.push_back(999); // Malformed before validation.
        f.graph.FindNode(uv)->Bypassed = true;
        Check(!f.graph.NeedsExpansion() && !f.graph.Validate(f.error), "Invalid pin shape considered bypassable");
    }
    {
        Fixture f;
        const auto ramp = f.Add(Kind::ThreeColorRamp);
        f.Link(ramp, f.output, size_t(Pin::Emissive));
        Check(MaterialGraph::IsPinValueEditable(Kind::ThreeColorRamp, 0) &&
              !MaterialGraph::IsPinVectorEditable(Kind::ThreeColorRamp, 0) &&
              !MaterialGraph::IsPinVectorEditable(Kind::ThreeColorRamp, 4), "Unexpected ramp color pin");
        const std::array<float, 4> colors[] = {{2, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, .5f, 0}};
        auto& vectors = f.graph.FindNode(ramp)->PinVectors;
        vectors.resize(4);
        vectors[0].fill(std::numeric_limits<float>::quiet_NaN());
        for (size_t i = 1; i <= 3; ++i)
        {
            Check(MaterialGraph::IsPinVectorEditable(Kind::ThreeColorRamp, i), "Missing ramp color picker");
            vectors[i] = colors[i - 1];
        }

        MaterialGraph saved;
        Check(MaterialGraph::Deserialize(f.graph.Serialize(), saved, f.error), f.error);
        for (size_t i = 1; i <= 3; ++i)
        {
            saved.FindNode(ramp)->PinValues = {float(i - 1) * .5f};
            Eval::Topology topology;
            Eval::BuildTopology(saved, topology);
            Eval::Evaluator evaluate(saved, topology, {});
            evaluate.Reset({});
            const auto value = evaluate.Node(topology.Index.at(ramp));
            const auto& color = colors[i - 1];
            Check(value.N == 3 && std::equal(color.begin(), color.begin() + 3, value.V), "Wrong ramp stop");
        }

        // Inline colors must compile like explicit, connected Constant3Vector nodes.
        const auto resolve = [](AssetHandle, MaterialSamplerType) { return -1; };
        const auto vm = Vm::Compile(f.graph, {});
        const auto shader = MaterialGraphCompiler::GenerateGpu(f.graph, resolve);
        for (size_t i = 1; i <= 3; ++i)
        {
            const auto id = f.Add(Kind::Constant3Vector);
            f.graph.FindNode(id)->Value = colors[i - 1];
            f.graph.FindNode(ramp)->PinVectors[i] = {}; // Ignored while connected.
            f.Link(id, ramp, i);
        }
        const auto linked = Vm::Compile(f.graph, {});
        const auto linkedShader = MaterialGraphCompiler::GenerateGpu(f.graph, resolve);
        Check(vm.Success && linked.Success && vm.Texels == linked.Texels && vm.InstructionDims == linked.InstructionDims,
              "Inline ramp colors changed VM code");
        Check(shader.Success && linkedShader.Success && shader.Hlsl == linkedShader.Hlsl,
              "Inline ramp colors changed GPU expressions");
    }
    {
        // Subtracting a negative scalar must not form the HLSL decrement token.
        const auto resolve = [](AssetHandle, MaterialSamplerType) { return -1; };
        const auto checkSource = [&](const Fixture& f, uint64_t id) {
            const std::string assignment = " node_" + std::to_string(id) + " = ";
            for (const auto& shader : {MaterialGraphCompiler::Generate(f.graph),
                                       MaterialGraphCompiler::GenerateGpu(f.graph, resolve),
                                       MaterialGraphCompiler::GenerateRuntime(f.graph)})
            {
                Check(shader.Success, shader.Error);
                const auto pos = shader.Hlsl.find(assignment);
                Check(pos != std::string::npos && shader.Hlsl.find("--", pos) >= shader.Hlsl.find('\n', pos),
                      "Negative literal merged with subtraction");
            }
        };

        Fixture f;
        const auto remap = f.Add(Kind::RemapValueRange);
        f.Link(f.Add(Kind::Time), remap);
        f.Link(remap, f.output, size_t(Pin::Roughness));
        // Field.material.graph.json, node 130: map [0.3, 0.7] to [-0.03, 0.03].
        f.graph.FindNode(remap)->PinValues = {0, .3f, .7f, -.03f, .03f};
        checkSource(f, remap);

        Fixture sub;
        const auto subtract = sub.Add(Kind::Subtract);
        sub.Link(sub.Add(Kind::Time), subtract);
        sub.Link(subtract, sub.output, size_t(Pin::Roughness));
        for (float rhs : {-.25f, -0.0f})
        {
            sub.graph.FindNode(subtract)->PinValues = {0, rhs};
            checkSource(sub, subtract);
        }

        Fixture custom;
        const auto code = custom.Add(Kind::CustomHLSL);
        custom.graph.FindNode(code)->Custom.Code = "int a = 3; return (float)(--a);";
        const auto shader = MaterialGraphCompiler::Generate(custom.graph, code);
        Check(shader.Success && shader.Hlsl.find("(--a)") != std::string::npos, "Custom decrement was rewritten");
    }

    {
        const auto resolve = [](AssetHandle, MaterialSamplerType) { return 1; };
        Check(MaterialGraph::IsPinVectorEditable(Kind::Output, size_t(Pin::DisplacementScroll)) &&
              !MaterialGraph::IsPinVectorEditable(Kind::Output, size_t(Pin::POM)), "Wrong output XY pin");
        struct XYInput
        {
            Kind kind;
            size_t pin;
        };
        for (const auto [kind, pin] : {XYInput{Kind::Panner, 2}, XYInput{Kind::Rotator, 3},
                                       XYInput{Kind::RadialGradient, 1}, XYInput{Kind::RenderFlowUV, 1},
                                       XYInput{Kind::FlowMap, 1}})
        {
            Fixture f;
            const auto id = f.Add(kind);
            auto* node = f.graph.FindNode(id);
            if (kind == Kind::FlowMap)
                node->Texture = 1;
            for (size_t i = 0; i <= node->InputPins.size(); ++i)
                Check(MaterialGraph::IsPinVectorEditable(kind, i) == (i == pin), "Wrong XY input");
            const std::array<float, 4> xy = {-.25f, 1.5f, 0, 0};
            std::array<float, 4> unset;
            unset.fill(std::numeric_limits<float>::quiet_NaN());
            node->PinVectors.resize(pin + 1, unset);
            node->PinVectors[pin] = xy;
            MaterialGraph saved;
            Check(MaterialGraph::Deserialize(f.graph.Serialize(), saved, f.error), f.error);
            Eval::Topology topology;
            Eval::BuildTopology(saved, topology);
            Eval::Evaluator eval(saved, topology, {});
            eval.Reset({});
            const auto value = eval.Input(*saved.FindNode(id), pin);
            Check(value.N == 2 && value.V[0] == xy[0] && value.V[1] == xy[1], "Lost signed XY input");

            // The same values wired as a constant must take precedence over the stored override.
            const auto source = f.Add(Kind::Constant2Vector);
            f.graph.FindNode(source)->Value = xy;
            f.graph.FindNode(id)->PinVectors[pin] = {};
            f.Link(source, id, pin);
            Vm::Options options;
            options.TargetNode = id;
            const auto vm = Vm::Compile(saved, resolve, options);
            const auto linked = Vm::Compile(f.graph, resolve, options);
            const auto shader = MaterialGraphCompiler::GenerateGpu(saved, resolve, id);
            const auto linkedShader = MaterialGraphCompiler::GenerateGpu(f.graph, resolve, id);
            Check(vm.Success && linked.Success && vm.Texels == linked.Texels && vm.InstructionDims == linked.InstructionDims,
                  "Inline XY changed VM code");
            Check(shader.Success && linkedShader.Success && shader.Hlsl == linkedShader.Hlsl,
                  "Inline XY changed GPU expressions");
        }
    }

    std::cout << "PASS: Swizzle, bypass, implicit inputs, mixed graphs, ramp colors, signed literals and inline XY (CPU / VM / HLSL)\n";
}
