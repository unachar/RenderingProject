// Standalone test: build with tools/UnaLanguage/Server/pch.h, source and source/ecs on the include path,
// plus unaapi.cpp, unalexer.cpp, unacompiler.cpp, unablueprint.cpp and unablueprintcodegen.cpp.
#include "pch.h"
#include "scripting/unablueprint.h"
#include "scripting/unacompiler.h"
#include "scripting/unamatter.h"
#include <cstdlib>
#include <iostream>

using namespace Una::Blueprint;

static void Check(bool passed, const std::string& message)
{
    if (!passed)
    {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

static const Pin& GetPin(const std::vector<Pin>& pins, const std::string& name, PinType expected)
{
    for (const auto& pin : pins)
    {
        if (pin.Name == name && pin.Type == expected)
            return pin;
    }
    std::cerr << "Missing or mistyped pin: " << name << '\n';
    std::exit(1);
}

static void TestRuntimePacking()
{
    Science::MatterSample sample{};
    sample.TemperatureK = 398.5;
    sample.MassKg = 4.0;
    sample.PhaseMassKg = {1.0, 2.0, 1.0};
    sample.HeatFlowW = -10.0;
    auto value = Una::PackMatterSample(&sample);
    Check(value.Type == Una::ValueType::Float4 && value.VectorValue[0] == 398.5f &&
          value.VectorValue[1] == 0.5f && value.VectorValue[2] == -10.0f && value.VectorValue[3] == 1.0f,
          "Matter channels, mass ratio or heat flow sign incorrect");
    sample.PhaseMassKg[1] = 4.0000001;
    Check(Una::PackMatterSample(&sample).VectorValue[1] == 1.0f, "Liquid fraction exceeded one");
    sample.MassKg = 0.0;
    Check(Una::PackMatterSample(&sample).VectorValue[3] == 0.0f, "Zero-mass sample accepted");
    sample.MassKg = 4.0;
    sample.TemperatureK = std::numeric_limits<double>::quiet_NaN();
    Check(Una::PackMatterSample(&sample).VectorValue[3] == 0.0f, "Nonfinite temperature accepted");
    const auto missing = Una::PackMatterSample(nullptr);
    for (float channel : missing.VectorValue)
        Check(channel == 0.0f, "Missing sample must clear all channels");
}

static void TestBlueprint(bool sampleOther)
{
    Check(FindDefinition("Original.SampleMatter") != nullptr, "Sample Matter is missing from the palette");
    auto asset = MakeDefaultAsset();
    auto& graph = asset.Graphs.front();
    graph.Nodes.reserve(graph.Nodes.size() + 3);
    const auto& event = sampleOther ? AddNode(asset, graph, "Event.BeginOverlap", 0, 400) : graph.Nodes.at(1);
    auto& sample = AddNode(asset, graph, "Original.SampleMatter", 300, 0);
    auto& branch = AddNode(asset, graph, "Flow.Branch", 650, 0);

    const auto& target = GetPin(sample.Inputs, "Target", PinType::Entity);
    Check(target.Default.empty(), "Unconnected Target must use self");
    GetPin(sample.Inputs, "ThresholdK", PinType::Float);
    GetPin(sample.Outputs, "TemperatureK", PinType::Float);
    GetPin(sample.Outputs, "LiquidFraction", PinType::Float);
    GetPin(sample.Outputs, "HeatFlowW", PinType::Float);
    GetPin(sample.Outputs, "Valid", PinType::Bool);
    const auto& hot = GetPin(sample.Outputs, "AtOrAbove", PinType::Bool);
    std::string error;
    if (sampleOther)
    {
        Check(Connect(asset, graph, GetPin(event.Outputs, "Other", PinType::Entity).Id, target.Id, error), error);
        for (auto& pin : sample.Inputs)
            if (pin.Name == "ThresholdK")
                pin.Default = "290.5";
    }
    Check(Connect(asset, graph, GetPin(event.Outputs, "then", PinType::Exec).Id,
                  GetPin(sample.Inputs, "exec", PinType::Exec).Id, error), error);
    Check(Connect(asset, graph, sample.Outputs.front().Id, branch.Inputs.front().Id, error), error);
    Check(Connect(asset, graph, hot.Id, GetPin(branch.Inputs, "Condition", PinType::Bool).Id, error), error);
    Asset loaded;
    Check(Deserialize(Serialize(asset), loaded, error), error);
    auto generated = GenerateSource(loaded);
    if (!CompileAndMap(generated) || generated.HasErrors())
    {
        std::cerr << generated.Code;
        for (const auto& diag : generated.Diagnostics)
            std::cerr << diag.Message << '\n';
        std::exit(1);
    }
    const std::string entity = sampleOther ? OutputVariableName(event.Id, "Other") : "self";
    const auto call = generated.Code.find("Matter::Sample(" + entity + ")");
    Check(call != std::string::npos && generated.Code.find("Matter::Sample(", call + 1) == std::string::npos,
          "Expected a single sample of the selected entity");
    Check(generated.Code.find(OutputVariableName(sample.Id, "AtOrAbove") + " = " +
                              OutputVariableName(sample.Id, "Valid") + " && ") != std::string::npos,
          "Threshold must ignore unavailable samples");
    Una::CompiledProgram program;
    std::vector<Una::Diagnostic> diagnostics;
    Check(Una::Compiler::Compile(generated.Code, program, diagnostics), "Failed to compile graph for VM");
    int samples = 0;
    bool hasThreshold = false;
    for (const auto& instruction : program.Instructions)
    {
        if (instruction.Op == Una::OpCode::CallBuiltinStatic &&
            instruction.OperandA == static_cast<uint32_t>(Una::BuiltinFunctionId::Matter_Sample))
        {
            Check(instruction.OperandB == 1, "Sample requires exactly one entity argument");
            ++samples;
        }
        hasThreshold |= instruction.Op == Una::OpCode::GeFloat;
    }
    Check(samples == 1 && hasThreshold, "Missing VM sample or inclusive temperature check");
    const float expected = sampleOther ? 290.5f : 373.15f;
    Check(std::any_of(program.Constants.begin(), program.Constants.end(), [expected](const Una::Value& value) {
        return value.Type == Una::ValueType::Float && value.VectorValue[0] == expected;
    }), "Threshold not preserved through save/load");
}

int main()
{
    TestRuntimePacking();
    TestBlueprint(false); // Tick reads self.
    TestBlueprint(true);  // BeginOverlap reads Other Actor.
    std::cout << "Sample Matter graph and packing tests passed\n";
}
