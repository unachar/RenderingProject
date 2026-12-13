// Run from the repository root. Link materialgraph, materialgraphcompiler,
// materialgraphevaluator, materialasset, proceduralstudio and JsonCpp.
#include "../source/assets/materialgraphcompiler.h"
#include "../source/assets/materialgraphevaluator.h"
#include <algorithm>
#include <cmath>
#include <iostream>
#include <stdexcept>

namespace
{
    using Kind = MaterialNodeKind;
    using Pin = MaterialOutputPin;

    void Check(bool valid, const std::string& what)
    {
        if (!valid)
            throw std::runtime_error(what);
    }

    struct Fixture
    {
        MaterialGraph graph;
        uint64_t output = graph.AddNode(Kind::Output, 0, 0);
        std::string error;

        uint64_t Add(const std::string& name)
        {
            const auto path = std::filesystem::path("asset/MaterialFunctions/Surface") / (name + ".mfunc");
            const auto function = graph.ImportFunctionFile(path, error);
            Check(function != 0, path.string() + ": " + error);
            const auto id = graph.AddFunctionCall(function, -350, 0);
            Check(id != 0, "Cannot place " + name);
            return id;
        }

        uint64_t Port(uint64_t call, const std::string& name, bool input)
        {
            const auto* node = graph.FindNode(call);
            const auto& ports = input ? node->FunctionInputs : node->FunctionOutputs;
            for (size_t i = 0; i < ports.size(); ++i)
                if (ports[i].Name == name)
                    return input ? node->InputPins.at(i) : i == 0 ? node->OutputPin : node->SplitPins.at(i - 1);
            throw std::runtime_error("Missing port: " + name);
        }

        void Set(uint64_t call, const std::string& name, std::initializer_list<float> value)
        {
            constexpr Kind types[] = {Kind::Constant, Kind::Constant2Vector, Kind::Constant3Vector, Kind::Constant4Vector};
            const auto id = graph.AddNode(types[value.size() - 1], -650, 0);
            auto* node = graph.FindNode(id);
            std::copy(value.begin(), value.end(), node->Value.begin());
            Check(graph.Connect(node->OutputPin, Port(call, name, true), error), error);
        }

        void Bind(uint64_t call, const std::string& name, Pin pin)
        {
            Check(graph.Connect(Port(call, name, false), graph.FindNode(output)->InputPins.at(size_t(pin)), error), error);
        }

        void Compile()
        {
            MaterialGraph loaded;
            Check(MaterialGraph::Deserialize(graph.Serialize(), loaded, error), error);
            graph = std::move(loaded);
            Check(graph.Validate(error), error);
            for (const auto& program : {MaterialGraphCompiler::Generate(graph),
                                        MaterialGraphCompiler::GenerateGpu(graph, {}),
                                        MaterialGraphCompiler::GenerateRuntime(graph)})
                Check(program.Success && !program.Hlsl.empty(), "HLSL: " + program.Error);
            auto vm = MaterialGraphVm::Compile(graph, {});
            Check(vm.Success && vm.Instructions > 0, "VM: " + vm.Error);
            for (size_t i = 0; i < 8; ++i)
                if (graph.InputLink(graph.FindNode(output)->InputPins.at(i)))
                    Check(vm.Texels.at(1 + i / 4)[i % 4] >= 0, "Missing VM output " + std::to_string(i));
        }

        void Expect(Pin pin, std::initializer_list<float> expected)
        {
            MaterialGraphEval::Topology topology;
            MaterialGraphEval::BuildTopology(graph, topology);
            Check(topology.ExpandedGraph != nullptr, "Function expansion failed");
            MaterialGraphEval::Evaluator evaluate(graph, topology, {});
            evaluate.Reset({});
            const auto actual = evaluate.Input(*topology.ExpandedGraph->FindNode(output), size_t(pin));
            Check(actual.N == int(expected.size()), "Wrong component count on output " + std::to_string(size_t(pin)));
            size_t i = 0;
            for (const float value : expected)
            {
                Check(std::abs(actual.V[i] - value) < 1e-5f,
                      "Output " + std::to_string(size_t(pin)) + ": expected " + std::to_string(value) +
                      ", got " + std::to_string(actual.V[i]));
                ++i;
            }
        }
    };

