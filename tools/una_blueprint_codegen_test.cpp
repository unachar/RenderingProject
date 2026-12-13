// Run at the repo root. Build separately (replaces operator new for this test only):
// cl /O2 /std:c++20 /EHsc /utf-8 /Itools/UnaLanguage/Server /Isource /Isource/ecs
//    tools/una_blueprint_codegen_test.cpp and source/scripting/{unaapi,unalexer,
//    unacompiler,unablueprint,unablueprintcodegen}.cpp
#include "pch.h"
#include "scripting/unablueprint.h"
#include "scripting/unacompiler.h"
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <new>

using namespace Una::Blueprint;

struct Allocations
{
    size_t Calls = 0;
    size_t Bytes = 0;
};

static Allocations* tracking = nullptr;

void* operator new(size_t size)
{
    if (tracking)
    {
        ++tracking->Calls;
        tracking->Bytes += size;
    }
    if (auto* p = std::malloc(size ? size : 1))
        return p;
    throw std::bad_alloc();
}

void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, size_t) noexcept { std::free(p); }

static void Check(bool ok, const char* message)
{
    if (!ok)
    {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

static void SameSource(const GeneratedSource& a, const GeneratedSource& b)
{
    Check(!a.HasErrors() && !b.HasErrors() && a.Code == b.Code, "Generated UNA changed");
    Check(a.LineOrigins.size() == static_cast<size_t>(std::count(a.Code.begin(), a.Code.end(), '\n')), "Missing line origins");
    Check(a.LineOrigins.size() == b.LineOrigins.size(), "Line origin count changed");
    for (size_t i = 0; i < a.LineOrigins.size(); ++i)
    {
        Check(a.LineOrigins[i].GraphName == b.LineOrigins[i].GraphName &&
              a.LineOrigins[i].NodeId == b.LineOrigins[i].NodeId, "Graph or node mapping changed");
    }
}

static Allocations Measure(const char* label, const Asset& asset)
{
    const auto reference = GenerateSource(asset); // warm up static catalogs first
    Allocations stats;
    tracking = &stats;
    const auto result = GenerateSource(asset);
    tracking = nullptr;
    SameSource(reference, result);
    for (int i = 0; i < 5; ++i)
        SameSource(result, GenerateSource(asset));

    using Clock = std::chrono::steady_clock;
    std::array<double, 9> times;
    size_t bytes = 0;
    constexpr int repeats = 50;
    for (double& us : times)
    {
        auto start = Clock::now();
        for (int i = 0; i < repeats; ++i)
            bytes += GenerateSource(asset).Code.size();
        us = std::chrono::duration<double, std::micro>(Clock::now() - start).count() / repeats;
    }
    Check(bytes == result.Code.size() * times.size() * repeats, "Unstable source size");
    std::sort(times.begin(), times.end());
    std::cout << label << ": " << stats.Calls << " new calls, " << stats.Bytes
              << " bytes requested, median " << times[times.size() / 2] << " us/generation\n";
    return stats;
}

int main()
{
    Check(!GenerateSource(Asset{}).HasErrors(), "Empty asset not handled");
    auto invalid = MakeDefaultAsset();
    AddNode(invalid, invalid.Graphs.front(), "Event.Custom", 0, 0, "OnStart");
    Check(GenerateSource(invalid).HasErrors(), "Reserved custom event name accepted");
    auto asset = MakeDefaultAsset();
    auto& graph = asset.Graphs.front();
    auto then = AddNode(asset, graph, "Event.Custom", 0, 0, "AfterSpawn").Outputs.front().Id;
    std::string error;
    for (int i = 0; i < 32; ++i)
    {
        auto& node = AddNode(asset, graph, "Utility.PrintString", 200.0f * (i + 1), 0);
        node.Inputs.at(1).Default = "number: " + std::to_string(i);
        Check(Connect(asset, graph, then, node.Inputs.front().Id, error), "Connect failed");
        then = node.Outputs.front().Id;
    }
    AddFunctionGraph(asset, "UnusedFunction");
    Asset loaded;
    const auto json = Serialize(asset);
    Check(Deserialize(json, loaded, error), "Round trip failed");
    const auto generated = GenerateSource(loaded);
    SameSource(GenerateSource(asset), generated);
    Check(json == Serialize(asset), "Generation mutated input graph");
    Una::CompiledProgram program;
    std::vector<Una::Diagnostic> diagnostics;
    Check(Una::Compiler::Compile(generated.Code, program, diagnostics), "Cannot compile graph");
    Check(program.FindFunction("AfterSpawn") >= 0 && program.FindFunction("UnusedFunction") >= 0 &&
          program.StringLiterals.size() == 33 && program.StringLiterals.front().empty() &&
          program.StringLiterals.back() == "number: 31",
          "Missing custom event, function or string literals");
    Measure("32 connected PrintString", loaded);

    Asset sample;
    Check(LoadFromFile("asset/Scripts/SampleBlueprint.unabp", sample, error), "Missing example Blueprint");
    const auto source = GenerateSource(sample);
    Check(Deserialize(Serialize(sample), loaded, error), "Example failed to reload");
    SameSource(source, GenerateSource(loaded));
    Check(Una::Compiler::Compile(source.Code, program, diagnostics), "Cannot compile example");
    Check(program.OnUpdateTakesDeltaTime && program.EditableProperties.size() == 1 &&
          program.EditableProperties.front().Type == Una::ValueType::Float3 &&
          program.EditableProperties.front().DefaultValue.VectorValue[1] == 90.0f,
          "Tick signature or float3 property changed");
    const auto base = Measure("SampleBlueprint", sample);
    for (int i = 0; i < 512; ++i)
        AddNode(sample, sample.Graphs.front(), "Original.SampleMatter", 0, 0);
    SameSource(source, GenerateSource(sample));
    const auto padded = Measure("SampleBlueprint + 512 disconnected nodes", sample);
    Check(padded.Calls == base.Calls && padded.Bytes == base.Bytes, "Unused nodes copied during generation");
    std::cout << "PASS: Blueprint input, source, mappings, diagnostics, typed compilation, allocation parity\n";
}

