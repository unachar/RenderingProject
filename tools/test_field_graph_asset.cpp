#ifdef NDEBUG
#error This standalone test requires assertions to be enabled.
#endif

#include "rendering/field/fieldgraphasset.h"

#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <limits>
#include <locale>
#include <string>
#include <string_view>
#include <utility>

namespace
{
    namespace Asset = UnifiedField::FieldGraphAsset;
    namespace Author = UnifiedField::FieldGraphAuthoring;
    namespace Graph = UnifiedField::FieldGraph;
    using Graph::Op;
    using Graph::NoNode;

    struct DecimalComma : std::numpunct<char>
    {
        char do_decimal_point() const override { return ','; }
        char do_thousands_sep() const override { return '.'; }
        std::string do_grouping() const override { return "\3"; }
    };

    bool SameProgram(const Graph::Program& a, const Graph::Program& b)
    {
        const auto x = std::as_bytes(a.Nodes()), y = std::as_bytes(b.Nodes());
        return x.size() == y.size() && (x.empty() || std::memcmp(x.data(), y.data(), x.size()) == 0);
    }

    Asset::Document MakeDocument()
    {
        Asset::Document doc;
        doc.bake = {29, 3.2345678901234567};
        doc.draft.count = 4;
        doc.draft.output = 91;
        doc.draft.nodes[0] = {91, Op::Difference, UnifiedField::FieldKind::SignedSurface, 0, 37, 11, {}, {}};
        doc.draft.nodes[1] = {37, Op::Sphere, UnifiedField::FieldKind::SignedSurface, 0xfedcba98u,
                              NoNode, NoNode, {.12345678901234568, -.0, 0., 1.25}, {}};
        doc.draft.nodes[2] = {22, Op::Union, UnifiedField::FieldKind::SignedSurface, 0, 11, NoNode, {}, {}};
        doc.draft.nodes[3] = {11, Op::Box, UnifiedField::FieldKind::SignedSurface, 5,
                              NoNode, NoNode, {}, {.52, .51, .5, 0}};
        return doc;
    }

    void CheckRoundTrip()
    {
        auto original = MakeDocument();
        std::string text, reorderedText;
        const auto priorLocale = std::locale::global(std::locale(std::locale::classic(), new DecimalComma));
        assert(Asset::Serialize(original, text).Succeeded());
        assert(text.starts_with("RP_FIELD_GRAPH 1\nnodes 4\noutput 91\nbake 29 3.") && text.find(',') == std::string::npos);
        assert(text.find("node 11 1 5 0 0") < text.find("node 22 6 0 11 0"));
        assert(text.find("node 22 6 0 11 0") < text.find("node 37 0 4275878552 0 0"));
        assert(text.find("node 37 0 4275878552 0 0") < text.find("node 91 7 0 37 11"));
        auto reordered = original;
        std::reverse(reordered.draft.nodes.begin(), reordered.draft.nodes.begin() + 4);
        assert(Asset::Serialize(reordered, reorderedText).Succeeded() && reorderedText == text);

        Asset::Document loaded;
        assert(Asset::Parse(text, loaded).Succeeded());
        assert(Asset::Serialize(loaded, reorderedText).Succeeded() && reorderedText == text);
        assert(loaded.bake == original.bake);
        std::locale::global(priorLocale);

        std::string windowsLines;
        for (const auto c : text)
        {
            if (c == '\n')
                windowsLines.push_back('\r');
            windowsLines.push_back(c);
        }
        assert(Asset::Parse(windowsLines, loaded).Succeeded());
        assert(Asset::Serialize(loaded, reorderedText).Succeeded() && reorderedText == text);
        assert(Asset::Parse(std::string_view(text).substr(0, text.size() - 1), loaded).Succeeded());

        Author::Draft draft;
        Author::BakeSettings bake;
        const auto originalId = draft.Add(Op::Capsule);
        assert(draft.SelectOutput(originalId));
        const Author::BakeTicket ticket{draft.Revision(), bake};
        assert(Asset::Apply(loaded, draft, bake).Succeeded());
        assert(draft.Output() == original.draft.output && bake == original.bake && draft.Nodes().size() == 4);
        assert(!ticket.Matches(draft, bake) && !draft.Find(originalId));
        assert(draft.Find(37)->a == original.draft.nodes[1].a &&
               std::signbit(draft.Find(37)->a[1]) && draft.Find(37)->material == 0xfedcba98u);
        const auto* orphan = draft.Find(22);
        assert(orphan && orphan->first == 11 && orphan->second == NoNode);

        Graph::Program a, b;
        assert(Graph::Compile(std::span(original.draft.nodes).first(original.draft.count), original.draft.output, a).Succeeded());
        assert(draft.Compile(b).Succeeded() && SameProgram(a, b));
        const auto solid = Author::Bake(b, bake);
        assert(solid.status == Author::BakeStatus::Ok && !solid.mesh.indices.empty());
        assert(draft.Add(Op::Plane) > 91); // Imports preserve IDs and will not collide with new nodes.

        assert(Asset::Serialize({}, text).Succeeded() && Asset::Parse(text, loaded).Succeeded());
        assert(loaded.draft.count == 0 && loaded.draft.output == NoNode);
        const auto stale = draft.Revision();
        assert(Asset::Apply(loaded, draft, bake).Succeeded() && draft.Revision() > stale);
        assert(draft.Nodes().empty() && draft.Output() == NoNode);
        assert(draft.Compile(b).status == Graph::CompileStatus::MissingOutput);
    }

