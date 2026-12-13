// Run from the repository root. Link materialgraph, materialgraphevaluator,
// materialasset, proceduralstudio and JsonCpp. Compile materialgraphevaluator.cpp
// with /we4715 so every evaluator path must return a value.
#include "../source/assets/materialgraphevaluator.h"
#include <cmath>
#include <cstdlib>
#include <initializer_list>
#include <limits>
#include <iostream>
#include <utility>

namespace Eval = MaterialGraphEval;
using Kind = MaterialNodeKind;

static void Check(bool passed, const char* assertion)
{
    if (!passed)
    {
        std::cerr << assertion << '\n';
        std::exit(1);
    }
}

struct Fixture
{
    MaterialGraph Graph;
    uint64_t Id;
    std::vector<uint64_t> InputConstants;
    Eval::Context Context{};

    explicit Fixture(Kind kind) : Id(Graph.AddNode(kind, 0, 0)), InputConstants(Node().InputPins.size(), 0)
    {
        Graph.AddNode(Kind::Output, 0, 0);
    }

    MaterialGraphNode& Node() { return *Graph.FindNode(Id); }
    void Set(size_t pin, float value)
    {
        auto& values = Node().PinValues;
        if (values.size() <= pin)
            values.resize(pin + 1, std::numeric_limits<float>::quiet_NaN());
        values[pin] = value;
    }
    void Set(size_t pin, std::array<float, 4> value)
    {
        auto& id = InputConstants.at(pin);
        if (!id)
        {
            const auto type = MaterialGraph::InputType(Node(), pin);
            id = Graph.AddNode(type == MaterialGraphType::Vector2 ? Kind::Constant2Vector : Kind::Constant3Vector, 0, 0);
            std::string error;
            Check(Graph.Connect(Graph.FindNode(id)->OutputPin, Node().InputPins.at(pin), error), "Could not wire input");
        }
        Graph.FindNode(id)->Value = value;
    }

    void Expect(std::initializer_list<float> expected, int component = -1, Eval::TextureSampler sampler = {})
    {
        uint64_t sink = 0;
        if (component >= 0)
        {
            const auto output = Node().SplitPins.at(component);
            sink = Graph.AddNode(Kind::Add, 0, 0);
            std::string error;
            if (!Graph.Connect(output, Graph.FindNode(sink)->InputPins.at(0), error))
                Check(false, error.c_str());
        }
        Eval::Topology topology;
        Eval::BuildTopology(Graph, topology);
        Eval::Evaluator evaluate(Graph, topology, std::move(sampler));
        evaluate.Reset(Context);
        const auto actual = evaluate.Node(topology.Index.at(Id));
        const auto name = MaterialGraph::Definition(Node().Kind).Name;
        Check(actual.N == static_cast<int>(expected.size()), name);
        size_t i = 0;
        for (float value : expected)
            Check(std::abs(actual.V[i++] - value) < 1e-6f, name);
        if (sink)
        {
            const auto split = evaluate.Input(*Graph.FindNode(sink), 0);
            Check(split.N == 1 && std::abs(split.V[0] - actual.V[component]) < 1e-6f, "Wrong split output");
        }
    }
};

int main()
{
    // The definition palette and the serialized node kinds do not have the same order.
    const auto definitions = MaterialGraph::Definitions();
    for (const auto& definition : definitions)
    {
        Check(&MaterialGraph::Definition(definition.Kind) == &definition, "Wrong definition for node kind");
    }
    for (const int unknown : {-1, std::numeric_limits<int>::max()})
    {
        Check(&MaterialGraph::Definition(static_cast<Kind>(unknown)) == &definitions.front(), "Unknown node fallback");
    }
    {
        Fixture f(Kind::FlipbookUV);
        f.Context.UV[0] = .25f;
        f.Context.UV[1] = .75f;
        f.Set(1, 4);
        f.Set(2, 2);
        f.Set(3, 5);
        f.Expect({.3125f, .875f});
    }
    {
        Fixture f(Kind::DissolveEdge);
        f.Set(0, .625f);
        f.Set(1, .5f);
        f.Set(2, .5f);
        f.Expect({1, .75f}, 1);
        f.Set(0, 0);
        f.Expect({0, 0});
    }
    {
        Fixture f(Kind::AtlasFrameBlend);
        f.Set(0, -.25f);
        f.Set(1, 4);
        f.Expect({3, 0, .75f}, 2);
    }
    {
        Fixture f(Kind::ParallaxOcclusionMapping);
        f.Context.UV[0] = .5f;
        f.Context.UV[1] = .5f;
        f.Set(1, {1, 0, 1, 0});
        f.Set(2, .125f);
        f.Set(3, 8);
        const auto flat = [](AssetHandle, float, float, bool raw, float out[4]) {
            Check(raw, "POM height sample was not raw");
            out[0] = .5f;
            return true;
        };
        const auto miss = [](AssetHandle, float, float, bool, float[4]) { return false; };
        f.Expect({.5f, .5f}, -1, flat); // Missing texture.
        f.Node().Texture = 42;
        f.Expect({.5f, .5f}); // Missing sampler.
        f.Expect({.5f, .5f}, -1, miss);
        f.Expect({.4375f, .5f}, -1, flat); // Traversed a flat half-height field.
        f.Set(1, {1, 0, -1, 0});
        f.Expect({.5f, .5f}, -1, flat); // Back face.
        f.Set(1, {1, 0, 1, 0});
        f.Set(2, 0);
        f.Expect({.5f, .5f}, -1, flat);
    }
    {
        Fixture f(Kind::LiveToonFaceShadow);
        f.Set(0, .5f);
        f.Set(1, 1);
        f.Set(2, {-1, 0, 0, 0});
        f.Set(3, .25f);
        f.Expect({.5f});
    }
    {
        Fixture f(Kind::LiveToonHairHighlight);
        f.Set(0, {1, 0, 0, 0});
        f.Set(1, {1, 0, 0, 0});
        f.Set(2, {1, 0, 0, 0});
        f.Set(3, .625f);
        f.Set(4, .25f);
        f.Set(5, .25f);
        f.Expect({.5f});
    }
    {
        Fixture f(Kind::ParticleAttribute);
        f.Context.ParticleAttributes = {.125f, .25f, .5f, 1};
        f.Expect({.125f, .25f, .5f, 1}, 3);
    }
    {
        Fixture f(Kind::DepthFade);
        f.Set(0, .3125f);
        f.Expect({.3125f}); // No scene depth in CPU preview.
    }
    {
        Fixture f(Kind::TwoSidedSign);
        f.Context.Normal[2] = 1;
        f.Expect({1}); // CPU preview has no rasterizer face state.
    }
    {
        Fixture f(Kind::AntialiasedTextureMask);
        f.Set(0, .5f);
        f.Set(1, .5f);
        f.Expect({.5f});
    }
    {
        Fixture f(Kind::DeriveNormalZ);
        f.Set(0, {.3f, .4f, 0, 0});
        f.Expect({.3f, .4f, std::sqrt(.75f)});
    }
    {
        Fixture f(Kind::PingPong);
        f.Set(0, .25f);
        f.Expect({.5f});
    }
    std::cout << "PASS: values and dimensions for 12 material nodes, split pins and CPU fallbacks\n";
}

