#pragma once

#include "scripting/unacompiler.h"
#include "unacodespacenavigation.h"
#include <algorithm>
#include <cctype>
#include <string_view>
#include <utility>

namespace Una::CodeSpace
{
    // Lexer tokens are disjoint and ordered. Include a comment spanning the top of the viewport.
    inline size_t FirstTokenAtOrAfter(const std::vector<Token>& tokens, size_t byte)
    {
        const auto first = std::partition_point(tokens.begin(), tokens.end(), [byte](const Token& token) {
            return token.StartOffset + token.Length <= byte;
        });
        return static_cast<size_t>(first - tokens.begin());
    }

    class CompletionList
    {
      public:
        size_t ReplaceStart = 0;
        size_t ReplaceEnd = 0;

        bool empty() const { return m_Matches.empty(); }
        size_t size() const { return m_Matches.size(); }
        const CompletionItem& operator[](size_t i) const { return m_Items[m_Matches[i].Index]; }

        // Preserve arguments and template delimiters when completing inside an existing expression.
        std::string Insertion(size_t i, std::string_view text) const
        {
            const auto& item = (*this)[i];
            const auto suffix = text.substr(ReplaceEnd);
            if ((suffix.starts_with('(') && (item.Kind == CompletionKind::Function || item.Kind == CompletionKind::Method)) ||
                (suffix.starts_with('>') && item.Kind == CompletionKind::Component) ||
                (suffix.starts_with("::") && item.Kind == CompletionKind::Namespace))
            {
                return item.Label;
            }
            if (suffix.starts_with('<') && item.InsertText.ends_with('<'))
            {
                return item.InsertText.substr(0, item.InsertText.size() - 1);
            }
            if (m_Context.ends_with("void ") && item.InsertText.starts_with("void "))
            {
                return item.InsertText.substr(5);
            }
            return item.InsertText;
        }

        void Update(const std::string& text, size_t cursor, const std::vector<Token>& tokens, bool force)
        {
            m_Matches.clear();
            cursor = std::min(cursor, text.size());
            ReplaceStart = ReplaceEnd = cursor;
            if (cursor && IsLiteralOrComment(tokens, cursor, force))
            {
                return;
            }

            const size_t start = WordStart(text, cursor);
            const std::string_view before(text.data(), start);
            const bool attribute = before.ends_with('@');
            if (!force && start == cursor && !attribute && !before.ends_with("::") &&
                !before.ends_with('<') && !before.ends_with('.'))
            {
                return;
            }

            // Both compiler helpers inspect only the text *before* the current identifier.
            // Compare actual bytes, not just offsets: a paste or undo can change a declaration in place.
            if (!m_Valid || m_Context != before)
            {
                BuildPool(text, before, tokens);
                m_Context = before;
                m_Valid = true;
            }

            ReplaceStart = attribute ? start - 1 : start;
            while (ReplaceEnd < text.size() && IsIdentChar(text[ReplaceEnd]))
            {
                ++ReplaceEnd;
            }
            const std::string_view query(text.data() + ReplaceStart, cursor - ReplaceStart);
            bool needsSort = false;
            for (size_t i = 0; i < m_Items.size(); ++i)
            {
                const auto& item = m_Items[i];
                if (!force && item.Label == query && item.InsertText == query && ReplaceEnd == cursor)
                {
                    continue;
                }
                const int rank = MatchRank(item.Label, query);
                if (rank >= 0)
                {
                    // A better textual match always wins. Break ties by expected type, then script scope.
                    const int context = i < m_SymbolTypes.size()
                        ? (m_Expected != ValueType::Void && m_SymbolTypes[i] == m_Expected ? 0 : 1)
                        : 2;
                    const int score = rank * 3 + context;
                    // Ties already have increasing indices; only a drop in score can break order.
                    if (!needsSort && !m_Matches.empty() && m_Matches.back().Rank > score)
                    {
                        needsSort = true;
                    }
                    m_Matches.push_back({i, score});
                }
            }
            if (needsSort)
            {
                std::sort(m_Matches.begin(), m_Matches.end(), [](const Match& a, const Match& b) {
                    return a.Rank != b.Rank ? a.Rank < b.Rank : a.Index < b.Index;
                });
            }
        }

      private:
        struct Match
        {
            size_t Index;
            int Rank;
        };

        bool m_Valid = false;
        std::string m_Context;
        std::vector<CompletionItem> m_Items;
        std::vector<ValueType> m_SymbolTypes;
        ValueType m_Expected = ValueType::Void;
        std::vector<Match> m_Matches;

        static bool IsIdentChar(char c)
        {
            return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_';
        }

        static size_t WordStart(std::string_view text, size_t end)
        {
            while (end && IsIdentChar(text[end - 1]))
            {
                --end;
            }
            return end;
        }

        static bool IsLiteralOrComment(const std::vector<Token>& tokens, size_t cursor, bool force)
        {
            const size_t index = FirstTokenAtOrAfter(tokens, cursor - 1);
            if (index == tokens.size() || tokens[index].StartOffset >= cursor)
            {
                return false;
            }
            const auto& token = tokens[index];
            if (token.Kind == TokenKind::Comment)
            {
                return token.StartOffset + token.Length != cursor || token.Length < 4 ||
                       !token.Text.starts_with("/*") || !token.Text.ends_with("*/");
            }
            return (token.Kind == TokenKind::StringLiteral && !force) ||
                   token.Kind == TokenKind::IntLiteral || token.Kind == TokenKind::FloatLiteral;
        }

