// C++20, link materialgraph.cpp, materialasset.cpp and JsonCpp. Run at the
// repository root; optional arguments are additional .material.graph.json/.mfunc files.
#include "../source/assets/materialgraph.h"
#include <algorithm>
#include <iostream>
#include <stdexcept>
#include <unordered_map>

namespace
{
    using Kind = MaterialNodeKind;
    using Type = MaterialGraphType;

    void Check(bool condition, const std::string& description)
    {
        if (!condition)
            throw std::runtime_error(description);
    }

    // Compare every stored pin with an individual query. No ownership, order,
    // serialization or document revision may change while preparing the canvas.
    void Compare(const MaterialGraph& graph)
    {
        const auto saved = graph.Serialize();
        const auto revision = graph.Revision;
        const auto parameters = graph.ParameterRevision;
        const auto index = graph.BuildPinIndex();
        size_t pins = 0, typed = 0;
        for (const auto& node : graph.Nodes)
        {
            const auto owner = [&](uint64_t pin) {
                Check(index.PinOwner.at(pin) == &node, "Pin references a different node or snapshot");
                ++pins;
            };
            if (node.OutputPin)
            {
                owner(node.OutputPin);
                const auto type = graph.ResolveOutputType(node.Id);
                Check(index.PinType(node.OutputPin) == type && index.PinTypes.at(node.OutputPin) == type,
                      "Main output type differs");
                ++typed;
            }
            for (auto pin : node.SplitPins)
            {
                owner(pin);
                Check(index.PinTypes.at(pin) == graph.PinOutputType(pin), "Additional output type differs");
                ++typed;
            }
            for (auto pin : node.InputPins)
                owner(pin);
        }
        Check(index.PinType(0) == Type::Numeric && index.PinType(0, Type::Vector2) == Type::Vector2,
              "Unconnected pin lost its caller's fallback type");
        std::unordered_map<uint64_t, uint64_t> sources;
        for (const auto& link : graph.Links)
            sources[link.TargetPin] = link.SourcePin;
        Check(index.PinOwner.size() == pins && index.PinTypes.size() == typed &&
              index.InputSource == sources, "Extra pin or wrong input source");
        Check(graph.Revision == revision && graph.ParameterRevision == parameters && graph.Serialize() == saved,
              "Indexing modified the document");
        for (const auto& function : graph.Functions)
            Compare(function);
    }

    void Load(const std::filesystem::path& path)
    {
        MaterialGraph graph;
        std::string error;
        Check(MaterialGraph::Load(path, graph, error), error);
        Compare(graph);
        std::reverse(graph.Nodes.begin(), graph.Nodes.end());
        std::reverse(graph.Links.begin(), graph.Links.end());
        Compare(graph);
    }

    void Editing()
    {
        MaterialGraph graph;
        std::string error;
        graph.AddNode(Kind::Output, 0, 0);
        const auto output = graph.AddNode(Kind::Add, 0, 0);
        const auto choice = graph.AddNode(Kind::StaticSwitch, 0, 0);
        const auto declaration = graph.AddNode(Kind::NamedRerouteDeclaration, 0, 0);
        const auto usage = graph.AddNamedRerouteUsage(declaration, 0, 0);
        const auto custom = graph.AddNode(Kind::CustomHLSL, 0, 0);
        const auto link = [&](uint64_t source, uint64_t target, size_t input = 0) {
            Check(graph.Connect(source, graph.FindNode(target)->InputPins.at(input), error), error);
        };
        graph.AddCustomPin(*graph.FindNode(custom), true);
        graph.FindNode(custom)->Custom.Outputs.back().Type = Type::Vector3;
        link(graph.FindNode(custom)->SplitPins.front(), declaration);
        link(graph.FindNode(usage)->OutputPin, choice);
        link(graph.FindNode(choice)->OutputPin, output);
        link(graph.FindNode(choice)->OutputPin, output, 1);
        Check(graph.BuildPinIndex().PinType(graph.FindNode(output)->OutputPin) == Type::Vector3, "Lost shared named input");
        Compare(graph);
        const auto undo = graph;
        graph.FindNode(choice)->Value[0] = 0;
        Check(graph.BuildPinIndex().PinType(graph.FindNode(output)->OutputPin) == Type::Scalar, "Stale switch");
        Compare(graph);
        Check(graph.RemoveNode(declaration), "Delete declaration");
        Compare(graph);
        graph = undo;
        Compare(graph);
        MaterialGraph loaded;
        Check(MaterialGraph::Deserialize(graph.Serialize(), loaded, error), error);
        Compare(loaded);
        Check(loaded.BuildPinIndex().PinType(loaded.FindNode(output)->OutputPin) == Type::Vector3, "Reload changed shared type");

        const auto function = graph.CreateFunction("Pair");
        auto* body = graph.FindFunction(function);
        const auto extra = body->AddFunctionPort(Kind::FunctionOutput, 0, 0);
        Check(body->SetFunctionPortType(extra, Type::Vector2), "Extra function output");
        const auto call = graph.AddFunctionCall(function, 0, 0);
        const auto append = graph.AddNode(Kind::AppendVector, 0, 0);
        link(graph.FindNode(call)->SplitPins.at(0), append);
        Check(graph.BuildPinIndex().PinType(graph.FindNode(append)->OutputPin) == Type::Vector3, "Append lost extra output type");
        Check(graph.SplitOutput(append, error), error);
        Compare(graph);
        Check(graph.RecombineOutput(append), "Recombine");
        Compare(graph);

        // A transient duplicate target: the canvas displays the last source;
        // type inference follows InputLink, which chooses the first one.
        graph.Links.push_back({90001, graph.FindNode(call)->OutputPin, graph.FindNode(choice)->InputPins[0]});
        Compare(graph);
        graph.Links.pop_back();
        // Exercise cycle handling separately from Connect(), which rejects cycles.
        graph.Links.push_back({90002, graph.FindNode(output)->OutputPin, graph.FindNode(choice)->InputPins[1]});
        graph.FindNode(choice)->Value[0] = 0;
        Compare(graph);
    }

    void DeepSharedInputs()
    {
        MaterialGraph graph;
        graph.AddNode(Kind::Output, 0, 0);
        graph.AddNode(Kind::Constant3Vector, 0, 0);
        uint64_t link = 50000;
        while (graph.Nodes.size() < 2048)
        {
            const auto pin = graph.Nodes.back().OutputPin;
            Check(graph.AddNode(Kind::Multiply, 0, 0) != 0, "Add node at capacity boundary");
            for (auto target : graph.Nodes.back().InputPins)
                graph.Links.push_back({link++, pin, target});
        }
        // A recursive, per-output reference walk would enumerate exponentially
        // many paths. All 2047 outputs have a known, independent expected type.
        std::reverse(graph.Nodes.begin(), graph.Nodes.end());
        const auto index = graph.BuildPinIndex();
        Check(index.PinTypes.size() == 2047, "Deep graph is incomplete");
        for (const auto& node : graph.Nodes)
            if (node.OutputPin)
                Check(index.PinTypes.at(node.OutputPin) == Type::Vector3, "Deep shared input changed type");
    }
}

int main(int argc, char** argv)
{
    Compare(MaterialGraph{});
    Editing();
    DeepSharedInputs();
    Load("asset/Material/Field.material.graph.json");
    Load("asset/PostEffect/PP_Blur.material.graph.json");
    Load("asset/MaterialFunctions/Surface/Blend Surface Layers.mfunc");
    for (int i = 1; i < argc; ++i)
        Load(argv[i]);
    std::cout << "Material graph pin index: passed\n";
}
