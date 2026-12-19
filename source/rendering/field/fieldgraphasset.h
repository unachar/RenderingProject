#pragma once

#include "fieldgraphauthoring.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace UnifiedField::FieldGraphAsset
{
    namespace Author = FieldGraphAuthoring;
    namespace Graph = FieldGraph;
    inline constexpr std::size_t MaxGraphBytes = 16u * 1024u;

    struct Document
    {
        Author::DraftSnapshot draft;
        Author::BakeSettings bake;
    };

    enum class Status { Ok, FileLimit, UnsupportedVersion, Malformed, InvalidGraph, InvalidBakeSettings };

    struct Result
    {
        Status status = Status::Ok;
        Graph::CompileResult graph;
        bool Succeeded() const noexcept { return status == Status::Ok; }
    };

    namespace Detail
    {
        inline constexpr std::string_view Magic = "RP_FIELD_GRAPH ";
        inline constexpr std::string_view Version = "1";

        inline std::string_view Line(std::string_view& text) noexcept
        {
            const auto end = text.find('\n');
            auto line = text.substr(0, end);
            text.remove_prefix(end == std::string_view::npos ? text.size() : end + 1);
            if (!line.empty() && line.back() == '\r')
                line.remove_suffix(1);
            return line;
        }

        template <class T> bool Number(std::string_view field, T& out) noexcept
        {
            if (field.empty())
                return false;
            const auto end = field.data() + field.size();
            const auto parsed = std::from_chars(field.data(), end, out);
            return parsed.ec == std::errc{} && parsed.ptr == end;
        }

        // Canonical spaces, no comments or blank rows. Accept LF or CRLF.
        template <class... T> bool Record(std::string_view line, std::string_view tag, T&... values) noexcept
        {
            if (!line.starts_with(tag))
                return false;
            line.remove_prefix(tag.size());
            const auto readOne = [&](auto& value) {
                const auto sep = line.find(' ');
                if (!Number(line.substr(0, sep), value))
                    return false;
                line.remove_prefix(sep == std::string_view::npos ? line.size() : sep + 1);
                // This rejects a trailing delimiter even on the final token.
                return sep == std::string_view::npos || !line.empty();
            };
            return (readOne(values) && ...) && line.empty();
        }

        template<class T> bool Append(std::string& text, T value)
        {
            std::array<char, 64> bytes;
            const auto written = std::to_chars(bytes.data(), bytes.data() + bytes.size(), value);
            if (written.ec != std::errc{})
                return false;
            text.push_back(' ');
            text.append(bytes.data(), written.ptr);
            return true;
        }

        template<class... T> bool WriteRecord(std::string& text, std::string_view tag, T... values)
        {
            text.append(tag);
            if (!(Append(text, values) && ...))
                return false;
            text.push_back('\n');
            return true;
        }

        inline constexpr Graph::NodeId Encode(Graph::NodeId id) noexcept { return id == Graph::NoNode ? 0u : id; }
        inline constexpr Graph::NodeId Decode(Graph::NodeId id) noexcept { return id == 0 ? Graph::NoNode : id; }

        inline constexpr bool ValidLinkEncoding(Graph::NodeId id) noexcept
        {
            // Encoded none is exactly zero, not the in-memory marker or a reserved UI integer.
            return id <= Author::MaxCanvasNodeId;
        }
    }

    // v1 is an editable SDF scene-independent graph. No layout, selection, object
    // transforms, compiled bytecode, or mesh data is serialised into this format.
    [[nodiscard]] inline Result Parse(std::string_view text, Document& out) noexcept
    {
        if (text.size() > MaxGraphBytes)
            return {Status::FileLimit, {}};
        auto header = Detail::Line(text);
        if (!header.starts_with(Detail::Magic))
            return {Status::Malformed, {}};
        header.remove_prefix(Detail::Magic.size());
        if (header != Detail::Version)
            return {Status::UnsupportedVersion, {}};

        Document result;
        Graph::NodeId output;
        if (!Detail::Record(Detail::Line(text), "nodes ", result.draft.count) ||
            !Detail::Record(Detail::Line(text), "output ", output) ||
            !Detail::Record(Detail::Line(text), "bake ", result.bake.cells, result.bake.halfExtent))
            return {Status::Malformed, {}};
        if (!Author::ValidBakeSettings(result.bake))
            return {Status::InvalidBakeSettings, {}};
        if (result.draft.count > Graph::MaxProgramNodes)
            return {Status::InvalidGraph, {Graph::CompileStatus::ProgramLimit}};
        if (!Detail::ValidLinkEncoding(output))
            return {Status::InvalidGraph, {Graph::CompileStatus::MissingOutput, output}};
        result.draft.output = Detail::Decode(output);

        for (std::size_t i = 0; i < result.draft.count; ++i)
        {
            auto& node = result.draft.nodes[i];
            Graph::NodeId first, second;
            std::uint32_t opcode;
            if (!Detail::Record(Detail::Line(text), "node ", node.id, opcode, node.material, first, second,
                                node.a[0], node.a[1], node.a[2], node.a[3], node.b[0], node.b[1], node.b[2], node.b[3]))
                return {Status::Malformed, {}};
            if (!Detail::ValidLinkEncoding(first) || !Detail::ValidLinkEncoding(second))
                return {Status::InvalidGraph, {Graph::CompileStatus::MissingInput, node.id,
                                              !Detail::ValidLinkEncoding(first) ? first : second}};
            node.op = static_cast<Graph::Op>(opcode);
            node.first = Detail::Decode(first);
            node.second = Detail::Decode(second);
        }
        if (!text.empty())
            return {Status::Malformed, {}};

        const auto check = Author::Draft::ValidateSnapshot(result.draft);
        if (!check.Succeeded())
            return {Status::InvalidGraph, check};
        out = result;
        return {};
    }

    [[nodiscard]] inline Result Serialize(const Document& doc, std::string& out)
    {
        if (!Author::ValidBakeSettings(doc.bake))
            return {Status::InvalidBakeSettings, {}};
        const auto check = Author::Draft::ValidateSnapshot(doc.draft);
        if (!check.Succeeded())
            return {Status::InvalidGraph, check};
        std::string text(Detail::Magic);
        text.append(Detail::Version).push_back('\n');
        if (!Detail::WriteRecord(text, "nodes", doc.draft.count) ||
            !Detail::WriteRecord(text, "output", Detail::Encode(doc.draft.output)) ||
            !Detail::WriteRecord(text, "bake", doc.bake.cells, doc.bake.halfExtent))
            return {Status::Malformed, {}};
        auto sorted = doc.draft.nodes;
        const auto end = sorted.begin() + static_cast<std::ptrdiff_t>(doc.draft.count);
        std::sort(sorted.begin(), end, [](const auto& a, const auto& b) { return a.id < b.id; });
        for (auto it = sorted.begin(); it != end; ++it)
        {
            const auto& node = *it;
            if (!Detail::WriteRecord(text, "node", node.id, static_cast<std::uint32_t>(node.op), node.material,
                                     Detail::Encode(node.first), Detail::Encode(node.second), node.a[0], node.a[1],
                                     node.a[2], node.a[3], node.b[0], node.b[1], node.b[2], node.b[3]))
                return {Status::Malformed, {}};
        }
        if (text.size() > MaxGraphBytes)
            return {Status::FileLimit, {}};
        out = std::move(text);
        return {};
    }

    [[nodiscard]] inline Result Apply(const Document& doc, Author::Draft& draft, Author::BakeSettings& bake) noexcept
    {
        if (!Author::ValidBakeSettings(doc.bake))
            return {Status::InvalidBakeSettings, {}};
        const auto check = draft.Replace(doc.draft);
        if (!check.Succeeded())
            return {Status::InvalidGraph, check};
        bake = doc.bake;
        return {};
    }
}