        static int MatchRank(std::string_view label, std::string_view query)
        {
            if (query.size() > label.size())
            {
                return -1;
            }
            if (label == query)
            {
                return 0;
            }
            auto equal = [](unsigned char a, unsigned char b) { return std::tolower(a) == std::tolower(b); };
            if (std::equal(query.begin(), query.end(), label.begin(), equal))
            {
                return label.size() == query.size() ? 1 : 2;
            }
            // "gdt" -> GetDeltaTime, "ms" -> move_speed. Avoid single-letter acronym noise.
            if (query.size() >= 2)
            {
                size_t matched = 0;
                for (size_t i = 0; i < label.size(); ++i)
                {
                    if (i == 0 || label[i - 1] == '_' || std::isupper(static_cast<unsigned char>(label[i])))
                    {
                        if (!equal(label[i], query[matched]))
                        {
                            break;
                        }
                        if (++matched == query.size())
                        {
                            return 3;
                        }
                    }
                }
            }
            const auto found = std::search(label.begin(), label.end(), query.begin(), query.end(), equal);
            return found != label.end() ? 4 : -1;
        }

        void BuildPool(const std::string& text, std::string_view before, const std::vector<Token>& tokens)
        {
            m_Items.clear();
            m_SymbolTypes.clear();
            m_Expected = ValueType::Void;
            if (before.ends_with('@'))
            {
                for (const auto& item : ApiCatalog::GetGlobalCompletions())
                {
                    if (item.Kind == CompletionKind::Attribute)
                    {
                        m_Items.push_back(item);
                    }
                }
            }
            else if (before.ends_with("::"))
            {
                const size_t end = before.size() - 2;
                const size_t start = WordStart(before, end);
                const std::string owner = text.substr(start, end - start);
                m_Items = ApiCatalog::GetNamespaceCompletions(owner);
                if (m_Items.empty())
                {
                    for (const auto& member : SymbolIndex(text).EnumMembers(owner))
                    {
                        m_Items.push_back({CompletionKind::Constant, member, member, owner + "::" + member, "enum の項目"});
                    }
                }
            }
            else if (before.ends_with('<'))
            {
                const size_t end = before.size() - 1;
                const size_t start = WordStart(before, end);
                const auto fn = before.substr(start, end - start);
                if (fn == "GetComponent" || fn == "HasComponent" || fn == "AddComponent")
                {
                    m_Items = ApiCatalog::GetComponentTypeCompletions();
                    for (auto& item : m_Items)
                    {
                        item.InsertText = item.Label + ">()";
                    }
                }
            }
            else if (before.ends_with('.'))
            {
                ValueType receiver = ValueType::Void;
                if (Compiler::InferReceiverTypeBeforeDot(text, before.size() - 1, receiver))
                {
                    m_Items = ApiCatalog::GetMemberCompletions(receiver);
                }
            }
            else
            {
                std::vector<EditorSymbolInfo> symbols;
                Compiler::CollectVisibleSymbols(text, before.size(), symbols);
                // Only infer simple assignments: "float3 pos = ..." or "pos = ...", not member writes.
                std::string_view target;
                bool declaring = false;
                const size_t i = static_cast<size_t>(std::lower_bound(tokens.begin(), tokens.end(), before.size(),
                    [](const Token& t, size_t offset) { return t.StartOffset < offset; }) - tokens.begin());
                if (i >= 2 && tokens[i - 1].Kind == TokenKind::Equal && tokens[i - 2].Kind == TokenKind::Identifier &&
                    (i < 3 || tokens[i - 3].Kind != TokenKind::Dot))
                {
                    target = tokens[i - 2].Text;
                    declaring = i >= 3 && (tokens[i - 3].Text == "auto" || Lexer::IsTypeKeyword(tokens[i - 3].Text));
                }
                for (auto& sym : symbols)
                {
                    if (!sym.IsFunction && sym.Name == target)
                    {
                        m_Expected = sym.Type;
                        if (declaring)
                        {
                            continue; // Do not suggest the variable being initialized.
                        }
                    }
                    m_SymbolTypes.push_back(sym.Type);
                    // Build the insertion before transferring the local symbol's name to its label.
                    auto insertion = sym.IsFunction ? sym.Name + "(" : sym.Name;
                    m_Items.push_back({sym.IsFunction ? CompletionKind::Function : CompletionKind::Variable,
                                       std::move(sym.Name), std::move(insertion), sym.Signature,
                                       sym.IsFunction ? "スクリプト内ユーザー定義関数" : "スクリプト内宣言済み変数"});
                }
                for (const auto& name : SymbolIndex(text).EnumNames())
                {
                    m_Items.push_back({CompletionKind::Type, name, name, "enum " + name, "スクリプト内で定義した enum"});
                }
                const auto& globals = ApiCatalog::GetGlobalCompletions();
                m_Items.insert(m_Items.end(), globals.begin(), globals.end());
            }
        }
    };
}
