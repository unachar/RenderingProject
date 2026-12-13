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
#include <sstream>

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

static void SameSource(const GeneratedSource& a, const GeneratedSource& b, bool allowErrors = false)
{
    Check((allowErrors || (!a.HasErrors() && !b.HasErrors())) && a.Code == b.Code, "Generated UNA changed");
    Check(a.Diagnostics.size() == b.Diagnostics.size(), "Diagnostic count changed");
    for (size_t i = 0; i < a.Diagnostics.size(); ++i)
    {
        const auto& x = a.Diagnostics[i];
        const auto& y = b.Diagnostics[i];
        Check(x.NodeId == y.NodeId && x.GraphName == y.GraphName && x.Message == y.Message &&
              x.IsWarning == y.IsWarning, "Diagnostic changed");
    }
    Check(a.LineOrigins.size() == static_cast<size_t>(std::count(a.Code.begin(), a.Code.end(), '\n')), "Missing line origins");
    Check(a.LineOrigins.size() == b.LineOrigins.size(), "Line origin count changed");
    for (size_t i = 0; i < a.LineOrigins.size(); ++i)
    {
        Check(a.LineOrigins[i].GraphName == b.LineOrigins[i].GraphName &&
              a.LineOrigins[i].NodeId == b.LineOrigins[i].NodeId, "Graph or node mapping changed");
    }
}

static Allocations Measure(const char* label, const Asset& asset, int repeats = 50)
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

static Asset MakeJoins(int pairs)
{
    // Wide rather than deep: each pair of custom events shares one execution target.
    auto asset = MakeDefaultAsset();
    auto& graph = asset.Graphs.front();
    std::vector<Link> links;
    for (int i = 0; i < pairs; ++i)
    {
        const auto suffix = std::to_string(i);
        const auto a = AddNode(asset, graph, "Event.Custom", 0, 0, "Left" + suffix).Outputs.front().Id;
        const auto b = AddNode(asset, graph, "Event.Custom", 0, 0, "Right" + suffix).Outputs.front().Id;
        auto& print = AddNode(asset, graph, "Utility.PrintString", 0, 0);
        print.Inputs[1].Default = "join " + suffix;
        const auto target = print.Inputs.front().Id;
        links.push_back({asset.AllocateId(), a, target});
        links.push_back({asset.AllocateId(), b, target});
    }
    graph.Links = std::move(links);
    return asset;
}

static void CheckEdges()
{
    auto asset = MakeDefaultAsset();
    AddFunctionGraph(asset, "AfterEvents");
    auto& fn = asset.Graphs.back();
    fn.Links.push_back({asset.AllocateId(), fn.Nodes.front().Outputs.front().Id, fn.Nodes.back().Inputs.front().Id});
    auto& graph = asset.Graphs.front();
    const auto start = graph.Nodes.front().Outputs.front().Id;
    const auto tick = graph.Nodes.at(1).Outputs.front().Id;
    auto& first = AddNode(asset, graph, "Utility.PrintString", 0, 0);
    first.Inputs[1].Default = "fallback";
    const auto exec1 = first.Inputs.front().Id;
    const auto text1 = first.Inputs[1].Id;
    auto& second = AddNode(asset, graph, "Utility.PrintString", 0, 0);
    const auto exec2 = second.Inputs.front().Id;
    const auto text2 = second.Inputs[1].Id;
    auto& literal = AddNode(asset, graph, "Utility.Literal", 0, 0, {}, PinType::String);
    literal.Inputs.front().Default = "linked";
    const auto value = literal.Outputs.front().Id;
    auto& duplicate = AddNode(asset, graph, "Utility.Literal", 0, 0, {}, PinType::String);
    duplicate.Outputs.front().Id = value;
    duplicate.Inputs.front().Default = "wrong";
    const auto& invalid = AddNode(asset, graph, "Utility.IncrementInt", 0, 0);

    // Bypass Connect to exercise partially edited graphs. Link order, not ID, wins.
    graph.Links = {{99, tick, exec2}, {98, tick, 0}, {97, tick, exec1},
                   {96, 0, text1}, {95, value, text1}, {94, value, text2}, {93, 0, text2},
                   {92, tick, invalid.Inputs.front().Id}};
    const auto small = GenerateSource(asset);
    const auto pos = small.Code.find("Debug::Log(\"fallback\")");
    Check(pos != std::string::npos && small.Code.find("Debug::Log(\"linked\")") < pos, "Link order changed");
    Check(small.Diagnostics.size() == 1 && small.Diagnostics.front().NodeId == invalid.Id && small.HasErrors(),
          "Disconnected increment diagnostic changed");
    Check(small.Code.find("void AfterEvents()\n{\n") != std::string::npos &&
          small.Code.find("    return;") != std::string::npos, "Function graph links lost");
    // Visit missing targets first, then traverse the same edges through the large-graph index.
    graph.Links.insert(graph.Links.begin(), 128, Link{100, start, 0});
    SameSource(small, GenerateSource(asset), true);
    graph.Links.push_back({101, UINT32_MAX, 0});
    SameSource(small, GenerateSource(asset), true);
}

static void CheckTraversalAllocations()
{
    auto asset = MakeDefaultAsset();
    auto& graph = asset.Graphs.front();
    const auto reference = GenerateSource(asset);
    Allocations before, after;
    tracking = &before;
    const auto original = GenerateSource(asset);
    tracking = nullptr;
    graph.Links.push_back({asset.AllocateId(), graph.Nodes.front().Outputs.front().Id, 0});
    tracking = &after;
    const auto withMissingTarget = GenerateSource(asset);
    tracking = nullptr;
    SameSource(reference, original);
    SameSource(original, withMissingTarget);
    Check(before.Calls == after.Calls && before.Bytes == after.Bytes, "Temporary allocation following an output pin");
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
    CheckEdges();
    for (int pairs : {2, 32, 128, 384})
    {
        const auto joins = MakeJoins(pairs);
        const auto code = GenerateSource(joins);
        std::istringstream lines(code.Code);
        std::string line;
        size_t row = 0;
        int seen = 0;
        while (std::getline(lines, line))
        {
            if (line.find("Debug::Log(") != std::string::npos)
            {
                const auto& origin = code.LineOrigins.at(row);
                const auto& graph = joins.Graphs.front();
                const auto* node = graph.FindNode(origin.NodeId);
                const auto text = "join " + std::to_string(seen++);
                Check(line == "    Debug::Log(\"" + text + "\");" && origin.GraphName == graph.Name &&
                      node && node->Key == "Utility.PrintString" && node->Inputs.at(1).Default == text,
                      "Join order or helper mapping changed");
            }
            ++row;
        }
        Check(seen == pairs, "Expected one PrintString body per pair");
        const auto label = std::to_string(pairs) + " pairs sharing PrintString";
        Measure(label.c_str(), joins, std::clamp(256 / pairs, 1, 50));
    }
    CheckTraversalAllocations();
    std::cout << "PASS: Blueprint source, mappings, diagnostics, typed compilation, links and allocations\n";
    return 0;
}