    void TestDefaults()
    {
        Fixture f;
        const auto wet = f.Add("Wet Surface");
        const auto blend = f.Add("Blend Surface Layers");
        const auto vector = f.graph.AddNode(Kind::Constant3Vector, 0, 0);
        Check(!f.graph.CanConnect(f.graph.FindNode(vector)->OutputPin, f.Port(blend, "Mask", true), f.error),
              "A vector must not be accepted on the scalar mask port");
        f.Set(wet, "Water", {1});
        f.Bind(wet, "Base Color", Pin::BaseColor);
        f.Bind(blend, "Normal", Pin::Normal);
        f.Compile();
        f.Expect(Pin::BaseColor, {0.65f, 0.7f, 0.75f, 1});
        f.Expect(Pin::Normal, {0, 0, 1});
    }

    void TestBlend(float mask, bool opposite = false)
    {
        Fixture f;
        const auto call = f.Add("Blend Surface Layers");
        f.Set(call, "A Base Color", {0, 1, 0, 1});
        f.Set(call, "B Base Color", {1, 0, 0, 0.5f});
        f.Set(call, "B Metallic", {1});
        f.Set(call, "B Roughness", {0});
        f.Set(call, "A Normal", {1, 0, 0});
        f.Set(call, "B Normal", {opposite ? -1.f : 0.f, opposite ? 0.f : 1.f, 0});
        f.Set(call, "B Emissive", {4, 2, 1});
        f.Set(call, "B AO", {0});
        f.Set(call, "Mask", {mask});
        f.Bind(call, "Base Color", Pin::BaseColor);
        f.Bind(call, "Metallic", Pin::Metallic);
        f.Bind(call, "Roughness", Pin::Roughness);
        f.Bind(call, "Normal", Pin::Normal);
        f.Bind(call, "Emissive", Pin::Emissive);
        f.Bind(call, "AO", Pin::AO);
        f.Compile();
        const float b = std::clamp(mask, 0.f, 1.f), a = 1 - b;
        f.Expect(Pin::BaseColor, {b, a, 0, 1 - 0.5f * b});
        f.Expect(Pin::Metallic, {b});
        f.Expect(Pin::Roughness, {0.5f * a});
        f.Expect(Pin::AO, {a});
        f.Expect(Pin::Emissive, {4 * b, 2 * b, b});
        const auto length = std::hypot(a, b);
        if (opposite)
            f.Expect(Pin::Normal, {0, 0, 1});
        else
            f.Expect(Pin::Normal, {a / length, b / length, 0});
    }

    void TestWet(float water, float roughness)
    {
        Fixture f;
        const auto matter = f.Add("Break Matter");
        const auto wet = f.Add("Wet Surface");
        f.Set(matter, "Fallback", {300, 0.25f, 0.8f, water});
        f.Set(wet, "Base Color", {1, 0.5f, 0.25f, 0.3f});
        f.Set(wet, "Roughness", {roughness});
        f.Set(wet, "Wet Tint", {0.5f, 0.75f, 1});
        f.Set(wet, "Wet Roughness", {0.1f});
        Check(f.graph.Connect(f.Port(matter, "Water", false), f.Port(wet, "Water", true), f.error), f.error);
        f.Bind(matter, "Temperature K", Pin::NormalIntensity);
        f.Bind(matter, "Iron Oxide", Pin::Metallic);
        f.Bind(matter, "Liquid", Pin::AO);
        f.Bind(wet, "Base Color", Pin::BaseColor);
        f.Bind(wet, "Roughness", Pin::Roughness);
        f.Compile();
        const float t = std::clamp(water, 0.f, 1.f);
        f.Expect(Pin::NormalIntensity, {300});
        f.Expect(Pin::Metallic, {0.25f});
        f.Expect(Pin::AO, {0.8f});
        f.Expect(Pin::BaseColor, {1 - 0.5f * t, 0.5f - 0.125f * t, 0.25f, 0.3f});
        f.Expect(Pin::Roughness, {std::lerp(roughness, std::min(roughness, 0.1f), t)});
    }
}

int main()
{
    try
    {
        TestDefaults();
        for (const float mask : {-0.25f, 0.f, 0.5f, 1.f, 1.25f})
        {
            TestBlend(mask);
            TestWet(mask, 0.7f);
        }
        TestBlend(0.5f, true);
        TestWet(1, 0.03f);
        std::cout << "Surface material functions: 13 CPU / HLSL / VM cases passed\n";
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
