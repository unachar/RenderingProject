#ifdef NDEBUG
#error This standalone test requires assertions to be enabled.
#endif

#include "rendering/field/fieldgraphauthoring.h"

#include <array>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <limits>
#include <map>
#include <utility>

namespace
{
    namespace Editor = UnifiedField::FieldGraphAuthoring;
    namespace Graph = UnifiedField::FieldGraph;
    using Editor::BakeStatus;
    using Editor::EditStatus;
    using Graph::NoNode;
    using Graph::Op;

    void CheckSurface(const Editor::BakeResult& result)
    {
        assert(result.status == BakeStatus::Ok && !result.mesh.vertices.empty() && !result.mesh.indices.empty());
        assert(result.mesh.indices.size() * Editor::ExpandedVertexBytes <= Editor::TriangleListByteBudget);
        std::map<std::pair<unsigned, unsigned>, std::pair<unsigned, int>> edges;
        for (std::size_t i = 0; i < result.mesh.indices.size(); i += 3)
        {
            for (unsigned j = 0; j < 3; ++j)
            {
                const auto a = result.mesh.indices[i + j], b = result.mesh.indices[i + (j + 1) % 3];
                assert(a != b);
                auto& edge = edges[std::minmax(a, b)];
                ++edge.first;
                edge.second += a < b ? 1 : -1;
            }
        }
        for (const auto& e : edges)
            assert(e.second.first == 2 && e.second.second == 0);
    }

    void TestDraft()
    {
        Editor::Draft draft;
        Graph::Program compiled;
        assert(draft.Compile(compiled).status == Graph::CompileStatus::MissingOutput);
        const auto sphere = draft.Add(Op::Sphere), roundBox = draft.Add(Op::RoundedBox), difference = draft.Add(Op::Difference);
        const auto layer = draft.Add(Op::Union);
        assert(draft.Nodes().size() == 4);
        assert(draft.Connect(sphere, difference, 0) == EditStatus::Applied);
        assert(draft.Connect(roundBox, difference, 1) == EditStatus::Applied);
        assert(draft.Connect(difference, layer, 0) == EditStatus::Applied);
        assert(draft.Connect(layer, difference, 1) == EditStatus::Cycle);
        assert(draft.Connect(layer, layer, 1) == EditStatus::Cycle);
        assert(draft.Connect(roundBox, sphere, 0) == EditStatus::InvalidSlot);
        assert(draft.Connect(sphere, difference, 2) == EditStatus::InvalidSlot);
        assert(draft.Connect(999, difference, 0) == EditStatus::MissingNode);
        assert(draft.Connect(sphere, layer, 1) == EditStatus::Applied);
        const auto stamp = draft.Revision();
        assert(draft.Connect(sphere, layer, 1) == EditStatus::Unchanged && draft.Revision() == stamp);
        assert(draft.SelectOutput(layer));
        assert(draft.Compile(compiled).Succeeded() && compiled.Nodes().size() == 4);
        assert(draft.Connect(roundBox, layer, 1) == EditStatus::Applied &&
               draft.Find(layer)->second == roundBox && draft.Find(difference)->second == roundBox);

        const Editor::BakeSettings opts;
        Editor::BakeTicket ticket{draft.Revision(), opts};
        assert(ticket.Matches(draft, opts) && !ticket.Matches(draft, {opts.cells + 1, opts.halfExtent}));
        assert(draft.Disconnect(difference, 1) && !ticket.Matches(draft, opts));
        assert(draft.Compile(compiled).status == Graph::CompileStatus::MissingInput);
        assert(draft.Connect(roundBox, difference, 1) == EditStatus::Applied);
        assert(draft.Remove(roundBox) && !draft.Find(roundBox));
        assert(draft.Find(difference)->second == NoNode && draft.Find(layer)->second == NoNode);
        assert(draft.Remove(layer) && draft.Output() == NoNode);
        assert(!draft.Remove(layer) && !draft.SelectOutput(333));

        const auto next = draft.Add(Op::Plane);
        assert(next > layer); // The node editor must never associate a stale ID with a new node.
        while (draft.Nodes().size() < Graph::MaxProgramNodes)
            assert(draft.Add(Op::Sphere) != NoNode);
        assert(draft.Add(Op::Sphere) == NoNode);
    }

    void TestBakes()
    {
        Editor::Draft draft;
        Graph::Program compiled;
        assert(Editor::Bake(compiled, {}).status == BakeStatus::InvalidProgram);
        const auto sphere = draft.Add(Op::Sphere);
        assert(draft.SelectOutput(sphere) && draft.Compile(compiled).Succeeded());
        CheckSurface(Editor::Bake(compiled, {}));
        assert(Editor::Bake(compiled, {12, 1.0}).status == BakeStatus::OpenBoundary);
        assert(Editor::Bake(compiled, {12, 1.25}).status == BakeStatus::OpenBoundary);
        assert(Editor::Bake(compiled, {Editor::MaxCells + 1, 3.5}).status == BakeStatus::InvalidSettings);
        assert(Editor::Bake(compiled, {24, std::numeric_limits<double>::infinity()}).status == BakeStatus::InvalidSettings);

        const auto plane = draft.Add(Op::Plane), gyroid = draft.Add(Op::Gyroid);
        assert(draft.SelectOutput(plane) && draft.Compile(compiled).Succeeded());
        assert(Editor::Bake(compiled, {}).status == BakeStatus::OpenBoundary);

        const auto cut = draft.Add(Op::Difference);
        assert(draft.Connect(sphere, cut, 0) == EditStatus::Applied);
        assert(draft.Connect(gyroid, cut, 1) == EditStatus::Applied);
        assert(draft.SelectOutput(cut) && draft.Compile(compiled).Succeeded());
        CheckSurface(Editor::Bake(compiled, {32, 2.0})); // Gyroid clipped by a genuine signed solid, not by the preview box.

        assert(draft.SetParameters(sphere, {24, 0, 0, 1.25}, {}, 0));
        assert(draft.SelectOutput(sphere) && draft.Compile(compiled).Succeeded());
        assert(Editor::Bake(compiled, {}).status == BakeStatus::Empty);
        assert(draft.SetParameters(sphere, {0, 0, 0, 3.1}, {}, 0));
        assert(draft.SetParameters(gyroid, {0, 0, 0, 31.0}, {.12, 0, 0, 0}, 0));
        assert(draft.SelectOutput(cut) && draft.Compile(compiled).Succeeded());
        const auto tooDense = Editor::Bake(compiled, {Editor::MaxCells, 3.5});
        assert(tooDense.status == BakeStatus::LimitExceeded && tooDense.mesh.indices.empty());
    }
}

int main()
{
    TestDraft();
    TestBakes();
    std::puts("Field graph authoring: explicit edits, cycle refusal, stale tickets, closed real meshes, clipping and bytes budget");
}
