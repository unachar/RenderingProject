#pragma once
// Text operations of the UNA Code Space. Everything here is a pure function of the document, so it can be
// tested without a window. Offsets are UTF-8 bytes; every returned offset is a character boundary.
#include "scripting/unaapi.h"
#include "scripting/unacompiler.h"
#include "unacodespacenavigation.h"
#include <algorithm>
#include <cctype>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Una::CodeSpace
{
    inline constexpr std::string_view kIndent = "    ";

    // Replace [Start, End) with Text, then place the selection. Anchor == Cursor means no selection.
    struct TextChange
    {
        size_t Start = 0;
        size_t End = 0;
        std::string Text;
        size_t Anchor = 0;
        size_t Cursor = 0;

        std::string Apply(const std::string& document) const
        {
            return document.substr(0, Start) + Text + document.substr(End);
        }
    };

    struct Selection
    {
        size_t Anchor = 0;
        size_t Cursor = 0;
        size_t First() const { return (std::min)(Anchor, Cursor); }
        size_t Last() const { return (std::max)(Anchor, Cursor); }
        bool Empty() const { return Anchor == Cursor; }
    };

    inline size_t LineStart(std::string_view text, size_t offset)
    {
        const size_t newline = offset == 0 ? std::string_view::npos : text.rfind('\n', offset - 1);
        return newline == std::string_view::npos ? 0 : newline + 1;
    }

    inline size_t LineEnd(std::string_view text, size_t offset)
    {
        const size_t newline = text.find('\n', offset);
        return newline == std::string_view::npos ? text.size() : newline;
    }

    inline size_t IndentationEnd(std::string_view text, size_t lineStart)
    {
        while (lineStart < text.size() && (text[lineStart] == ' ' || text[lineStart] == '\t'))
        {
            ++lineStart;
        }
        return lineStart;
    }

    // The whole lines that a selection touches. A selection that ends at the start of a line does not include it.
    struct LineRange
    {
        size_t Start = 0;
        size_t End = 0; // Before the final newline
    };
    inline LineRange SelectedLines(std::string_view text, const Selection& selection)
    {
        size_t last = selection.Last();
        if (last > selection.First() && last > 0 && text[last - 1] == '\n')
        {
            --last;
        }
        return {LineStart(text, selection.First()), LineEnd(text, last)};
    }

    namespace Detail
    {
        template <typename Visitor> void ForEachLine(std::string_view text, const LineRange& range, Visitor&& visit)
        {
            size_t start = range.Start;
            while (true)
            {
                const size_t end = (std::min)(LineEnd(text, start), range.End);
                visit(start, end);
                if (end >= range.End)
                {
                    return;
                }
                start = end + 1;
            }
        }

        // Rewrites each selected line and keeps the selection on the same characters.
        template <typename Rewrite>
        TextChange RewriteLines(std::string_view text, const Selection& selection, Rewrite&& rewrite)
        {
            const LineRange range = SelectedLines(text, selection);
            TextChange change{range.Start, range.End, {}, selection.Anchor, selection.Cursor};
            const auto move = [&](size_t original, size_t lineStart, size_t position, std::ptrdiff_t delta,
                                  std::ptrdiff_t shift) -> size_t {
                // Characters after the edit move by delta; characters inside removed text stop at the edit.
                // A selection that starts at the edit grows to include the new text.
                if (original < position || (original == position && !selection.Empty() && original == selection.First()))
                {
                    return original + static_cast<size_t>(shift);
                }
                const auto moved = static_cast<std::ptrdiff_t>(original) + delta;
                return static_cast<size_t>((std::max)(moved, static_cast<std::ptrdiff_t>((std::max)(position, lineStart)))) +
                       static_cast<size_t>(shift);
            };
            std::ptrdiff_t shift = 0;
            ForEachLine(text, range, [&](size_t start, size_t end) {
                size_t position = start; // where the line changed
                const std::string line = rewrite(text.substr(start, end - start), position);
                const auto delta = static_cast<std::ptrdiff_t>(line.size()) - static_cast<std::ptrdiff_t>(end - start);
                for (auto [original, target] : {std::pair{selection.Anchor, &change.Anchor}, std::pair{selection.Cursor, &change.Cursor}})
                {
                    if (original >= start && original <= end)
                    {
                        *target = move(original, start, position, delta, shift);
                    }
                    else if (original > end)
                    {
                        *target = static_cast<size_t>(static_cast<std::ptrdiff_t>(original) + shift + delta);
                    }
                }
                shift += delta;
                change.Text += line;
                if (end < range.End)
                {
                    change.Text += '\n';
                }
            });
            return change;
        }
    }

    inline TextChange IndentLines(std::string_view text, const Selection& selection)
    {
        return Detail::RewriteLines(text, selection, [](std::string_view line, size_t&) {
            return line.empty() ? std::string() : std::string(kIndent) + std::string(line);
        });
    }

    inline TextChange OutdentLines(std::string_view text, const Selection& selection)
    {
        return Detail::RewriteLines(text, selection, [](std::string_view line, size_t&) {
            size_t remove = 0;
            while (remove < kIndent.size() && remove < line.size() && line[remove] == ' ')
            {
                ++remove;
            }
            if (remove == 0 && line.starts_with('\t'))
            {
                remove = 1;
            }
            return std::string(line.substr(remove));
        });
    }

    // Comments all lines at the shallowest indentation, or uncomments when every line is a comment already.
    inline TextChange ToggleLineComment(std::string_view text, const Selection& selection)
    {
        size_t shallowest = std::string_view::npos;
        bool allComments = true;
        Detail::ForEachLine(text, SelectedLines(text, selection), [&](size_t start, size_t end) {
            const size_t content = IndentationEnd(text.substr(0, end), start);
            if (content == end)
            {
                return; // blank line
            }
            shallowest = (std::min)(shallowest, content - start);
            allComments &= text.substr(content, 2) == "//";
        });
        if (shallowest == std::string_view::npos)
        {
            shallowest = 0; // Only blank lines: start a comment at the caret's line.
            allComments = false;
            return Detail::RewriteLines(text, selection, [](std::string_view line, size_t& position) {
                position += line.size();
                return std::string(line) + "// ";
            });
        }
        return Detail::RewriteLines(text, selection, [&](std::string_view line, size_t& position) {
            const size_t content = IndentationEnd(line, 0);
            if (content == line.size())
            {
                return std::string(line);
            }
            if (allComments)
            {
                position += content;
                const size_t remove = line.substr(content).starts_with("// ") ? 3 : 2;
                return std::string(line.substr(0, content)) + std::string(line.substr(content + remove));
            }
            position += shallowest;
            return std::string(line.substr(0, shallowest)) + "// " + std::string(line.substr(shallowest));
        });
    }

    // Copies the selected lines below, or the selected text after itself.
    inline TextChange Duplicate(std::string_view text, const Selection& selection)
    {
        if (!selection.Empty() && text.substr(selection.First(), selection.Last() - selection.First()).find('\n') ==
                                      std::string_view::npos)
        {
            const size_t length = selection.Last() - selection.First();
            return {selection.Last(), selection.Last(), std::string(text.substr(selection.First(), length)),
                    selection.Last(), selection.Last() + length};
        }
        const LineRange range = SelectedLines(text, selection);
        const std::string copy = "\n" + std::string(text.substr(range.Start, range.End - range.Start));
        return {range.End, range.End, copy, selection.Anchor + copy.size(), selection.Cursor + copy.size()};
    }

    inline TextChange DeleteLines(std::string_view text, const Selection& selection)
    {
        const LineRange range = SelectedLines(text, selection);
        const bool last = range.End == text.size();
        const size_t start = last && range.Start > 0 ? range.Start - 1 : range.Start;
        const size_t end = last ? range.End : range.End + 1;
        const size_t cursor = last && range.Start > 0 ? LineStart(text, range.Start - 1) : range.Start;
        return {start, end, {}, cursor, cursor};
    }

    // Swaps the selected lines with the line above or below.
    inline std::optional<TextChange> MoveLines(std::string_view text, const Selection& selection, bool down)
    {
        const LineRange range = SelectedLines(text, selection);
        if (down ? range.End == text.size() : range.Start == 0)
        {
            return std::nullopt;
        }
        const std::string lines(text.substr(range.Start, range.End - range.Start));
        if (down)
        {
            const size_t end = LineEnd(text, range.End + 1);
            const std::string other(text.substr(range.End + 1, end - range.End - 1));
            const size_t shift = other.size() + 1;
            return TextChange{range.Start, end, other + "\n" + lines, selection.Anchor + shift, selection.Cursor + shift};
        }
        const size_t start = LineStart(text, range.Start - 1);
        const std::string other(text.substr(start, range.Start - 1 - start));
        const size_t shift = other.size() + 1;
        return TextChange{start, range.End, lines + "\n" + other, selection.Anchor - shift, selection.Cursor - shift};
    }

    // ------------------------------------------------------------------ typing

    // True inside a string or comment. Works on unfinished lines, where tokens would be misleading.
    inline bool InsideLiteral(std::string_view text, size_t offset)
    {
        bool block = false;
        size_t i = 0;
        while (i < offset)
        {
            if (block)
            {
                const size_t close = text.find("*/", i);
                if (close == std::string_view::npos || close + 2 > offset)
                {
                    return true;
                }
                i = close + 2;
                block = false;
            }
            else if (text.substr(i, 2) == "//")
            {
                const size_t end = LineEnd(text, i);
                if (end >= offset)
                {
                    return true;
                }
                i = end;
            }
            else if (text.substr(i, 2) == "/*")
            {
                block = true;
                i += 2;
            }
            else if (text[i] == '"')
            {
                ++i;
                while (i < text.size() && text[i] != '"' && text[i] != '\n')
                {
                    i += text[i] == '\\' ? 2u : 1u;
                }
                if (i >= offset)
                {
                    return true;
                }
                ++i;
            }
            else
            {
                ++i;
            }
        }
        return block;
    }

    inline char ClosingBracket(char open)
    {
        return open == '(' ? ')' : open == '[' ? ']' : open == '{' ? '}' : open == '"' ? '"' : '\0';
    }

    // Call after one character was typed: text already contains it, just before cursor.
    inline std::optional<TextChange> AfterTyping(std::string_view text, size_t cursor)
    {
        if (cursor == 0 || cursor > text.size())
        {
            return std::nullopt;
        }
        const char typed = text[cursor - 1];
        const char next = cursor < text.size() ? text[cursor] : '\n';
        if (typed == '\n')
        {
            const size_t previousStart = LineStart(text, cursor - 1);
            const size_t previousEnd = cursor - 1;
            const size_t content = (std::min)(IndentationEnd(text, previousStart), previousEnd);
            std::string indent(text.substr(previousStart, content - previousStart));
            size_t last = previousEnd;
            while (last > content && (text[last - 1] == ' ' || text[last - 1] == '\t'))
            {
                --last;
            }
            const bool opens = last > content && (text[last - 1] == '{' || text[last - 1] == '(' || text[last - 1] == '[') &&
                               !InsideLiteral(text, last - 1);
            // Leave any spaces that followed the caret out of the new line.
            size_t after = cursor;
            while (after < text.size() && (text[after] == ' ' || text[after] == '\t'))
            {
                ++after;
            }
            if (opens && after < text.size() && text[after] == ClosingBracket(text[last - 1]))
            {
                const std::string inner = indent + std::string(kIndent);
                return TextChange{cursor, after, inner + "\n" + indent, cursor + inner.size(), cursor + inner.size()};
            }
            if (opens)
            {
                indent += kIndent;
            }
            if (indent.empty())
            {
                return std::nullopt;
            }
            return TextChange{cursor, after, indent, cursor + indent.size(), cursor + indent.size()};
        }

        // A closing brace that is alone on its line lines up with the line of its opening brace.
        if (typed == '}')
        {
            const size_t lineStart = LineStart(text, cursor);
            const size_t content = IndentationEnd(text, lineStart);
            if (content == cursor - 1 && !InsideLiteral(text, cursor - 1))
            {
                int depth = 0;
                for (size_t i = lineStart; i-- > 0;)
                {
                    if ((text[i] == '{' || text[i] == '}') && !InsideLiteral(text, i))
                    {
                        depth += text[i] == '}' ? 1 : -1;
                        if (depth < 0)
                        {
                            const size_t openLine = LineStart(text, i);
                            const std::string indent(text.substr(openLine, IndentationEnd(text, openLine) - openLine));
                            if (indent.size() == content - lineStart)
                            {
                                break;
                            }
                            const size_t caret = lineStart + indent.size() + 1;
                            return TextChange{lineStart, content, indent, caret, caret};
                        }
                    }
                }
            }
        }

        // Typing a closer in front of the same closer steps over it.
        if ((typed == ')' || typed == ']' || typed == '}' || typed == '"') && next == typed)
        {
            const std::string without = std::string(text.substr(0, cursor - 1)) + std::string(text.substr(cursor));
            const char open = typed == ')' ? '(' : typed == ']' ? '[' : typed == '}' ? '{' : '"';
            const bool insideString = InsideLiteral(without, cursor - 1);
            bool balanced = false;
            if (typed == '"')
            {
                // Closing an open string on this line, not starting a new one.
                balanced = insideString && (cursor < 2 || text[cursor - 2] != '\\');
            }
            else if (!insideString)
            {
                int depth = 0;
                for (size_t i = 0; i < without.size(); ++i)
                {
                    if ((without[i] == open || without[i] == typed) && !InsideLiteral(without, i))
                    {
                        depth += without[i] == open ? 1 : -1;
                    }
                }
                balanced = depth <= 0;
            }
            if (balanced)
            {
                return TextChange{cursor, cursor + 1, {}, cursor, cursor};
            }
        }

        const char close = ClosingBracket(typed);
        if (close != '\0' && !InsideLiteral(text, cursor - 1))
        {
            const bool nextIsFree = next == '\n' || next == ' ' || next == '\t' || next == ')' || next == ']' ||
                                    next == '}' || next == ',' || next == ';';
            const bool afterWord = cursor >= 2 && (std::isalnum(static_cast<unsigned char>(text[cursor - 2])) != 0 ||
                                                   text[cursor - 2] == '"');
            if (nextIsFree && !(typed == '"' && afterWord))
            {
                return TextChange{cursor, cursor, std::string(1, close), cursor, cursor};
            }
        }
        return std::nullopt;
    }

    // Call after Backspace removed `removed` in front of cursor.
    inline std::optional<TextChange> AfterBackspace(std::string_view text, size_t cursor, char removed)
    {
        const char close = ClosingBracket(removed);
        if (close != '\0' && cursor < text.size() && text[cursor] == close && !InsideLiteral(text, cursor))
        {
            return TextChange{cursor, cursor + 1, {}, cursor, cursor};
        }
        return std::nullopt;
    }

    // ------------------------------------------------------------------ find and replace

    struct FindOptions
    {
        bool MatchCase = false;
        bool WholeWord = false;
    };

    struct TextRange
    {
        size_t Start = 0;
        size_t Length = 0;
    };

    inline std::vector<TextRange> FindAll(std::string_view text, std::string_view query, const FindOptions& options,
                                          size_t limit = 20000)
    {
        std::vector<TextRange> found;
        if (query.empty())
        {
            return found;
        }
        const auto lower = [](char c) { return static_cast<char>(c >= 'A' && c <= 'Z' ? c + 32 : c); };
        const auto equal = [&](char a, char b) { return options.MatchCase ? a == b : lower(a) == lower(b); };
        const auto wordByte = [&](size_t i) {
            return i < text.size() && (std::isalnum(static_cast<unsigned char>(text[i])) != 0 || text[i] == '_' ||
                                       static_cast<unsigned char>(text[i]) >= 0x80);
        };
        auto begin = text.begin();
        while (found.size() < limit)
        {
            begin = std::search(begin, text.end(), query.begin(), query.end(), equal);
            if (begin == text.end())
            {
                break;
            }
            const auto start = static_cast<size_t>(begin - text.begin());
            const size_t end = start + query.size();
            if (options.WholeWord && ((start > 0 && wordByte(start - 1) && wordByte(start)) || (wordByte(end) && wordByte(end - 1))))
            {
                ++begin;
                continue;
            }
            found.push_back({start, query.size()});
            begin += static_cast<std::ptrdiff_t>(query.size());
        }
        return found;
    }

    // One change that covers every range, so that a single undo restores the document.
    inline std::optional<TextChange> ReplaceRanges(std::string_view text, const std::vector<TextRange>& ranges,
                                                   std::string_view replacement, size_t cursor)
    {
        if (ranges.empty())
        {
            return std::nullopt;
        }
        TextChange change;
        change.Start = ranges.front().Start;
        change.End = ranges.back().Start + ranges.back().Length;
        size_t position = change.Start;
        size_t newCursor = cursor;
        for (const auto& range : ranges)
        {
            change.Text.append(text.substr(position, range.Start - position)).append(replacement);
            position = range.Start + range.Length;
            if (cursor >= position)
            {
                newCursor += replacement.size() - range.Length; // wraps around correctly for shorter text
            }
            else if (cursor > range.Start)
            {
                newCursor = change.Start + change.Text.size();
            }
        }
        change.Anchor = change.Cursor = newCursor;
        return change;
    }

    // ------------------------------------------------------------------ symbols

    // Every use of the variable, function, enum or enum member at the cursor, in document order.
    inline std::vector<TextRange> FindReferences(const SymbolIndex& index, size_t cursor)
    {
        std::vector<TextRange> found;
        const auto use = index.TokenAt(cursor);
        if (!use)
        {
            return found;
        }
        const auto definition = index.Resolve(*use);
        if (!definition)
        {
            return found;
        }
        const auto& tokens = index.Tokens();
        for (size_t i = 0; i < tokens.size(); ++i)
        {
            if (tokens[i].Kind == TokenKind::Identifier && tokens[i].Text == tokens[*use].Text &&
                index.Resolve(i) == definition)
            {
                found.push_back({tokens[i].StartOffset, tokens[i].Length});
            }
        }
        return found;
    }

    inline bool IsIdentifier(std::string_view name)
    {
        return !name.empty() && std::isdigit(static_cast<unsigned char>(name[0])) == 0 &&
               std::all_of(name.begin(), name.end(),
                           [](unsigned char c) { return std::isalnum(c) != 0 || c == '_'; });
    }

    // Empty change and a reason when the symbol cannot be renamed.
    inline std::optional<TextChange> RenameSymbol(const std::string& source, size_t cursor, const std::string& name,
                                                  std::string& reason)
    {
        reason.clear();
        if (!IsIdentifier(name))
        {
            reason = "名前には英数字と _ だけを使い、数字で始めないでください";
            return std::nullopt;
        }
        if (Lexer::IsKeyword(name) || Lexer::IsTypeKeyword(name) || ApiCatalog::IsKnownNamespace(name) ||
            name == "self" || name == "transform" || name == "wait")
        {
            reason = "'" + name + "' は UNA の予約された名前です";
            return std::nullopt;
        }
        const SymbolIndex index(source);
        const auto references = FindReferences(index, cursor);
        if (references.empty())
        {
            reason = "名前を変えられるのは、このファイルで宣言した変数・関数・enum だけです";
            return std::nullopt;
        }
        const std::string old = source.substr(references[0].Start, references[0].Length);
        if (old == name)
        {
            reason = "同じ名前です";
            return std::nullopt;
        }
        auto change = ReplaceRanges(source, references, name, cursor);
        // Renaming must not make a use point at another declaration, or capture an existing use.
        const std::string renamed = change->Apply(source);
        const SymbolIndex after(renamed);
        std::vector<TextRange> expected;
        size_t shift = 0;
        for (const auto& range : references)
        {
            expected.push_back({range.Start + shift, name.size()});
            shift += name.size() - range.Length;
        }
        const auto actual = FindReferences(after, expected[0].Start);
        if (actual.size() != expected.size() ||
            !std::equal(actual.begin(), actual.end(), expected.begin(),
                        [](const TextRange& a, const TextRange& b) { return a.Start == b.Start; }))
        {
            reason = "'" + name + "' はすでに使われていて、変えると別のものを指してしまいます";
            return std::nullopt;
        }
        CompiledProgram program;
        std::vector<Diagnostic> diagnostics;
        if (Compiler::Compile(source, program, diagnostics) && !Compiler::Compile(renamed, program, diagnostics))
        {
            reason = "'" + name + "' に変えるとエラーになります: " + diagnostics[0].Message;
            return std::nullopt;
        }
        return change;
    }

    struct OutlineItem
    {
        enum class Kind : uint8_t
        {
            Function,
            Variable,
            Enum,
        };
        Kind Type = Kind::Variable;
        std::string Name;
        std::string Detail; // "void (float dt)", "float = 5.0f", "Idle, Run"
        int Line = 1;
        size_t Offset = 0;
    };

    inline std::string TokenText(const std::string& source, const std::vector<Token>& tokens, size_t first, size_t last)
    {
        if (first >= last)
        {
            return {};
        }
        std::string text = source.substr(tokens[first].StartOffset,
                                         tokens[last - 1].StartOffset + tokens[last - 1].Length - tokens[first].StartOffset);
        std::replace(text.begin(), text.end(), '\n', ' ');
        const auto doubled = std::unique(text.begin(), text.end(), [](char a, char b) { return a == ' ' && b == ' '; });
        text.erase(doubled, text.end());
        return text;
    }

    inline std::vector<OutlineItem> BuildOutline(const std::string& source, const SymbolIndex& index)
    {
        std::vector<OutlineItem> items;
        const auto& tokens = index.Tokens();
        for (size_t i = 0; i < tokens.size(); ++i)
        {
            if (!index.IsGlobalDeclaration(i))
            {
                continue;
            }
            OutlineItem item;
            item.Name = tokens[i].Text;
            item.Line = tokens[i].Line;
            item.Offset = tokens[i].StartOffset;
            const size_t type = index.TypeTokenOf(i);
            size_t end = i + 1;
            if (tokens[type].Text == "enum")
            {
                item.Type = OutlineItem::Kind::Enum;
                const size_t close = index.ScopeEnd(i + 1);
                item.Detail = TokenText(source, tokens, i + 2, (std::min)(close, tokens.size() - 1));
            }
            else if (tokens[i + 1].Kind == TokenKind::LParen)
            {
                item.Type = OutlineItem::Kind::Function;
                end = (std::min)(index.ScopeEnd(i + 1) + 1, tokens.size() - 1);
                item.Detail = TokenText(source, tokens, type, i) + " " + TokenText(source, tokens, i + 1, end);
            }
            else
            {
                while (end < tokens.size() - 1 && tokens[end].Kind != TokenKind::Semicolon)
                {
                    ++end;
                }
                item.Detail = TokenText(source, tokens, type, i) + " " + TokenText(source, tokens, i + 1, end);
            }
            items.push_back(std::move(item));
        }
        return items;
    }

    // The bracket next to the cursor and its partner. Strings and comments are ignored.
    inline std::optional<std::pair<size_t, size_t>> MatchingBrackets(const std::vector<Token>& tokens, size_t cursor)
    {
        const auto isOpen = [](TokenKind k) {
            return k == TokenKind::LParen || k == TokenKind::LBrace || k == TokenKind::LBracket;
        };
        const auto isClose = [](TokenKind k) {
            return k == TokenKind::RParen || k == TokenKind::RBrace || k == TokenKind::RBracket;
        };
        const auto first = std::lower_bound(tokens.begin(), tokens.end(), cursor == 0 ? 0 : cursor - 1,
                                            [](const Token& t, size_t offset) { return t.StartOffset < offset; });
        for (auto it = first; it != tokens.end() && it->StartOffset <= cursor; ++it)
        {
            const bool open = isOpen(it->Kind);
            if (!open && !isClose(it->Kind))
            {
                continue;
            }
            const TokenKind self = it->Kind;
            const TokenKind other = self == TokenKind::LParen     ? TokenKind::RParen
                                    : self == TokenKind::RParen   ? TokenKind::LParen
                                    : self == TokenKind::LBrace   ? TokenKind::RBrace
                                    : self == TokenKind::RBrace   ? TokenKind::LBrace
                                    : self == TokenKind::LBracket ? TokenKind::RBracket
                                                                  : TokenKind::LBracket;
            int depth = 0;
            auto scan = it;
            while (true)
            {
                depth += scan->Kind == self ? 1 : scan->Kind == other ? -1 : 0;
                if (depth == 0)
                {
                    return std::pair{(std::min)(it->StartOffset, scan->StartOffset),
                                     (std::max)(it->StartOffset, scan->StartOffset)};
                }
                if (open ? scan + 1 == tokens.end() : scan == tokens.begin())
                {
                    break;
                }
                open ? ++scan : --scan;
            }
        }
        return std::nullopt;
    }

    // ------------------------------------------------------------------ signature help and hover

    struct SignatureHelp
    {
        std::vector<std::string> Signatures;
        std::vector<std::string> Descriptions;
        size_t ActiveArgument = 0;
        size_t OpenParen = 0; // byte offset
    };

    // Parameters of "float Math::Sin(float radians)" as ranges inside the signature text.
    inline std::vector<TextRange> SignatureParameters(std::string_view signature)
    {
        std::vector<TextRange> parameters;
        const size_t open = signature.find('(');
        const size_t close = signature.rfind(')');
        if (open == std::string_view::npos || close == std::string_view::npos || close <= open + 1)
        {
            return parameters;
        }
        size_t start = open + 1;
        int depth = 0;
        for (size_t i = start; i <= close; ++i)
        {
            const char c = signature[i];
            if (i == close || (c == ',' && depth == 0))
            {
                const size_t first = signature.find_first_not_of(' ', start);
                parameters.push_back({first, i - first});
                start = i + 1;
            }
            depth += c == '(' || c == '[' ? 1 : c == ')' || c == ']' ? -1 : 0;
        }
        return parameters;
    }

    inline std::optional<SignatureHelp> FindSignature(const std::string& source, const SymbolIndex& index, size_t cursor)
    {
        const auto& tokens = index.Tokens();
        // Walk back to the parenthesis that is still open at the cursor.
        size_t i = static_cast<size_t>(std::lower_bound(tokens.begin(), tokens.end(), cursor,
                                                        [](const Token& t, size_t offset) {
                                                            return t.StartOffset + t.Length <= offset;
                                                        }) -
                                       tokens.begin());
        if (i < tokens.size() && tokens[i].StartOffset < cursor && tokens[i].Kind == TokenKind::StringLiteral)
        {
            return std::nullopt;
        }
        SignatureHelp help;
        int depth = 0;
        while (i-- > 0)
        {
            const TokenKind kind = tokens[i].Kind;
            if (kind == TokenKind::RParen || kind == TokenKind::RBracket)
            {
                ++depth;
            }
            else if (kind == TokenKind::LParen || kind == TokenKind::LBracket)
            {
                if (depth-- > 0)
                {
                    continue;
                }
                if (kind == TokenKind::LBracket)
                {
                    depth = 0;
                    help.ActiveArgument = 0;
                    continue;
                }
                break;
            }
            else if (kind == TokenKind::Comma && depth == 0)
            {
                ++help.ActiveArgument;
            }
            else if (kind == TokenKind::Semicolon || kind == TokenKind::LBrace || kind == TokenKind::RBrace)
            {
                return std::nullopt;
            }
        }
        if (i == SIZE_MAX || i == 0 || tokens[i - 1].Kind != TokenKind::Identifier)
        {
            return std::nullopt;
        }
        help.OpenParen = tokens[i].StartOffset;
        const std::string& name = tokens[i - 1].Text;
        const TokenKind before = i >= 2 ? tokens[i - 2].Kind : TokenKind::EndOfFile;
        if (before == TokenKind::ColonColon && i >= 3)
        {
            for (const auto* function : ApiCatalog::FindStaticFunctions(tokens[i - 3].Text, name))
            {
                help.Signatures.push_back(function->DisplaySignature);
                help.Descriptions.push_back(function->Description);
            }
        }
        else if (before == TokenKind::Dot)
        {
            ValueType receiver = ValueType::Void;
            if (Compiler::InferReceiverTypeBeforeDot(source, tokens[i - 2].StartOffset, receiver))
            {
                for (const auto* method : ApiCatalog::FindMemberMethods(receiver, name))
                {
                    help.Signatures.push_back(method->DisplaySignature);
                    help.Descriptions.push_back(method->Description);
                }
            }
        }
        else if (const auto definition = index.Resolve(i - 1); definition && *definition != i - 1)
        {
            const size_t end = (std::min)(index.ScopeEnd(*definition + 1) + 1, tokens.size() - 1);
            help.Signatures.push_back(TokenText(source, tokens, index.TypeTokenOf(*definition), end));
            help.Descriptions.push_back(index.CommentAbove(source, *definition));
        }
        else if (name == "float2" || name == "float3" || name == "float4")
        {
            static constexpr const char* parts[] = {"float x", "float y", "float z", "float w"};
            std::string signature = name + "(";
            for (int k = 0; k < name[5] - '0'; ++k)
            {
                signature += std::string(k ? ", " : "") + parts[k];
            }
            help.Signatures = {signature + ")", name + "(float value)"};
            help.Descriptions = {"成分を並べてベクトルを作ります", "すべての成分を同じ値にします"};
        }
        else if (name == "wait")
        {
            help.Signatures = {"void wait(float seconds)"};
            help.Descriptions = {"coroutine の中で指定秒数だけ待ちます"};
        }
        if (help.Signatures.empty())
        {
            return std::nullopt;
        }
        return help;
    }

    struct HoverInfo
    {
        std::string Title;
        std::string Description;
        size_t Start = 0;
        size_t Length = 0;
    };

    inline std::optional<HoverInfo> FindHover(const std::string& source, const SymbolIndex& index, size_t offset)
    {
        const auto use = index.TokenAt(offset);
        if (!use)
        {
            return std::nullopt;
        }
        const auto& tokens = index.Tokens();
        const size_t i = *use;
        const std::string& name = tokens[i].Text;
        HoverInfo info{{}, {}, tokens[i].StartOffset, tokens[i].Length};
        const TokenKind before = i > 0 ? tokens[i - 1].Kind : TokenKind::EndOfFile;
        const bool call = tokens[i + 1].Kind == TokenKind::LParen;

        if (const auto definition = index.Resolve(i))
        {
            const size_t declaration = *definition;
            if (const auto member = index.EnumMemberValue(declaration))
            {
                info.Title = member->first + "::" + name + " = " + std::to_string(member->second);
            }
            else if (tokens[index.TypeTokenOf(declaration)].Text == "enum")
            {
                info.Title = "enum " + name;
            }
            else if (tokens[declaration + 1].Kind == TokenKind::LParen)
            {
                const size_t end = (std::min)(index.ScopeEnd(declaration + 1) + 1, tokens.size() - 1);
                info.Title = TokenText(source, tokens, index.TypeTokenOf(declaration), end);
            }
            else
            {
                std::string type = TokenText(source, tokens, index.TypeTokenOf(declaration), declaration);
                ValueType inferred = ValueType::Void;
                if (type == "auto" &&
                    Compiler::InferReceiverTypeBeforeDot(source, tokens[i].StartOffset + tokens[i].Length, inferred))
                {
                    type = GetValueTypeName(inferred);
                }
                info.Title = type + " " + name;
                info.Description = index.IsGlobalDeclaration(declaration) ? "スクリプトの変数" : "ローカル変数";
            }
            if (const auto comment = index.CommentAbove(source, declaration); !comment.empty())
            {
                info.Description = comment;
            }
            return info;
        }
        if (before == TokenKind::ColonColon && i >= 2)
        {
            const std::string& owner = tokens[i - 2].Text;
            if (const auto* constant = ApiCatalog::FindStaticConstant(owner, name))
            {
                info.Title = constant->DisplaySignature;
                info.Description = constant->Description;
                return info;
            }
            const auto functions = ApiCatalog::FindStaticFunctions(owner, name);
            for (const auto* function : functions)
            {
                info.Title += (info.Title.empty() ? "" : "\n") + function->DisplaySignature;
            }
            if (!functions.empty())
            {
                info.Description = functions[0]->Description;
                return info;
            }
        }
        if (before == TokenKind::Dot)
        {
            ValueType receiver = ValueType::Void;
            if (Compiler::InferReceiverTypeBeforeDot(source, tokens[i - 1].StartOffset, receiver))
            {
                if (const auto* field = ApiCatalog::FindMemberField(receiver, name); field && !call)
                {
                    info.Title = std::string(GetValueTypeName(field->FieldType)) + " " + GetValueTypeName(receiver) + "." + name;
                    info.Description = field->Description + (field->IsReadOnly ? "（読み取り専用）" : "");
                    return info;
                }
                const auto methods = ApiCatalog::FindMemberMethods(receiver, name);
                for (const auto* method : methods)
                {
                    info.Title += (info.Title.empty() ? "" : "\n") + method->DisplaySignature;
                }
                if (!methods.empty())
                {
                    info.Description = methods[0]->Description;
                    return info;
                }
            }
            return std::nullopt;
        }
        for (const auto& item : ApiCatalog::GetGlobalCompletions())
        {
            const std::string label = item.Label.substr(0, item.Label.find('<'));
            if (label == name || (item.Kind == CompletionKind::Attribute && item.Label == "@" + name))
            {
                info.Title = item.Detail == "Keyword" || item.Detail == "Type" || item.Detail == "Namespace" ||
                                     item.Detail == "Lifecycle" || item.Detail == "Physics"
                                 ? item.Label
                                 : item.Detail.find(name) != std::string::npos ? item.Detail : item.Detail + " " + item.Label;
                info.Description = item.Description;
                return info;
            }
        }
        return std::nullopt;
    }

    // ------------------------------------------------------------------ formatting

    // Re-indents by nesting, trims trailing spaces and limits blank lines. The tokens never change.
    inline std::string FormatDocument(const std::string& source)
    {
        std::vector<Token> tokens;
        std::vector<Diagnostic> ignored;
        Lexer::Tokenize(source, tokens, ignored, true);

        struct Frame
        {
            TokenKind Open;
            int Indent; // of the lines inside
            bool Switch;
        };
        std::string out;
        out.reserve(source.size() + source.size() / 8);
        std::vector<Frame> frames;
        size_t token = 0;
        size_t lineStart = 0;
        int blank = 0;
        bool continuation = false;  // the previous statement is not finished
        bool headerPending = false; // an if / for without braces: its body is one level deeper
        int bodyIndent = 0;
        while (lineStart <= source.size())
        {
            const size_t lineEnd = LineEnd(source, lineStart);
            size_t contentEnd = lineEnd;
            while (contentEnd > lineStart && (source[contentEnd - 1] == ' ' || source[contentEnd - 1] == '\t' ||
                                              source[contentEnd - 1] == '\r'))
            {
                --contentEnd;
            }
            const size_t content = (std::min)(IndentationEnd(source, lineStart), contentEnd);
            const bool insideToken = token > 0 && tokens[token - 1].StartOffset < lineStart &&
                                     tokens[token - 1].StartOffset + tokens[token - 1].Length > lineStart;
            if (insideToken)
            {
                // The rest of a block comment keeps its own layout.
                out.append(source, lineStart, contentEnd - lineStart);
                blank = 0;
            }
            else if (content == contentEnd)
            {
                ++blank;
            }
            else
            {
                blank = 0;
                const TokenKind first = token < tokens.size() ? tokens[token].Kind : TokenKind::EndOfFile;
                const std::string& word = token < tokens.size() ? tokens[token].Text : std::string();
                const bool closes = first == TokenKind::RBrace || first == TokenKind::RParen || first == TokenKind::RBracket;
                int indent = frames.empty() ? 0 : frames.back().Indent;
                if (closes && !frames.empty())
                {
                    indent = frames.back().Switch ? indent - 2 : indent - 1;
                }
                else if (!frames.empty() && frames.back().Switch && first == TokenKind::Identifier &&
                         (word == "case" || word == "default"))
                {
                    indent -= 1;
                }
                else if (first != TokenKind::LBrace && first != TokenKind::Comment)
                {
                    indent += (headerPending ? bodyIndent : 0) + (continuation ? 1 : 0);
                }
                else if (first == TokenKind::LBrace && headerPending)
                {
                    indent += bodyIndent - 1;
                }
                out.append(static_cast<size_t>((std::max)(indent, 0)) * kIndent.size(), ' ');
                out.append(source, content, contentEnd - content);
            }
            if (content != contentEnd || insideToken || blank <= 1)
            {
                if (lineEnd < source.size())
                {
                    out += '\n';
                }
            }

            // Advance over the tokens that start on this line.
            const Token* lastCode = nullptr;
            const size_t firstOnLine = token;
            while (token < tokens.size() && tokens[token].Kind != TokenKind::EndOfFile && tokens[token].StartOffset < lineEnd)
            {
                const Token& t = tokens[token];
                if (t.Kind == TokenKind::LBrace || t.Kind == TokenKind::LParen || t.Kind == TokenKind::LBracket)
                {
                    // "switch (x) {": contents of cases are two levels deeper than the switch.
                    bool isSwitch = false;
                    if (t.Kind == TokenKind::LBrace)
                    {
                        size_t back = token;
                        int depth = 0;
                        while (back-- > 0)
                        {
                            const TokenKind k = tokens[back].Kind;
                            if (k == TokenKind::Comment)
                            {
                                continue;
                            }
                            depth += k == TokenKind::RParen ? 1 : k == TokenKind::LParen ? -1 : 0;
                            if (depth == 0 && k != TokenKind::LParen)
                            {
                                isSwitch = tokens[back].Text == "switch";
                                break;
                            }
                            if (depth == 0 && back > 0 && tokens[back - 1].Text == "switch")
                            {
                                isSwitch = true;
                                break;
                            }
                            if (depth == 0)
                            {
                                break;
                            }
                        }
                    }
                    int base = frames.empty() ? 0 : frames.back().Indent;
                    if (headerPending)
                    {
                        base += bodyIndent - 1;
                    }
                    // Several brackets opened on one line indent only once.
                    const bool sameLine = !frames.empty() && firstOnLine < token && frames.back().Indent > base - 1 &&
                                          std::any_of(tokens.begin() + static_cast<std::ptrdiff_t>(firstOnLine),
                                                      tokens.begin() + static_cast<std::ptrdiff_t>(token), [&](const Token& p) {
                                                          return p.Kind == frames.back().Open &&
                                                                 (p.Kind == TokenKind::LParen || p.Kind == TokenKind::LBracket);
                                                      });
                    frames.push_back({t.Kind, base + (sameLine && t.Kind != TokenKind::LBrace ? 0 : 1) + (isSwitch ? 1 : 0), isSwitch});
                    if (t.Kind == TokenKind::LBrace)
                    {
                        headerPending = false;
                        bodyIndent = 0;
                    }
                }
                else if ((t.Kind == TokenKind::RBrace || t.Kind == TokenKind::RParen || t.Kind == TokenKind::RBracket) &&
                         !frames.empty())
                {
                    frames.pop_back();
                }
                if (t.Kind != TokenKind::Comment)
                {
                    lastCode = &t;
                }
                ++token;
            }
            if (lastCode)
            {
                const bool inParens = !frames.empty() && frames.back().Open != TokenKind::LBrace;
                const TokenKind k = lastCode->Kind;
                const bool finished = k == TokenKind::Semicolon || k == TokenKind::LBrace || k == TokenKind::RBrace ||
                                      k == TokenKind::Colon || k == TokenKind::Comma;
                // Does this line leave an if / for / while / else without its body?
                bool header = false;
                if (!inParens && !finished && (k == TokenKind::RParen || lastCode->Text == "else" || lastCode->Text == "do"))
                {
                    if (k != TokenKind::RParen)
                    {
                        header = true;
                    }
                    else
                    {
                        int depth = 0;
                        for (size_t back = static_cast<size_t>(lastCode - tokens.data()) + 1; back-- > 0;)
                        {
                            depth += tokens[back].Kind == TokenKind::RParen ? 1 : tokens[back].Kind == TokenKind::LParen ? -1 : 0;
                            if (depth == 0)
                            {
                                const std::string& word = back > 0 ? tokens[back - 1].Text : tokens[back].Text;
                                header = word == "if" || word == "for" || word == "while" || word == "foreach";
                                break;
                            }
                        }
                    }
                }
                const bool attribute = tokens[firstOnLine].Kind == TokenKind::At;
                if (header)
                {
                    headerPending = true;
                    ++bodyIndent;
                    continuation = false;
                }
                else if (finished)
                {
                    headerPending = false;
                    bodyIndent = 0;
                    continuation = false;
                }
                else
                {
                    // A function header is followed by its brace; an attribute by its variable.
                    continuation = !inParens && !attribute && !(k == TokenKind::RParen && frames.empty());
                }
            }
            if (lineEnd >= source.size())
            {
                break;
            }
            lineStart = lineEnd + 1;
        }
        return out;
    }
}