namespace UnifiedField::FieldGraphAuthoring
{
    // Graph-local history; no scene selection, entity IDs, mesh data, or graph
    // canvas layout. A gesture can track one token across multiple edit frames.
    class History
    {
      public:
        inline static constexpr std::size_t Capacity = 16;

        class Edit
        {
          public:
            Edit(Edit&&) = default;
            Edit& operator=(Edit&&) = default;
            Edit(const Edit&) = delete;
            Edit& operator=(const Edit&) = delete;

          private:
            friend class History;
            Edit(const History* history, const Draft& draft, std::uint64_t epoch) noexcept
                : m_History(history), m_Draft(&draft), m_Epoch(epoch), m_Revision(draft.Revision()),
                  m_Before(draft.Capture())
            {
            }

            const History* m_History;
            const Draft* m_Draft;
            std::uint64_t m_Epoch;
            std::uint64_t m_Revision;
            DraftSnapshot m_Before;
        };

        [[nodiscard]] Edit Begin(const Draft& draft) const noexcept { return Edit(this, draft, m_Epoch); }

        bool Commit(Edit&& edit, const Draft& draft) noexcept
        {
            if (std::exchange(edit.m_History, nullptr) != this || edit.m_Draft != &draft || edit.m_Epoch != m_Epoch ||
                edit.m_Revision == draft.Revision() || (m_Owner && m_Owner != &draft))
                return false;
            m_Owner = &draft;
            m_Undo.Push(edit.m_Before);
            m_Redo.count = 0;
            ++m_Epoch;
            return true;
        }

        bool CanUndo() const noexcept { return m_Undo.count != 0; }
        bool CanRedo() const noexcept { return m_Redo.count != 0; }

        bool Undo(Draft& draft) noexcept { return Restore(draft, m_Undo, m_Redo); }
        bool Redo(Draft& draft) noexcept { return Restore(draft, m_Redo, m_Undo); }

        void Clear() noexcept
        {
            m_Owner = nullptr;
            m_Undo.count = 0;
            m_Redo.count = 0;
            ++m_Epoch;
        }

      private:
        struct Stack
        {
            std::array<DraftSnapshot, Capacity> values{};
            std::size_t count = 0;

            void Push(const DraftSnapshot& entry) noexcept
            {
                if (count == values.size())
                {
                    // Shift forward from the higher index, discarding only the oldest entry.
                    for (std::size_t i = 1; i < values.size(); ++i)
                        values[i - 1] = values[i];
                    --count;
                }
                values[count++] = entry;
            }
        };

        bool Restore(Draft& draft, Stack& from, Stack& into) noexcept
        {
            if (m_Owner != &draft || !from.count)
                return false;
            into.Push(draft.Capture());
            draft.RestoreCaptured(from.values[--from.count]);
            ++m_Epoch;
            return true;
        }

        const Draft* m_Owner = nullptr;
        std::uint64_t m_Epoch = 0;
        Stack m_Undo;
        Stack m_Redo;
    };
}
