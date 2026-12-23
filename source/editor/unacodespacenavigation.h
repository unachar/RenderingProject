#pragma once

#include "scripting/unalexer.h"
#include <algorithm>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace Una::CodeSpace
{
    struct DefinitionSpan
    {
        size_t StartOffset = 0;
        size_t Length = 0;

        bool operator==(const DefinitionSpan&) const = default;
    };

    // Scopes and declarations of one document. Uses lexer byte offsets, not display columns or decoded string
    // lengths. Missing closing delimiters extend to EOF so an incomplete function remains navigable.
    class SymbolIndex
    {
      public:
        explicit SymbolIndex(const std::string& source)
        {
            std::vector<Diagnostic> ignored;
            Lexer::Tokenize(source, m_Tokens, ignored, false);
            ExpandInterpolations();
            m_Eof = m_Tokens.size() - 1; // Lexer always appends EndOfFile, even on errors.
            BuildScopes();
            for (size_t i = 0; i + 2 < m_Eof; ++i)
            {
                if (IsWord(i, "enum") && m_Tokens[i + 1].Kind == TokenKind::Identifier)
                {
                    m_Enums.push_back(i + 1);
                }
            }
        }

        const std::vector<Token>& Tokens() const { return m_Tokens; }

        // The identifier at a byte offset. Both "|name" and "name|" count.
        std::optional<size_t> TokenAt(size_t cursor) const
        {
            size_t use = static_cast<size_t>(
                std::partition_point(m_Tokens.begin(), m_Tokens.begin() + static_cast<std::ptrdiff_t>(m_Eof),
                                     [cursor](const Token& t) { return t.StartOffset + t.Length < cursor; }) -
                m_Tokens.begin());
            // An interpolated string spans the tokens of its expressions, which come right after it.
            const size_t first = use;
            for (size_t i = first; i < m_Eof && m_Tokens[i].StartOffset <= cursor; ++i)
            {
                if (m_Tokens[i].Kind == TokenKind::Identifier && m_Tokens[i].StartOffset + m_Tokens[i].Length >= cursor)
                {
                    return i;
                }
            }
            // At a boundary such as "(name", prefer the identifier. Also accept "name|" at its end.
            if (use < m_Eof && m_Tokens[use].Kind != TokenKind::Identifier &&
                m_Tokens[use].StartOffset + m_Tokens[use].Length == cursor)
            {
                ++use;
            }
            if (use >= m_Eof || m_Tokens[use].StartOffset > cursor || m_Tokens[use].Kind != TokenKind::Identifier)
            {
                return std::nullopt;
            }
            return use;
        }

        // Matching close of a brace, parenthesis or case label; EOF if it is missing.
        size_t ScopeEnd(size_t token) const { return m_Scopes[token].End; }

        // "float" of `float x` and `float[] x`. The name itself if it is not preceded by a type.
        size_t TypeTokenOf(size_t name) const
        {
            size_t type = name;
            while (type >= 3 && m_Tokens[type - 1].Kind == TokenKind::RBracket &&
                   m_Tokens[type - 2].Kind == TokenKind::LBracket)
            {
                type -= 2;
            }
            return type >= 1 && m_Tokens[type - 1].Kind == TokenKind::Identifier ? type - 1 : name;
        }

        bool IsGlobalDeclaration(size_t i) const
        {
            return IsDeclaration(i) && m_Scopes[m_Scopes[i].Parent].Global;
        }

        // The declaration that a use refers to, or nothing for keywords, members and undeclared names.
        std::optional<size_t> Resolve(size_t use) const
        {
            const Token& token = m_Tokens[use];
            if (token.Kind != TokenKind::Identifier)
            {
                return std::nullopt;
            }
            const auto& name = token.Text;
            if (EnumOf(use) != m_Eof)
            {
                return use; // a member inside enum { ... }
            }
            const auto previous = use ? m_Tokens[use - 1].Kind : TokenKind::EndOfFile;
            if (previous == TokenKind::ColonColon && use >= 2)
            {
                return FindEnumMember(m_Tokens[use - 2].Text, name);
            }
            if (previous == TokenKind::Dot || previous == TokenKind::ColonColon || previous == TokenKind::At ||
                Lexer::IsKeyword(name) || Lexer::IsTypeKeyword(name))
            {
                return std::nullopt;
            }
            for (const size_t declared : m_Enums)
            {
                // An enum is used as a type, or in front of "::".
                if (m_Tokens[declared].Text == name &&
                    (use == declared || m_Tokens[use + 1].Kind == TokenKind::ColonColon || IsTypeUse(use)))
                {
                    return declared;
                }
            }
            if (m_Tokens[use + 1].Kind == TokenKind::ColonColon)
            {
                return std::nullopt;
            }

            const bool call = m_Tokens[use + 1].Kind == TokenKind::LParen;
            std::optional<size_t> global;
            for (size_t i = m_Eof; i-- > 1;)
            {
                if (m_Tokens[i].Kind != TokenKind::Identifier || m_Tokens[i].Text != name || !IsDeclaration(i))
                    continue;
                const size_t scope = m_Scopes[i].Parent;
                const bool function = m_Tokens[i + 1].Kind == TokenKind::LParen;
                if (function != call)
                    continue;
                if (m_Scopes[scope].Global)
                {
                    global = i; // Functions and globals are registered before compiling bodies.
                    continue;
                }
                if (i > use)
                    continue;
                size_t end = m_Scopes[scope].End;
                if (m_Tokens[scope].Kind == TokenKind::LParen && scope > 0)
                {
                    const auto& header = m_Tokens[scope - 1].Text;
                    if (header == "if" || header == "for" || header == "foreach")
                        end = AfterStatement(scope - 1);
                    else if (end < m_Eof && m_Tokens[end + 1].Kind == TokenKind::LBrace)
                        end = m_Scopes[end + 1].End;
                }
                if (use >= end)
                    continue;
                if (i < use && UsedInOwnInitializer(i, use))
                    continue;
                return i;
            }
            return global;
        }

        // Enum name and value if the token is a member in its declaration.
        std::optional<std::pair<std::string, int32_t>> EnumMemberValue(size_t token) const
        {
            const size_t declared = EnumOf(token);
            if (declared == m_Eof)
            {
                return std::nullopt;
            }
            int32_t next = 0;
            for (size_t i = declared + 2; i <= token; ++i)
            {
                if (m_Tokens[i].Kind == TokenKind::Identifier)
                {
                    if (m_Tokens[i + 1].Kind == TokenKind::Equal)
                    {
                        const bool negative = m_Tokens[i + 2].Kind == TokenKind::Minus;
                        const Token& value = m_Tokens[(std::min)(i + (negative ? 3u : 2u), m_Eof)];
                        next = negative ? -value.IntValue : value.IntValue;
                    }
                    if (i == token)
                    {
                        break;
                    }
                    ++next;
                }
            }
            return std::pair{m_Tokens[declared].Text, next};
        }

        std::vector<std::string> EnumMembers(const std::string& name) const
        {
            std::vector<std::string> members;
            for (const size_t declared : m_Enums)
            {
                if (m_Tokens[declared].Text == name)
                {
                    for (size_t i = declared + 2; i < m_Scopes[declared + 1].End && i < m_Eof; ++i)
                    {
                        if (m_Tokens[i].Kind == TokenKind::Identifier)
                        {
                            members.push_back(m_Tokens[i].Text);
                        }
                    }
                }
            }
            return members;
        }

        std::vector<std::string> EnumNames() const
        {
            std::vector<std::string> names;
            for (const size_t declared : m_Enums)
            {
                names.push_back(m_Tokens[declared].Text);
            }
            return names;
        }

        // The // comment lines directly above a declaration (above its attributes too).
        std::string CommentAbove(const std::string& source, size_t declaration) const
        {
            size_t first = TypeTokenOf(declaration);
            while (first > 0 && m_Tokens[first - 1].Kind != TokenKind::Semicolon &&
                   m_Tokens[first - 1].Kind != TokenKind::RBrace && m_Tokens[first - 1].Kind != TokenKind::LBrace)
            {
                --first;
            }
            std::string text;
            size_t line = source.rfind('\n', m_Tokens[first].StartOffset);
            while (line != std::string::npos && line > 0)
            {
                const size_t start = source.rfind('\n', line - 1);
                const size_t begin = start == std::string::npos ? 0 : start + 1;
                const size_t content = source.find_first_not_of(" \t", begin);
                if (content == std::string::npos || content >= line || source.compare(content, 2, "//") != 0)
                {
                    break;
                }
                size_t body = content + 2;
                while (body < line && (source[body] == ' ' || source[body] == '/'))
                {
                    ++body;
                }
                text = source.substr(body, line - body) + (text.empty() ? "" : "\n") + text;
                line = start;
            }
            return text;
        }

      private:
        struct Scope
        {
            size_t Parent;
            size_t End;
            bool Global;
        };

        std::vector<Token> m_Tokens;
        std::vector<Scope> m_Scopes;
        std::vector<size_t> m_Enums; // name tokens
        size_t m_Eof = 0;

        // Names used inside $"{...}" count as uses. The expressions follow the string as separate tokens.
        void ExpandInterpolations()
        {
            if (std::none_of(m_Tokens.begin(), m_Tokens.end(),
                             [](const Token& t) { return t.Kind == TokenKind::InterpolatedString; }))
            {
                return;
            }
            std::vector<Token> expanded;
            for (auto& token : m_Tokens)
            {
                expanded.push_back(token);
                if (token.Kind != TokenKind::InterpolatedString)
                {
                    continue;
                }
                for (const auto& part : Lexer::FindInterpolations(token.Text))
                {
                    std::vector<Token> inner;
                    std::vector<Diagnostic> ignored;
                    Lexer::Tokenize(token.Text.substr(part.Open + 1, part.ExpressionEnd - part.Open - 1), inner, ignored, false);
                    inner.pop_back(); // EndOfFile
                    for (auto& t : inner)
                    {
                        t.StartOffset += token.StartOffset + 3 + part.Open;
                        t.Column += token.Column + 2 + static_cast<int>(part.Open);
                        t.Line = token.Line;
                        expanded.push_back(std::move(t));
                    }
                }
            }
            m_Tokens = std::move(expanded);
        }

        bool IsWord(size_t i, const char* word) const
        {
            return m_Tokens[i].Kind == TokenKind::Identifier && m_Tokens[i].Text == word;
        }

        bool IsEnumName(const std::string& name) const
        {
            return std::any_of(m_Enums.begin(), m_Enums.end(),
                               [&](size_t declared) { return m_Tokens[declared].Text == name; });
        }

        // `State x`, `State[] x`, `State(` never; `State` followed by a name.
        bool IsTypeUse(size_t i) const
        {
            size_t next = i + 1;
            while (next + 1 < m_Eof && m_Tokens[next].Kind == TokenKind::LBracket &&
                   m_Tokens[next + 1].Kind == TokenKind::RBracket)
            {
                next += 2;
            }
            return m_Tokens[next].Kind == TokenKind::Identifier || (next > i + 1 && m_Tokens[next].Kind == TokenKind::LParen) ||
                   (i > 0 && IsWord(i - 1, "new"));
        }

        // The name token of the enum whose braces contain this member declaration, or EOF.
        size_t EnumOf(size_t token) const
        {
            const size_t scope = m_Scopes[token].Parent;
            if (m_Tokens[token].Kind != TokenKind::Identifier || scope == m_Eof || scope < 2 ||
                m_Tokens[scope].Kind != TokenKind::LBrace || !IsWord(scope - 2, "enum"))
            {
                return m_Eof;
            }
            return scope - 1;
        }

        std::optional<size_t> FindEnumMember(const std::string& enumName, const std::string& member) const
        {
            for (const size_t declared : m_Enums)
            {
                if (m_Tokens[declared].Text != enumName)
                {
                    continue;
                }
                for (size_t i = declared + 2; i < m_Scopes[declared + 1].End && i < m_Eof; ++i)
                {
                    if (m_Tokens[i].Kind == TokenKind::Identifier && m_Tokens[i].Text == member)
                    {
                        return i;
                    }
                }
            }
            return std::nullopt;
        }

        bool IsDeclaration(size_t i) const
        {
            if (i == 0 || i >= m_Eof || m_Tokens[i].Kind != TokenKind::Identifier)
            {
                return false;
            }
            const size_t typeToken = TypeTokenOf(i);
            if (typeToken == i)
            {
                return false;
            }
            const auto& type = m_Tokens[typeToken].Text;
            if (type == "enum")
            {
                return true;
            }
            const size_t scope = m_Scopes[i].Parent;
            const bool function = m_Tokens[i + 1].Kind == TokenKind::LParen;
            if ((function && (!m_Scopes[scope].Global || type == "auto")) ||
                (!function && (type == "void" || type == "coroutine")))
            {
                return false;
            }
            return type == "auto" || type == "coroutine" || Lexer::IsTypeKeyword(type) || IsEnumName(type);
        }

        bool IsCase(size_t i) const { return IsWord(i, "case") || IsWord(i, "default"); }

        // Index nested blocks, parameter lists and switch clauses without compiling or emitting bytecode.
        void BuildScopes()
        {
            m_Scopes.assign(m_Tokens.size(), {m_Eof, m_Eof, false});
            m_Scopes[m_Eof].Global = true;
            size_t parent = m_Eof;
            bool wrapper = false;
            const auto close = [&](size_t end) {
                m_Scopes[parent].End = end;
                parent = m_Scopes[parent].Parent;
            };
            for (size_t i = 0; i < m_Eof; ++i)
            {
                const auto& t = m_Tokens[i];
                if ((IsCase(i) || t.Kind == TokenKind::RBrace) && IsCase(parent))
                    close(i);
                m_Scopes[i].Parent = parent;
                if (m_Scopes[parent].Global && t.Kind == TokenKind::Identifier && (t.Text == "class" || t.Text == "struct"))
                    wrapper = true;
                if (t.Kind == TokenKind::LBrace || t.Kind == TokenKind::LParen || IsCase(i))
                {
                    // UNA class/struct wrappers are optional; members have script-wide visibility.
                    m_Scopes[i].Global = wrapper && t.Kind == TokenKind::LBrace;
                    wrapper = false;
                    parent = i;
                }
                else if ((t.Kind == TokenKind::RBrace && m_Tokens[parent].Kind == TokenKind::LBrace) ||
                         (t.Kind == TokenKind::RParen && m_Tokens[parent].Kind == TokenKind::LParen))
                    close(i);
            }
        }

        // A for/if binding includes its whole statement, even unbraced bodies and dangling else clauses.
        size_t AfterStatement(size_t i) const
        {
            size_t pendingIfs = 0;
            while (i < m_Eof)
            {
                const auto& t = m_Tokens[i];
                if (t.Kind == TokenKind::RBrace)
                    return i;
                if (t.Kind == TokenKind::Identifier && t.Text == "if")
                    ++pendingIfs;
                if (t.Kind == TokenKind::LParen || t.Kind == TokenKind::LBrace)
                    i = m_Scopes[i].End;
                ++i;
                if (t.Kind == TokenKind::LBrace || t.Kind == TokenKind::Semicolon)
                {
                    if (!pendingIfs || i >= m_Eof || !IsWord(i, "else"))
                        break;
                    --pendingIfs;
                    ++i;
                }
            }
            return i;
        }

        // The emitter evaluates the RHS before declaring the new local: int x = x + 1; for (int v : v)
        bool UsedInOwnInitializer(size_t declaration, size_t use) const
        {
            const Token& after = m_Tokens[declaration + 1];
            const bool foreach = after.Kind == TokenKind::Colon || IsWord(declaration + 1, "in");
            if (after.Kind != TokenKind::Equal && !foreach)
            {
                return false;
            }
            size_t j = declaration + 2;
            while (j < use && m_Tokens[j].Kind != TokenKind::Semicolon && m_Tokens[j].Kind != TokenKind::RParen)
                j = m_Tokens[j].Kind == TokenKind::LParen ? m_Scopes[j].End + 1 : j + 1;
            return j >= use;
        }
    };

    // On-demand F12 analysis.
    inline bool FindDefinition(const std::string& source, size_t cursorByteOffset, DefinitionSpan& out)
    {
        out = {};
        if (cursorByteOffset > source.size())
            return false;
        const SymbolIndex index(source);
        const auto use = index.TokenAt(cursorByteOffset);
        const auto definition = use ? index.Resolve(*use) : std::nullopt;
        if (!definition)
            return false;
        out = {index.Tokens()[*definition].StartOffset, index.Tokens()[*definition].Length};
        return true;
    }
}
