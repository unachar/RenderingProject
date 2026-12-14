// Run at the repo root in an x64 Native Tools Command Prompt. This test replaces operator new.
// cl /O2 /std:c++20 /EHsc /utf-8 /DWIN32_LEAN_AND_MEAN /Itools\UnaLanguage\Server /Isource /Isource\ecs ^
//    tools\una_blueprint_codegen_test.cpp source\scripting\unaapi.cpp source\scripting\unalexer.cpp ^
//    source\scripting\unacompiler.cpp source\scripting\unablueprint.cpp source\scripting\unablueprintcodegen.cpp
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

static void CheckSnapshotRebuild()
{
    // Loading and Undo/Redo must observe the same intermediate pin types as editing one node at a time.
    const auto check = [](Asset expected) {
        const auto snapshot = Serialize(expected);
        for (auto& graph : expected.Graphs)
            for (auto& node : graph.Nodes)
                ReconstructNode(expected, graph, node);

        Asset restored;
        std::string error;
        Check(Deserialize(snapshot, restored, error), "Cannot restore Blueprint snapshot");
        Check(Serialize(expected) == Serialize(restored), "Restored links, pin defaults or IDs changed");
        auto before = GenerateSource(expected);
        auto after = GenerateSource(restored);
        Check(CompileAndMap(before) == CompileAndMap(after), "Snapshot compilation result changed");
        SameSource(before, after, true);
        return restored.Graphs.front().Links.size();
    };
    check(MakeJoins(1));
    check(MakeJoins(64));

    auto asset = MakeJoins(8);
    auto& graph = asset.Graphs.front();
    asset.Variables.push_back({"Counter", PinType::Int});
    const auto get = AddNode(asset, graph, "Variable.Get", 0, 0, "Counter").Outputs.front().Id;
    auto& setter = AddNode(asset, graph, "Variable.Set", 0, 0, "Counter");
    graph.Links.push_back({asset.AllocateId(), graph.Nodes.front().Outputs.front().Id, setter.Inputs.front().Id});
    graph.Links.push_back({asset.AllocateId(), get, setter.Inputs.at(1).Id});
    check(asset);
    // Both endpoints ultimately become float3, but rebuilding Get first invalidates the int input.
    asset.Variables.front().Type = PinType::Float3;
    Check(check(asset) + 1 == graph.Links.size(), "Rebuild ignored a temporary type mismatch");
    asset.Variables.clear();
    Check(GenerateSource(asset).HasErrors(), "Missing variable fixture has no diagnostic");
    check(asset); // Keep the old pins and report the unresolved variable.

    auto edited = MakeJoins(16);
    auto& g = edited.Graphs.front();
    const auto text = g.Nodes.at(4).Inputs.at(1).Id;
    g.Nodes.back().Outputs.front().Id = text;
    g.Links.front().From = text; // First pin is string, later duplicate is exec. First match wins.
    Check(check(edited) + 1 == g.Links.size(), "Duplicate pin ID ignored the first type");
    g.Links.back().To = UINT32_MAX;
    g.Links.back().Id = g.Links.at(3).Id; // A dangling endpoint invalidates all links with that ID.
    Check(check(edited) + 3 == g.Links.size(), "Dangling link did not invalidate both copies");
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

static void CheckCameraTarget()
{
    auto asset = MakeDefaultAsset();
    auto& graph = asset.Graphs.front();
    const auto start = graph.Nodes.front().Outputs.front().Id;
    std::string error;
    auto& entity = AddNode(asset, graph, "Static:World::FindEntity(string)", 0, 0);
    entity.Inputs.front().Default = "Rig";
    const auto rig = entity.Outputs.front().Id;
    auto& camera = AddNode(asset, graph, "Component.Get", 0, 0, {}, PinType::Camera);
    Check(Connect(asset, graph, rig, camera.Inputs.front().Id, error), "Cannot connect camera entity");
    const auto receiver = camera.Outputs.front().Id;
    auto& literal = AddNode(asset, graph, "Utility.Literal", 0, 0, {}, PinType::Float3);
    literal.Inputs.front().Default = "7,8,9";
    const auto position = literal.Outputs.front().Id;
    auto& set = AddNode(asset, graph, "Field:Camera.Target.Set", 0, 0);
    Check(Connect(asset, graph, start, set.Inputs.front().Id, error), "Cannot execute Set Target");
    set.Inputs.at(2).Default = "4,5,6";
    auto source = GenerateSource(asset);
    Check(CompileAndMap(source) && source.Code.find(" = GetComponent<Camera>();") != std::string::npos &&
          source.Code.find(".Target = float3(4.0f, 5.0f, 6.0f);") != std::string::npos, "Wrong camera or position default");

    Check(Connect(asset, graph, receiver, set.Inputs.at(1).Id, error) &&
          Connect(asset, graph, position, set.Inputs.at(2).Id, error), "Cannot wire Set Target");
    const auto checkLinked = [](const Asset& input, const char* assignment) {
        auto result = GenerateSource(input);
        Check(CompileAndMap(result) &&
              result.Code.find("World::FindEntity(\"Rig\").GetComponent<Camera>()") != std::string::npos &&
              result.Code.find(assignment) != std::string::npos, "Wrong linked camera or position");
    };
    const char* linked = ".Target = float3(7.0f, 8.0f, 9.0f);";
    checkLinked(asset, linked);

    const auto canonical = Serialize(asset);
    // v1 saved both the receiver and the float3 input as "Target".
    set.Inputs.at(2).Name = "Target";
    Asset loaded;
    Check(Deserialize(Serialize(asset), loaded, error) && Serialize(loaded) == canonical, "Legacy camera pins or links lost");
    ReconstructAll(loaded);
    Check(Serialize(loaded) == canonical, "Camera pin reconstruction changed IDs or defaults");
    checkLinked(loaded, linked);

    const auto paste = [&] {
        std::vector<uint32_t> ids;
        for (const auto& node : graph.Nodes)
            ids.push_back(node.Id);
        Asset pasted;
        pasted.NextId = asset.NextId;
        auto& copy = pasted.Graphs.emplace_back();
        Check(PasteNodes(pasted, copy, SerializeNodes(graph, ids), 0, 0).size() == ids.size(), "Camera paste failed");
        return pasted;
    };
    checkLinked(paste(), linked);

    // An older editor could already have overwritten the position ID with the receiver ID.
    graph.RemoveLinksOfPin(set.Inputs.at(2).Id);
    set.Inputs.at(2).Id = set.Inputs.at(1).Id;
    Check(Deserialize(Serialize(asset), loaded, error), "Cannot recover old camera node");
    const auto& pins = loaded.Graphs.front().Nodes.back().Inputs;
    Check(pins.at(1).Id != pins.at(2).Id, "Collapsed camera pins not separated");
    const char* fallback = ".Target = float3(4.0f, 5.0f, 6.0f);";
    checkLinked(loaded, fallback);
    checkLinked(paste(), fallback);
}

static void CheckIntegerReroutes()
{
    for (const char* key : {"Utility.IncrementInt", "Utility.DecrementInt"})
    {
        auto asset = MakeDefaultAsset();
        auto& graph = asset.Graphs.front();
        auto& count = asset.Variables.emplace_back();
        count.Name = "Count";
        count.Type = PinType::Int;
        count.Default = "41";
        const auto start = graph.Nodes.front().Outputs.front().Id;
        const auto get = AddNode(asset, graph, "Variable.Get", 0, 0, "Count").Outputs.front().Id;
        auto& step = AddNode(asset, graph, key, 0, 0);
        const auto id = step.Id;
        const auto value = step.Inputs.at(1).Id;
        std::string error;
        const auto wire = [&](uint32_t from, uint32_t to) {
            Check(Connect(asset, graph, from, to, error), "Cannot wire integer counter");
        };
        wire(start, step.Inputs.front().Id);
        const auto disconnected = GenerateSource(asset);
        Check(disconnected.HasErrors() && disconnected.Diagnostics.front().NodeId == id, "Missing counter diagnostic");
        wire(get, value);
        auto direct = GenerateSource(asset);
        Check(CompileAndMap(direct), "Direct integer counter failed");

        // Match the editor's double-click on a wire. A reroute must not change code or line mappings.
        uint32_t first = 0;
        uint32_t from = get;
        for (int i = 0; i < 2; ++i)
        {
            graph.RemoveLinksOfPin(value);
            auto& reroute = AddNode(asset, graph, "Flow.Reroute", 0, 0);
            const auto in = reroute.Inputs.front().Id;
            const auto out = reroute.Outputs.front().Id;
            if (i == 0)
                first = in;
            wire(from, in);
            wire(out, value);
            from = out;
            SameSource(direct, GenerateSource(asset));
        }
        Asset loaded;
        Check(Deserialize(Serialize(asset), loaded, error), "Counter reload failed");
        SameSource(direct, GenerateSource(loaded));

        const auto reject = [&] { SameSource(disconnected, GenerateSource(asset), true); };
        graph.RemoveLinksOfPin(first);
        reject();
        auto& literal = AddNode(asset, graph, "Utility.Literal", 0, 0, {}, PinType::Int);
        wire(get, literal.Inputs.front().Id);
        wire(literal.Outputs.front().Id, first);
        reject(); // The expression also emits "Count", but is not a variable reference.
        wire(from, first);
        reject(); // A cycle of reroutes must stop.
    }
}

static void CheckWildcardFanOut()
{
    for (bool scalar : {true, false})
    {
        auto asset = MakeDefaultAsset();
        auto& graph = asset.Graphs.front();
        const auto type = scalar ? PinType::Float : PinType::Float3;
        asset.Variables.push_back({"First", type});
        asset.Variables.push_back({"Second", scalar ? PinType::Int : PinType::Float2});
        graph.Nodes.reserve(graph.Nodes.size() + 3);
        auto& source = AddNode(asset, graph, scalar ? "Math.Add" : "Math.MakeVector", 0, 0, {}, type);
        source.Inputs.at(0).Default = "2.25";
        source.Inputs.at(1).Default = "1.5";
        if (!scalar)
            source.Inputs.at(2).Default = "9";
        auto& first = AddNode(asset, graph, "Variable.Set", 0, 0, "First");
        auto& second = AddNode(asset, graph, "Variable.Set", 0, 0, "Second");
        const auto out = source.Outputs.front().Id;
        const auto dest = second.Inputs.at(1).Id;
        std::string error;
        Check(Connect(asset, graph, graph.Nodes.front().Outputs.front().Id, first.Inputs.front().Id, error) &&
              Connect(asset, graph, first.Outputs.front().Id, second.Inputs.front().Id, error) &&
              Connect(asset, graph, out, first.Inputs.at(1).Id, error), "Cannot create typed source");
        const auto before = Serialize(asset);
        Check(CanConnect(graph, out, dest, error) == scalar && !error.empty(), "Wrong fan-out preview");
        Check(Connect(asset, graph, out, dest, error) == scalar, "Wrong fan-out result");
        Check(source.ValueType == type && graph.IsPinLinked(first.Inputs.at(1).Id), "First consumer lost its type");
        if (!scalar)
            Check(Serialize(asset) == before, "Rejected connection changed vector pins or links");

        Asset loaded;
        Check(Deserialize(Serialize(asset), loaded, error), "Cannot reload fan-out");
        auto code = GenerateSource(loaded);
        SameSource(GenerateSource(asset), code);
        Check(CompileAndMap(code), "Cannot compile fan-out");
        Check(scalar ? code.Code.find("First = (2.25f + 1.5f);") != std::string::npos &&
                           code.Code.find("Second = int((2.25f + 1.5f));") != std::string::npos
                     : code.Code.find("First = float3(2.25f, 1.5f, 9.0f);") != std::string::npos,
              "Adding a consumer changed the original values");
    }
}

static void CheckAssemblyOrigins()
{
    // Event graph names occur in the line map, not the script. Switching away from a short
    // name needs at most one additional allocation per mapped line, owned by the result.
    auto asset = MakeJoins(32);
    asset.Graphs.front().Name = "Graph";
    asset.Description = std::string(65536, 'A') + " / 説明";
    const auto generate = [&](Allocations& stats) {
        tracking = &stats;
        auto result = GenerateSource(asset);
        tracking = nullptr;
        return result;
    };
    Allocations before;
    auto expected = generate(before);
    const std::string longName(128, 'G');
    asset.Graphs.front().Name = longName;
    Allocations after;
    const auto result = generate(after);
    asset.Graphs.front().Name = "Renamed";

    size_t mapped = 0;
    for (auto& origin : expected.LineOrigins)
    {
        if (origin.GraphName == "Graph")
        {
            origin.GraphName = longName;
            ++mapped;
        }
    }
    SameSource(expected, result);
    Check(result.Code.find(asset.Description) != std::string::npos, "Description truncated");
    Check(mapped != 0 && after.Calls <= before.Calls + mapped, "Assembly copied graph names more than once");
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
    CheckSnapshotRebuild();
    CheckEdges();
    CheckCameraTarget();
    CheckIntegerReroutes();
    CheckWildcardFanOut();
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
    CheckAssemblyOrigins();
    CheckTraversalAllocations();
    std::cout << "PASS: Blueprint source, mappings, diagnostics, typed compilation, links and allocations\n";
    return 0;
}