    void CheckRejections()
    {
        const auto original = MakeDocument();
        Asset::Document out = original;
        std::string good;
        assert(Asset::Serialize(original, good).Succeeded());
        const auto replace = [&](std::string_view from, std::string_view to) {
            std::string result = good;
            const auto at = result.find(from);
            assert(at != std::string::npos);
            result.replace(at, from.size(), to);
            return result;
        };
        unsigned rejected = 0;
        const auto reject = [&](std::string_view input, Asset::Status expected,
                                Graph::CompileStatus detail = Graph::CompileStatus::Ok) {
            const auto result = Asset::Parse(input, out);
            assert(result.status == expected && result.graph.status == detail);
            std::string still;
            assert(Asset::Serialize(out, still).Succeeded() && still == good);
            ++rejected;
        };
        using Status = Asset::Status;
        using Detail = Graph::CompileStatus;
        reject("", Status::Malformed);
        reject(std::string(Asset::MaxGraphBytes + 1, '0'), Status::FileLimit);
        reject(replace("RP_FIELD_GRAPH 1", "RP_FIELD_GRAPH 2"), Status::UnsupportedVersion);
        reject(replace("RP_FIELD_GRAPH 1", "RP_FIELD 1"), Status::Malformed);
        reject(replace("nodes 4", "nodes 33"), Status::InvalidGraph, Detail::ProgramLimit);
        reject(replace("nodes 4", "nodes 3"), Status::Malformed);
        reject(replace("nodes 4", "nodes 5"), Status::Malformed);
        reject(replace("nodes 4", "nodes -1"), Status::Malformed);
        reject(replace("output 91", "output 999"), Status::InvalidGraph, Detail::MissingOutput);
        reject(replace("output 91", "output 4294967295"), Status::InvalidGraph, Detail::MissingOutput);
        reject(replace("bake 29 ", "bake 11 "), Status::InvalidBakeSettings);
        reject(replace("bake 29 3.", "bake 29 3,"), Status::Malformed);
        reject(replace("bake 29 3.234567890123457", "bake 29 nan"), Status::InvalidBakeSettings);
        reject(replace("node 11 1", "node 11 200"), Status::InvalidGraph, Detail::UnknownOp);
        reject(replace("node 11 1", "node 0 1"), Status::InvalidGraph, Detail::InvalidId);
        reject(replace("node 11 1", "node 37 1"), Status::InvalidGraph, Detail::DuplicateId);
        reject(replace("node 11 1", "node 536870912 1"), Status::InvalidGraph, Detail::InvalidId);
        reject(replace("node 22 6 0 11 0", "node 22 6 0 4294967295 0"), Status::InvalidGraph, Detail::MissingInput);
        reject(replace("node 22 6 0 11 0", "node 22 6 0 777 0"), Status::InvalidGraph, Detail::MissingInput);
        reject(replace("node 22 6 0 11 0", "node 22 6 0 22 0"), Status::InvalidGraph, Detail::Cycle);
        reject(replace("node 11 1 5 0 0", "node 11 1 5 37 0"), Status::InvalidGraph, Detail::UnexpectedInput);
        reject(replace("node 37 0 4275878552", "node 37 0 4294967296"), Status::Malformed);
        reject(replace(" 0 1.25 0 0 0 0", " 0 inf 0 0 0 0"), Status::InvalidGraph, Detail::InvalidParameter);
        reject(replace(" 0 1.25 0 0 0 0", " 0 6e-50 0 0 0 0"), Status::InvalidGraph, Detail::InvalidParameter);
        reject(replace(" 0 1.25 0 0 0 0", std::string(" 0 1.25\0trick 0 0 0 0", 20)), Status::Malformed);
        reject(replace("bake 29 ", "bake  29 "), Status::Malformed);
        reject(good + "\n", Status::Malformed);
        reject(good + "extra field\n", Status::Malformed);

        Author::Draft draft;
        Author::BakeSettings bake;
        assert(Asset::Apply(original, draft, bake).Succeeded());
        const auto revision = draft.Revision();
        auto invalid = original;
        invalid.draft.nodes[2].first = 22;
        invalid.bake.halfExtent = 7;
        assert(Asset::Apply(invalid, draft, bake).graph.status == Detail::Cycle);
        assert(draft.Revision() == revision && draft.Find(22)->first == 11 && bake == original.bake);
        invalid = original;
        invalid.bake.cells = 49;
        assert(Asset::Apply(invalid, draft, bake).status == Status::InvalidBakeSettings);
        assert(draft.Revision() == revision && bake == original.bake);
        invalid = original;
        invalid.draft.nodes[1].kind = UnifiedField::FieldKind::Density;
        assert(Asset::Serialize(invalid, good).graph.status == Detail::TypeMismatch);
        std::string exact;
        assert(Asset::Serialize(original, exact).Succeeded() && exact == good);
        std::printf("Field graph asset: %u malformed inputs preserve the previous document; Apply is transactional\n", rejected);
    }

    void CheckHistory()
    {
        Author::Draft draft, other;
        Author::History history;
        Author::BakeSettings bake;
        const auto sphere = draft.Add(Op::Sphere);
        assert(draft.SelectOutput(sphere));
        assert(!history.CanUndo() && !history.CanRedo() && !history.Undo(draft));
        assert(!history.Commit(history.Begin(draft), draft));

        const Author::BakeTicket oldTicket{draft.Revision(), bake};
        auto before = history.Begin(draft);
        const auto box = draft.Add(Op::Box);
        const auto difference = draft.Add(Op::Difference);
        assert(draft.Connect(sphere, difference, 0) == Author::EditStatus::Applied);
        assert(draft.Connect(box, difference, 1) == Author::EditStatus::Applied);
        assert(draft.SelectOutput(difference));
        assert(history.Commit(std::move(before), draft));
        assert(!history.Commit(std::move(before), draft));
        const Author::BakeTicket ticket{draft.Revision(), bake};
        assert(!history.Undo(other) && history.Undo(draft));
        assert(draft.Output() == sphere && draft.Nodes().size() == 1);
        assert(draft.Revision() > ticket.revision && !ticket.Matches(draft, bake) && !oldTicket.Matches(draft, bake));
        assert(!history.CanUndo() && history.CanRedo() && history.Redo(draft));
        assert(draft.Output() == difference && draft.Nodes().size() == 3 && !ticket.Matches(draft, bake));
        assert(draft.Find(difference)->second == box);

        auto staleEdit = history.Begin(draft);
        assert(history.Undo(draft));
        assert(!history.Commit(std::move(staleEdit), draft));
        auto resized = history.Begin(draft);
        assert(draft.SetParameters(sphere, {0, 0, 0, -1}, {}, 0)); // Invalid input is allowed while editing.
        assert(history.Commit(std::move(resized), draft) && !history.CanRedo());
        Graph::Program program;
        assert(draft.Compile(program).status == Graph::CompileStatus::InvalidParameter);
        assert(history.Undo(draft) && draft.Compile(program).Succeeded());
        assert(history.Redo(draft) && draft.Compile(program).status == Graph::CompileStatus::InvalidParameter);
        assert(history.Undo(draft));
        const auto newNode = draft.Add(Op::Capsule);
        assert(newNode > difference); // A restored branch never recycles IDs consumed by the discarded one.

        history.Clear();
        auto otherEdit = history.Begin(other);
        assert(draft.SetParameters(sphere, {0, 0, 0, 2}, {}, 0));
        assert(!history.Commit(std::move(otherEdit), draft));
        assert(!history.CanUndo() && !history.CanRedo());

        const unsigned edits = static_cast<unsigned>(Author::History::Capacity) + 11;
        for (unsigned i = 1; i <= edits; ++i)
        {
            auto change = history.Begin(draft);
            assert(draft.SetParameters(sphere, {0, 0, 0, 4.0 + i}, {}, 0));
            assert(history.Commit(std::move(change), draft));
        }
        unsigned count = 0;
        while (history.Undo(draft))
            ++count;
        assert(count == Author::History::Capacity && draft.Find(sphere)->a[3] == 15);
        count = 0;
        while (history.Redo(draft))
            ++count;
        assert(count == Author::History::Capacity && draft.Find(sphere)->a[3] == 31);
        std::puts("Field graph history: 16 bounded graph-only steps, branch truncation, invalid draft Undo/Redo and stale bake protection");
    }
}

int main()
{
    CheckRoundTrip();
    CheckRejections();
    CheckHistory();
}
