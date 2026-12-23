#include "pch.h"
#include "unalanguagefeatures.h"

#include "unaapi.h"
#include "unacompiler.h"
#include "unalexer.h"

#include <cctype>
#include <limits>
#include <ranges>
#include <unordered_set>

namespace UnaLanguage
{
    namespace
    {
        constexpr size_t kNoOffset = (std::numeric_limits<size_t>::max)();

        // LSP の CompletionItemKind / SymbolKind / DiagnosticSeverity の値
        namespace LspCompletionKind
        {
            constexpr int Method = 2;
            constexpr int Function = 3;
            constexpr int Field = 5;
            constexpr int Variable = 6;
            constexpr int Class = 7;
            constexpr int Module = 9;
            constexpr int Property = 10;
            constexpr int Keyword = 14;
            constexpr int Constant = 21;
            constexpr int Struct = 22;
        }

        namespace LspSymbolKind
        {
            constexpr int Enum = 10;
            constexpr int Function = 12;
            constexpr int Variable = 13;
        }

        constexpr int kSeverityError = 1;
        constexpr int kSeverityWarning = 2;

        bool IsIdentChar(char ch)
        {
            const unsigned char byte = static_cast<unsigned char>(ch);
            return std::isalnum(byte) != 0 || byte == '_';
        }

        // UTF-8 の先頭バイトから、その文字のバイト数を返す
        size_t Utf8SequenceLength(unsigned char leadByte)
        {
            if (leadByte < 0x80)
            {
                return 1;
            }
            if ((leadByte >> 5) == 0x6)
            {
                return 2;
            }
            if ((leadByte >> 4) == 0xE)
            {
                return 3;
            }
            if ((leadByte >> 3) == 0x1E)
            {
                return 4;
            }
            return 1; // 不正なバイトは 1 文字として進める
        }

        size_t Utf16UnitsOf(size_t utf8Length)
        {
            // 4 バイトの文字（U+10000 以上）だけが UTF-16 で 2 単位になる
            return utf8Length == 4 ? 2 : 1;
        }

        std::vector<Una::Token> Tokenize(const std::string& text, bool includeComments)
        {
            std::vector<Una::Token> tokens;
            std::vector<Una::Diagnostic> ignored;
            Una::Lexer::Tokenize(text, tokens, ignored, includeComments);
            // 末尾の EndOfFile は扱いにくいので取り除く
            while (!tokens.empty() && tokens.back().Kind == Una::TokenKind::EndOfFile)
            {
                tokens.pop_back();
            }
            return tokens;
        }

        Json::Value MakePosition(Position position)
        {
            Json::Value value = Json::Value::MakeObject();
            value.Set("line", position.Line);
            value.Set("character", position.Character);
            return value;
        }

        Json::Value MakeRange(const TextDocument& document, size_t startOffset, size_t endOffset)
        {
            Json::Value range = Json::Value::MakeObject();
            range.Set("start", MakePosition(document.ToPosition(startOffset)));
            range.Set("end", MakePosition(document.ToPosition(endOffset)));
            return range;
        }

        Json::Value MakeMarkdown(const std::string& signature, const std::string& description)
        {
            std::string markdown;
            if (!signature.empty())
            {
                markdown += "```una\n" + signature + "\n```";
            }
            if (!description.empty())
            {
                if (!markdown.empty())
                {
                    markdown += "\n\n";
                }
                markdown += description;
            }
            Json::Value content = Json::Value::MakeObject();
            content.Set("kind", "markdown");
            content.Set("value", markdown);
            return content;
        }

        // ---------------------------------------------------------------------
        // カーソル位置の単語
        // ---------------------------------------------------------------------
        struct WordSpan
        {
            size_t Start = 0;
            size_t End = 0;
            std::string Text;
        };

        bool FindWordAt(const std::string& text, size_t offset, WordSpan& outWord)
        {
            size_t start = (std::min)(offset, text.size());
            size_t end = start;
            while (start > 0 && IsIdentChar(text[start - 1]))
            {
                --start;
            }
            while (end < text.size() && IsIdentChar(text[end]))
            {
                ++end;
            }
            if (start == end)
            {
                return false;
            }
            outWord.Start = start;
            outWord.End = end;
            outWord.Text = text.substr(start, end - start);
            return true;
        }

        bool IsInsideCommentOrString(const std::string& text, size_t offset)
        {
            for (const auto& token : Tokenize(text, true))
            {
                const size_t tokenEnd = token.StartOffset + token.Length;
                if (token.StartOffset >= offset)
                {
                    break;
                }
                if (token.Kind == Una::TokenKind::StringLiteral && offset < tokenEnd)
                {
                    return true;
                }
                if (token.Kind == Una::TokenKind::Comment)
                {
                    // 行コメントは行末（改行の直前）にカーソルがあっても内側とみなす
                    const bool isLineComment = token.Text.rfind("//", 0) == 0;
                    if (offset < tokenEnd || (isLineComment && offset == tokenEnd))
                    {
                        return true;
                    }
                }
            }
            return false;
        }

        bool IsComponentQuery(const std::string& name)
        {
            return name == "GetComponent" || name == "HasComponent" || name == "AddComponent";
        }

        // Physics は型名にも名前空間にもなる。宣言とコンポーネント照会は字句で見分け、
        // 同名の変数にホバー・定義ジャンプしない。空白とコメント、型の別名にも対応する。
        struct ComponentReference
        {
            Una::ValueType Type = Una::ValueType::Void;
            std::string Argument; // 照会関数の場合だけ、ソースに書かれた型名を保持
            bool IsMember = false;
        };

        ComponentReference FindComponentReference(const std::string& text, const WordSpan& word)
        {
            Una::ValueType type = Una::ValueType::Void;
            const bool query = IsComponentQuery(word.Text);
            if (!query && !Una::TryParseComponentType(word.Text, type))
            {
                return {};
            }

            const auto tokens = Tokenize(text, false);
            const auto use = std::ranges::lower_bound(tokens, word.Start, {}, &Una::Token::StartOffset);
            if (use == tokens.end() || use->StartOffset != word.Start || use->Kind != Una::TokenKind::Identifier)
            {
                return {};
            }

            using Kind = Una::TokenKind;
            size_t i = static_cast<size_t>(use - tokens.begin());
            if (!query)
            {
                if (i + 1 < tokens.size() && tokens[i + 1].Kind == Kind::Identifier)
                {
                    return {type, {}, false}; // 型名 変数名 / 関数名 / 引数名
                }
                if (i < 2 || tokens[i - 2].Kind != Kind::Identifier || !IsComponentQuery(tokens[i - 2].Text))
                {
                    return {};
                }
                i -= 2;
            }

            if (i + 4 >= tokens.size() || tokens[i + 1].Kind != Kind::Less ||
                tokens[i + 2].Kind != Kind::Identifier || tokens[i + 3].Kind != Kind::Greater ||
                tokens[i + 4].Kind != Kind::LParen || !Una::TryParseComponentType(tokens[i + 2].Text, type))
            {
                return {};
            }
            return {type, query ? tokens[i + 2].Text : std::string{},
                    query && i > 0 && tokens[i - 1].Kind == Kind::Dot};
        }

        std::string IdentifierBefore(const std::string& text, size_t endOffset)
        {
            size_t start = endOffset;
            while (start > 0 && IsIdentChar(text[start - 1]))
            {
                --start;
            }
            return text.substr(start, endOffset - start);
        }

        // ---------------------------------------------------------------------
        // スクリプト内の宣言（変数・関数・引数）を集める
        // 定義へ移動・アウトライン・ユーザー関数の引数ヒントで使う。
        // ---------------------------------------------------------------------
        struct Declaration
        {
            std::string Name;
            bool IsFunction = false;
            bool IsEnum = false;
            size_t DeclarationStart = 0; // 型名の位置
            size_t NameStart = 0;
            size_t NameEnd = 0;
            size_t ScopeEnd = kNoOffset; // この宣言が見える範囲の終わり
            size_t BodyEnd = kNoOffset;  // 関数本体の閉じ括弧の直後
            int BraceDepth = 0;
            std::string Signature;
            std::vector<std::string> Parameters;
        };

        bool IsDeclarationTypeName(const std::string& name)
        {
            Una::ValueType ignored = Una::ValueType::Void;
            return name == "auto" || name == "void" || name == "coroutine" || Una::TryParseValueType(name, ignored);
        }

        std::string JoinTokenTexts(const std::vector<Una::Token>& tokens, size_t begin, size_t end)
        {
            std::string joined;
            for (size_t i = begin; i < end; ++i)
            {
                const auto kind = tokens[i].Kind;
                if (!joined.empty() && kind != Una::TokenKind::LBracket && kind != Una::TokenKind::RBracket)
                {
                    joined.push_back(' ');
                }
                joined += tokens[i].Text;
            }
            return joined;
        }

        // tokens[openParen] の '(' に対応する ')' の位置を返す（無ければ tokens.size()）
        size_t FindMatchingParen(const std::vector<Una::Token>& tokens, size_t openParen)
        {
            int depth = 0;
            for (size_t i = openParen; i < tokens.size(); ++i)
            {
                if (tokens[i].Kind == Una::TokenKind::LParen)
                {
                    ++depth;
                }
                else if (tokens[i].Kind == Una::TokenKind::RParen && --depth == 0)
                {
                    return i;
                }
            }
            return tokens.size();
        }

        std::vector<std::string> CollectParameterTexts(const std::vector<Una::Token>& tokens, size_t openParen,
                                                       size_t closeParen)
        {
            std::vector<std::string> parameters;
            size_t partStart = openParen + 1;
            int depth = 0;
            for (size_t i = openParen + 1; i <= closeParen && i < tokens.size(); ++i)
            {
                const auto kind = tokens[i].Kind;
                if (kind == Una::TokenKind::LParen)
                {
                    ++depth;
                }
                else if (kind == Una::TokenKind::RParen && depth > 0)
                {
                    --depth;
                }
                else if ((kind == Una::TokenKind::Comma && depth == 0) || i == closeParen)
                {
                    if (i > partStart)
                    {
                        parameters.push_back(JoinTokenTexts(tokens, partStart, i));
                    }
                    partStart = i + 1;
                }
            }
            return parameters;
        }

        std::string JoinParameters(const std::vector<std::string>& parameters)
        {
            std::string joined;
            for (const auto& parameter : parameters)
            {
                if (!joined.empty())
                {
                    joined += ", ";
                }
                joined += parameter;
            }
            return joined;
        }

        std::vector<Declaration> CollectDeclarations(const std::string& text, const WordSpan* lookup = nullptr)
        {
            const std::vector<Una::Token> tokens = Tokenize(text, false);
            const auto isWord = [&](size_t index, const char* word) {
                return index < tokens.size() && tokens[index].Kind == Una::TokenKind::Identifier && tokens[index].Text == word;
            };
            std::unordered_set<std::string> enums;
            for (size_t i = 0; i + 1 < tokens.size(); ++i)
            {
                if (isWord(i, "enum") && tokens[i + 1].Kind == Una::TokenKind::Identifier)
                {
                    enums.insert(tokens[i + 1].Text);
                }
            }
            bool lookupCall = false;
            if (lookup)
            {
                // 同名の関数と変数は別物。空白やコメントを挟んだ呼び出しも字句で判定する。
                const auto use = std::ranges::lower_bound(tokens, lookup->Start, {}, &Una::Token::StartOffset);
                if (use == tokens.end() || use->StartOffset != lookup->Start || use->Kind != Una::TokenKind::Identifier)
                {
                    return {}; // 文字列・コメント内の単語は参照ではない
                }
                const auto prev = use == tokens.begin() ? Una::TokenKind::EndOfFile : (use - 1)->Kind;
                const auto next = use + 1 == tokens.end() ? Una::TokenKind::EndOfFile : (use + 1)->Kind;
                if (prev == Una::TokenKind::Dot || prev == Una::TokenKind::ColonColon ||
                    prev == Una::TokenKind::At ||
                    (next == Una::TokenKind::ColonColon && !enums.contains(lookup->Text)))
                {
                    return {};
                }
                lookupCall = next == Una::TokenKind::LParen;
            }

            std::vector<Declaration> declarations;
            size_t resolvedPrefix = 0;
            int braceDepth = 0;
            int parenDepth = 0;
            int currentFunction = -1; // 本体を読んでいる最中の関数

            for (size_t i = 0; i < tokens.size(); ++i)
            {
                const Una::Token& token = tokens[i];
                // ParseProgram と同じく class / struct は任意の外枠。メンバーはファイル全体で見える。
                if (braceDepth == 0 && parenDepth == 0 && token.Kind == Una::TokenKind::Identifier &&
                    (token.Text == "class" || token.Text == "struct"))
                {
                    size_t open = i + 1;
                    if (open < tokens.size() && tokens[open].Kind == Una::TokenKind::Identifier)
                    {
                        ++open;
                    }
                    if (open < tokens.size() && tokens[open].Kind == Una::TokenKind::Colon)
                    {
                        while (open < tokens.size() && tokens[open].Kind != Una::TokenKind::LBrace &&
                               tokens[open].Kind != Una::TokenKind::RBrace && tokens[open].Kind != Una::TokenKind::Semicolon)
                        {
                            ++open;
                        }
                    }
                    if (open < tokens.size() && tokens[open].Kind == Una::TokenKind::LBrace)
                    {
                        if (lookup && token.StartOffset <= lookup->Start && lookup->Start < tokens[open].StartOffset)
                        {
                            return {}; // クラス名・継承節は同名の変数を参照しない
                        }
                        i = open;
                        continue;
                    }
                }
                // 列挙型はファイル全体で見える。中身の名前は宣言として扱わない
                if (braceDepth == 0 && parenDepth == 0 && isWord(i, "enum") && i + 1 < tokens.size() &&
                    enums.contains(tokens[i + 1].Text))
                {
                    const Una::Token& name = tokens[i + 1];
                    size_t end = i + 2;
                    while (end < tokens.size() && tokens[end].Kind != Una::TokenKind::RBrace &&
                           tokens[end].Kind != Una::TokenKind::Semicolon)
                    {
                        ++end;
                    }
                    if (!lookup || name.Text == lookup->Text)
                    {
                        Declaration declaration{};
                        declaration.Name = name.Text;
                        declaration.IsEnum = true;
                        declaration.DeclarationStart = token.StartOffset;
                        declaration.NameStart = name.StartOffset;
                        declaration.NameEnd = name.StartOffset + name.Length;
                        declaration.ScopeEnd = text.size();
                        declaration.BodyEnd = end < tokens.size() ? tokens[end].StartOffset + 1 : text.size();
                        declaration.Signature = "enum " + name.Text;
                        declarations.push_back(std::move(declaration));
                    }
                    i = end;
                    continue;
                }
                switch (token.Kind)
                {
                    case Una::TokenKind::LBrace:
                        ++braceDepth;
                        continue;
                    case Una::TokenKind::RBrace:
                        if (braceDepth == 0)
                        {
                            continue; // class / struct の終端
                        }
                        // この括弧で閉じるスコープの宣言は、ここまで見える
                        if (lookup)
                        {
                            // Declarations are append-only and a resolved ScopeEnd never changes.
                            // Skip only that prefix here; even a global in it still participates in lookup.
                            while (resolvedPrefix < declarations.size() &&
                                   declarations[resolvedPrefix].ScopeEnd != kNoOffset)
                            {
                                ++resolvedPrefix;
                            }
                            for (auto& declaration : declarations | std::views::drop(resolvedPrefix))
                            {
                                if (declaration.BraceDepth == braceDepth && declaration.ScopeEnd == kNoOffset)
                                {
                                    declaration.ScopeEnd = token.StartOffset;
                                }
                            }
                        }
                        --braceDepth;
                        if (braceDepth == 0 && currentFunction >= 0)
                        {
                            declarations[static_cast<size_t>(currentFunction)].BodyEnd = token.StartOffset + 1;
                            currentFunction = -1;
                        }
                        continue;
                    case Una::TokenKind::LParen:
                        ++parenDepth;
                        continue;
                    case Una::TokenKind::RParen:
                        parenDepth = (std::max)(0, parenDepth - 1);
                        continue;
                    default:
                        break;
                }

                // Outlines and signature help only consume top-level declarations. Keep tracking
                // delimiters above for function ranges, but don't build local or parameter records.
                if (!lookup && (braceDepth != 0 || parenDepth != 0))
                {
                    continue;
                }

                // 「型名 名前」「型名[] 名前」の並びだけを宣言として扱う（Input::Foo や a.b は対象外）
                const bool array = i + 2 < tokens.size() && tokens[i + 1].Kind == Una::TokenKind::LBracket &&
                                   tokens[i + 2].Kind == Una::TokenKind::RBracket;
                const size_t nameIndex = i + (array ? 3 : 1);
                const std::string typeName = token.Text + (array ? "[]" : "");
                if (token.Kind != Una::TokenKind::Identifier || nameIndex >= tokens.size() ||
                    tokens[nameIndex].Kind != Una::TokenKind::Identifier ||
                    !(IsDeclarationTypeName(token.Text) || enums.contains(token.Text)))
                {
                    continue;
                }
                if (i > 0 && (tokens[i - 1].Kind == Una::TokenKind::Dot ||
                              tokens[i - 1].Kind == Una::TokenKind::ColonColon))
                {
                    continue;
                }

                const Una::Token& nameToken = tokens[nameIndex];
                const bool hasNext = nameIndex + 1 < tokens.size();
                const Una::TokenKind nextKind = hasNext ? tokens[nameIndex + 1].Kind : Una::TokenKind::EndOfFile;

                const bool isFunction = nextKind == Una::TokenKind::LParen && braceDepth == 0 && parenDepth == 0;
                if (lookup && (nameToken.Text != lookup->Text || isFunction != lookupCall))
                {
                    i = nameIndex;
                    continue;
                }

                Declaration declaration{};
                declaration.Name = nameToken.Text;
                declaration.DeclarationStart = token.StartOffset;
                declaration.NameStart = nameToken.StartOffset;
                declaration.NameEnd = nameToken.StartOffset + nameToken.Length;

                if (isFunction)
                {
                    const size_t closeParen = FindMatchingParen(tokens, nameIndex + 1);
                    declaration.IsFunction = true;
                    declaration.BraceDepth = 0;
                    declaration.ScopeEnd = text.size();
                    declaration.Parameters = CollectParameterTexts(tokens, nameIndex + 1, closeParen);
                    declaration.Signature =
                        typeName + " " + nameToken.Text + "(" + JoinParameters(declaration.Parameters) + ")";
                    currentFunction = static_cast<int>(declarations.size());
                    declarations.push_back(std::move(declaration));
                    i = nameIndex;
                    continue;
                }

                // foreach (float v in values) と for (float v : values) の変数も含む
                const bool looksLikeVariable = nextKind == Una::TokenKind::Equal ||
                                               nextKind == Una::TokenKind::Colon || isWord(nameIndex + 1, "in") ||
                                               nextKind == Una::TokenKind::Semicolon ||
                                               nextKind == Una::TokenKind::Comma ||
                                               nextKind == Una::TokenKind::RParen || !hasNext;
                if (!looksLikeVariable || token.Text == "coroutine")
                {
                    continue;
                }

                // 関数の引数（括弧の中）は、その関数本体のスコープに属する
                declaration.BraceDepth = parenDepth > 0 ? braceDepth + 1 : braceDepth;
                declaration.ScopeEnd = declaration.BraceDepth == 0 ? text.size() : kNoOffset;
                declaration.Signature = typeName + " " + nameToken.Text;
                declarations.push_back(std::move(declaration));
                i = nameIndex;
            }

            // 閉じていないスコープ（入力途中）は末尾まで見えるものとする
            for (auto& declaration : declarations)
            {
                if (declaration.ScopeEnd == kNoOffset)
                {
                    declaration.ScopeEnd = text.size();
                }
            }
            return declarations;
        }

        // offset の位置から見える、name の宣言のうち最も内側（最も後ろ）のもの
        const Declaration* FindVisibleDeclaration(const std::vector<Declaration>& declarations,
                                                  const std::string& name, size_t offset)
        {
            const Declaration* nearestBefore = nullptr;
            const Declaration* declaredLater = nullptr;
            for (const auto& declaration : declarations)
            {
                if (declaration.Name != name || offset > declaration.ScopeEnd)
                {
                    continue;
                }
                if (declaration.NameStart <= offset)
                {
                    if (nearestBefore == nullptr || declaration.NameStart > nearestBefore->NameStart)
                    {
                        nearestBefore = &declaration;
                    }
                }
                else if (declaredLater == nullptr && (declaration.IsFunction || declaration.BraceDepth == 0))
                {
                    // 関数とグローバル変数は、後ろで宣言されていてもファイル全体から見える
                    declaredLater = &declaration;
                }
            }
            return nearestBefore != nullptr ? nearestBefore : declaredLater;
        }

        // ---------------------------------------------------------------------
        // 補完
        // ---------------------------------------------------------------------
        int ToLspCompletionKind(Una::CompletionKind kind)
        {
            switch (kind)
            {
                case Una::CompletionKind::Keyword:
                    return LspCompletionKind::Keyword;
                case Una::CompletionKind::Type:
                    return LspCompletionKind::Struct;
                case Una::CompletionKind::Component:
                    return LspCompletionKind::Class;
                case Una::CompletionKind::Namespace:
                    return LspCompletionKind::Module;
                case Una::CompletionKind::Function:
                    return LspCompletionKind::Function;
                case Una::CompletionKind::Method:
                    return LspCompletionKind::Method;
                case Una::CompletionKind::Field:
                    return LspCompletionKind::Field;
                case Una::CompletionKind::Constant:
                    return LspCompletionKind::Constant;
                case Una::CompletionKind::Variable:
                    return LspCompletionKind::Variable;
                case Una::CompletionKind::Attribute:
                    return LspCompletionKind::Property;
            }
            return LspCompletionKind::Keyword;
        }

        // "GetComponent<T>" → "GetComponent"、"@editable" → "@editable"
        std::string MakeFilterText(const std::string& label)
        {
            const size_t templateStart = label.find('<');
            return templateStart == std::string::npos ? label : label.substr(0, templateStart);
        }

        enum class CompletionContext
        {
            None,
            Attribute,
            NamespaceMember,
            ComponentTemplateArgument,
            ObjectMember,
            General,
        };

        void AppendUserSymbols(const std::string& text, size_t wordStart, std::vector<Una::CompletionItem>& pool)
        {
            std::vector<Una::EditorSymbolInfo> symbols;
            Una::Compiler::CollectVisibleSymbols(text, wordStart, symbols);
            for (const auto& symbol : symbols)
            {
                Una::CompletionItem item{};
                item.Kind = symbol.IsFunction ? Una::CompletionKind::Function : Una::CompletionKind::Variable;
                item.Label = symbol.Name;
                item.InsertText = symbol.IsFunction ? (symbol.Name + "(") : symbol.Name;
                item.Detail = symbol.Signature;
                item.Description = symbol.IsFunction ? "スクリプト内ユーザー定義関数" : "スクリプト内宣言済み変数";
                pool.push_back(std::move(item));
            }
        }

        // ---------------------------------------------------------------------
        // 引数ヒント
        // ---------------------------------------------------------------------
        struct SignatureCandidate
        {
            std::string Label;
            std::string Description;
            std::vector<std::string> Parameters;
        };

        // "float Math::Min(float a, float b)" → {"float a", "float b"}
        std::vector<std::string> ParametersFromDisplaySignature(const std::string& signature)
        {
            std::vector<std::string> parameters;
            const size_t open = signature.find('(');
            const size_t close = signature.rfind(')');
            if (open == std::string::npos || close == std::string::npos || close <= open + 1)
            {
                return parameters;
            }
            const std::string inner = signature.substr(open + 1, close - open - 1);
            size_t partStart = 0;
            for (size_t i = 0; i <= inner.size(); ++i)
            {
                if (i == inner.size() || inner[i] == ',')
                {
                    std::string part = inner.substr(partStart, i - partStart);
                    const size_t first = part.find_first_not_of(' ');
                    const size_t last = part.find_last_not_of(' ');
                    if (first != std::string::npos)
                    {
                        parameters.push_back(part.substr(first, last - first + 1));
                    }
                    partStart = i + 1;
                }
            }
            return parameters;
        }

        std::vector<SignatureCandidate> FindCallSignatures(const std::string& text,
                                                           const std::vector<Una::Token>& tokens,
                                                           size_t openParenIndex)
        {
            std::vector<SignatureCandidate> candidates;
            if (openParenIndex == 0 || tokens[openParenIndex - 1].Kind != Una::TokenKind::Identifier)
            {
                return candidates;
            }
            const std::string& callee = tokens[openParenIndex - 1].Text;
            const bool hasQualifier = openParenIndex >= 3;
            const Una::TokenKind qualifierKind =
                hasQualifier ? tokens[openParenIndex - 2].Kind : Una::TokenKind::EndOfFile;

            // Namespace::Function(
            if (qualifierKind == Una::TokenKind::ColonColon)
            {
                const std::string& namespaceName = tokens[openParenIndex - 3].Text;
                for (const auto* function : Una::ApiCatalog::FindStaticFunctions(namespaceName, callee))
                {
                    candidates.push_back({function->DisplaySignature, function->Description,
                                          ParametersFromDisplaySignature(function->DisplaySignature)});
                }
                return candidates;
            }

            // receiver.Method(
            if (qualifierKind == Una::TokenKind::Dot)
            {
                Una::ValueType receiverType = Una::ValueType::Void;
                if (Una::Compiler::InferReceiverTypeBeforeDot(text, tokens[openParenIndex - 2].StartOffset,
                                                              receiverType))
                {
                    for (const auto* method : Una::ApiCatalog::FindMemberMethods(receiverType, callee))
                    {
                        candidates.push_back({method->DisplaySignature, method->Description,
                                              ParametersFromDisplaySignature(method->DisplaySignature)});
                    }
                }
                return candidates;
            }

            // ベクトルのコンストラクター
            if (callee == "float2")
            {
                candidates.push_back({"float2(float x, float y)", "2次元ベクトルを作ります", {"float x", "float y"}});
                return candidates;
            }
            if (callee == "float3")
            {
                candidates.push_back(
                    {"float3(float x, float y, float z)", "3次元ベクトルを作ります", {"float x", "float y", "float z"}});
                return candidates;
            }
            if (callee == "float4")
            {
                candidates.push_back({"float4(float x, float y, float z, float w)",
                                      "4次元ベクトルを作ります",
                                      {"float x", "float y", "float z", "float w"}});
                return candidates;
            }

            // スクリプト内で定義した関数
            for (const auto& declaration : CollectDeclarations(text))
            {
                if (declaration.IsFunction && declaration.Name == callee)
                {
                    candidates.push_back(
                        {declaration.Signature, "スクリプト内ユーザー定義関数", declaration.Parameters});
                }
            }
            return candidates;
        }

        // ---------------------------------------------------------------------
        // ホバー
        // ---------------------------------------------------------------------
        const Una::CompletionItem* FindGlobalItem(const std::string& label)
        {
            for (const auto& item : Una::ApiCatalog::GetGlobalCompletions())
            {
                if (item.Label == label || MakeFilterText(item.Label) == label)
                {
                    return &item;
                }
            }
            return nullptr;
        }

        Json::Value MakeHover(const TextDocument& document, const WordSpan& word, const std::string& signature,
                              const std::string& description)
        {
            Json::Value hover = Json::Value::MakeObject();
            hover.Set("contents", MakeMarkdown(signature, description));
            hover.Set("range", MakeRange(document, word.Start, word.End));
            return hover;
        }
    } // namespace

    // =========================================================================
    // TextDocument
    // =========================================================================
    TextDocument::TextDocument(std::string text) : m_Text(std::move(text))
    {
        m_LineStarts.push_back(0);
        for (size_t i = 0; i < m_Text.size(); ++i)
        {
            if (m_Text[i] == '\n')
            {
                m_LineStarts.push_back(i + 1);
            }
        }
    }

    size_t TextDocument::ToByteOffset(Position position) const
    {
        if (position.Line < 0)
        {
            return 0;
        }
        if (static_cast<size_t>(position.Line) >= m_LineStarts.size())
        {
            return m_Text.size();
        }

        const size_t lineIndex = static_cast<size_t>(position.Line);
        const size_t lineEnd = lineIndex + 1 < m_LineStarts.size() ? m_LineStarts[lineIndex + 1] - 1 : m_Text.size();
        size_t offset = m_LineStarts[lineIndex];
        int utf16Units = 0;
        while (offset < lineEnd && utf16Units < position.Character)
        {
            const size_t length = Utf8SequenceLength(static_cast<unsigned char>(m_Text[offset]));
            utf16Units += static_cast<int>(Utf16UnitsOf(length));
            offset += length;
        }
        return (std::min)(offset, lineEnd);
    }

    Position TextDocument::ToPosition(size_t byteOffset) const
    {
        byteOffset = (std::min)(byteOffset, m_Text.size());
        const auto next = std::upper_bound(m_LineStarts.begin(), m_LineStarts.end(), byteOffset);
        const size_t lineIndex = static_cast<size_t>(std::distance(m_LineStarts.begin(), next)) - 1;

        Position position{};
        position.Line = static_cast<int>(lineIndex);
        size_t offset = m_LineStarts[lineIndex];
        while (offset < byteOffset)
        {
            const size_t length = Utf8SequenceLength(static_cast<unsigned char>(m_Text[offset]));
            position.Character += static_cast<int>(Utf16UnitsOf(length));
            offset += length;
        }
        return position;
    }

    size_t TextDocument::CompilerLocationToByteOffset(int line, int byteColumn) const
    {
        const size_t lineIndex = static_cast<size_t>((std::max)(line, 1) - 1);
        if (lineIndex >= m_LineStarts.size())
        {
            return m_Text.size();
        }
        return (std::min)(m_LineStarts[lineIndex] + static_cast<size_t>((std::max)(byteColumn, 1) - 1), m_Text.size());
    }

    // =========================================================================
    // エラー・警告（textDocument/publishDiagnostics）
    // =========================================================================
    Json::Value BuildDiagnostics(const TextDocument& document)
    {
        const std::string& text = document.Text();
        Una::CompiledProgram program;
        std::vector<Una::Diagnostic> diagnostics;
        Una::Compiler::Compile(text, program, diagnostics);

        Json::Value result = Json::Value::MakeArray();
        if (diagnostics.empty())
        {
            // 再字句解析は不要。以前の診断を消すため、空配列はそのまま通知する。
            return result;
        }

        const std::vector<Una::Token> tokens = Tokenize(text, false);
        for (const auto& diagnostic : diagnostics)
        {
            const size_t start = document.CompilerLocationToByteOffset(diagnostic.Line, diagnostic.Column);

            // 診断位置のトークン全体に波線を引く。ファイル末尾なら直前のトークンに付ける
            size_t rangeStart = start;
            size_t rangeEnd = start;
            // トークンは出現順。字句エラーで抜けた位置では次のトークンを使わない。
            const auto token = std::ranges::lower_bound(tokens, start, {}, &Una::Token::StartOffset);
            if (token != tokens.end() && token->StartOffset == start)
            {
                rangeEnd = start + token->Length;
            }
            if (rangeEnd == rangeStart)
            {
                if (start >= text.size() && !tokens.empty())
                {
                    rangeStart = tokens.back().StartOffset;
                    rangeEnd = rangeStart + tokens.back().Length;
                }
                else
                {
                    rangeEnd = (std::min)(text.size(), start + 1);
                }
            }

            Json::Value item = Json::Value::MakeObject();
            item.Set("range", MakeRange(document, rangeStart, rangeEnd));
            item.Set("severity", diagnostic.IsWarning ? kSeverityWarning : kSeverityError);
            item.Set("source", "UNA");
            item.Set("message", diagnostic.Message);
            result.Push(std::move(item));
        }
        return result;
    }

    // =========================================================================
    // 補完（textDocument/completion）
    // エンジン内 UNA Code Space の補完と同じ文脈判定を使う。
    // =========================================================================
    Json::Value BuildCompletion(const TextDocument& document, Position position, const std::string& triggerCharacter)
    {
        const std::string& text = document.Text();
        const size_t cursor = document.ToByteOffset(position);

        Json::Value result = Json::Value::MakeObject();
        result.Set("isIncomplete", false);
        Json::Value items = Json::Value::MakeArray();

        if (IsInsideCommentOrString(text, cursor))
        {
            result.Set("items", std::move(items));
            return result;
        }

        size_t wordStart = cursor;
        while (wordStart > 0 && IsIdentChar(text[wordStart - 1]))
        {
            --wordStart;
        }

        CompletionContext context = CompletionContext::None;
        size_t replaceStart = wordStart;
        std::vector<Una::CompletionItem> pool;

        if (wordStart > 0 && text[wordStart - 1] == '@')
        {
            context = CompletionContext::Attribute;
            replaceStart = wordStart - 1;
            for (const auto& item : Una::ApiCatalog::GetGlobalCompletions())
            {
                if (item.Kind == Una::CompletionKind::Attribute)
                {
                    pool.push_back(item);
                }
            }
        }
        else if (wordStart >= 2 && text[wordStart - 1] == ':' && text[wordStart - 2] == ':')
        {
            const std::string namespaceName = IdentifierBefore(text, wordStart - 2);
            if (Una::ApiCatalog::IsKnownNamespace(namespaceName))
            {
                context = CompletionContext::NamespaceMember;
                pool = Una::ApiCatalog::GetNamespaceCompletions(namespaceName);
            }
        }
        else if (wordStart > 0 && text[wordStart - 1] == '<')
        {
            const std::string functionName = IdentifierBefore(text, wordStart - 1);
            if (IsComponentQuery(functionName))
            {
                context = CompletionContext::ComponentTemplateArgument;
                for (auto component : Una::ApiCatalog::GetComponentTypeCompletions())
                {
                    component.InsertText = component.Label + ">()";
                    pool.push_back(std::move(component));
                }
            }
        }
        else if (wordStart > 0 && text[wordStart - 1] == '.')
        {
            Una::ValueType receiverType = Una::ValueType::Void;
            if (Una::Compiler::InferReceiverTypeBeforeDot(text, wordStart - 1, receiverType))
            {
                context = CompletionContext::ObjectMember;
                pool = Una::ApiCatalog::GetMemberCompletions(receiverType);
            }
        }
        else
        {
            // 記号で起動された補完（"1." や "a < b" など）では一般候補を出さない
            const bool triggeredBySymbol = !triggerCharacter.empty();
            if (!triggeredBySymbol)
            {
                context = CompletionContext::General;
                pool = Una::ApiCatalog::GetGlobalCompletions();
                AppendUserSymbols(text, wordStart, pool);
            }
        }

        if (context == CompletionContext::None)
        {
            result.Set("items", std::move(items));
            return result;
        }

        const Json::Value replaceRange = MakeRange(document, replaceStart, cursor);
        int order = 0;
        for (const auto& candidate : pool)
        {
            Json::Value textEdit = Json::Value::MakeObject();
            textEdit.Set("range", replaceRange);
            textEdit.Set("newText", candidate.InsertText.empty() ? candidate.Label : candidate.InsertText);

            char sortKey[16];
            std::snprintf(sortKey, sizeof(sortKey), "%05d", order++);

            Json::Value item = Json::Value::MakeObject();
            item.Set("label", candidate.Label);
            item.Set("kind", ToLspCompletionKind(candidate.Kind));
            item.Set("detail", candidate.Detail);
            item.Set("documentation", MakeMarkdown("", candidate.Description));
            item.Set("filterText", MakeFilterText(candidate.Label));
            item.Set("sortText", std::string(sortKey));
            item.Set("textEdit", std::move(textEdit));
            items.Push(std::move(item));
        }
        result.Set("items", std::move(items));
        return result;
    }

    // =========================================================================
    // ホバー（textDocument/hover）
    // =========================================================================
    Json::Value BuildHover(const TextDocument& document, Position position)
    {
        const std::string& text = document.Text();
        const size_t cursor = document.ToByteOffset(position);

        WordSpan word;
        if (!FindWordAt(text, cursor, word) || IsInsideCommentOrString(text, word.Start + 1))
        {
            return Json::Value();
        }

        const auto component = FindComponentReference(text, word);
        if (component.Type != Una::ValueType::Void)
        {
            const std::string type = Una::GetValueTypeName(component.Type);
            const bool query = !component.Argument.empty();
            const std::string label = query ? word.Text + "<T>" : type;
            static const auto methods = Una::ApiCatalog::GetMemberCompletions(Una::ValueType::Entity);
            const auto& items = component.IsMember ? methods : Una::ApiCatalog::GetGlobalCompletions();
            for (const auto& item : items)
            {
                if (item.Label != label || (!query && item.Kind != Una::CompletionKind::Component))
                {
                    continue;
                }
                if (!query)
                {
                    return MakeHover(document, word, item.Detail + " " + item.Label, item.Description);
                }
                const std::string result = word.Text == "HasComponent" ? "bool" : type;
                const std::string owner = component.IsMember ? " Entity::" : " ";
                return MakeHover(document, word, result + owner + word.Text + "<" + component.Argument + ">()",
                                 item.Description);
            }
        }

        // Namespace::Name
        if (word.Start >= 2 && text[word.Start - 1] == ':' && text[word.Start - 2] == ':')
        {
            const std::string namespaceName = IdentifierBefore(text, word.Start - 2);
            if (const auto* constant = Una::ApiCatalog::FindStaticConstant(namespaceName, word.Text))
            {
                return MakeHover(document, word, constant->DisplaySignature, constant->Description);
            }
            const auto functions = Una::ApiCatalog::FindStaticFunctions(namespaceName, word.Text);
            if (!functions.empty())
            {
                std::string signatures;
                for (const auto* function : functions)
                {
                    signatures += (signatures.empty() ? "" : "\n") + function->DisplaySignature;
                }
                return MakeHover(document, word, signatures, functions.front()->Description);
            }
            return Json::Value();
        }

        // receiver.Member
        if (word.Start >= 1 && text[word.Start - 1] == '.')
        {
            Una::ValueType receiverType = Una::ValueType::Void;
            if (!Una::Compiler::InferReceiverTypeBeforeDot(text, word.Start - 1, receiverType))
            {
                return Json::Value();
            }
            if (const auto* field = Una::ApiCatalog::FindMemberField(receiverType, word.Text))
            {
                std::string signature = std::string(Una::GetValueTypeName(field->FieldType)) + " " +
                                        Una::GetValueTypeName(receiverType) + "." + field->FieldName;
                if (field->IsReadOnly)
                {
                    signature += "  // 読み取り専用";
                }
                return MakeHover(document, word, signature, field->Description);
            }
            const auto methods = Una::ApiCatalog::FindMemberMethods(receiverType, word.Text);
            if (!methods.empty())
            {
                return MakeHover(document, word, methods.front()->DisplaySignature, methods.front()->Description);
            }
            return Json::Value();
        }

        // @attribute
        if (word.Start >= 1 && text[word.Start - 1] == '@')
        {
            if (const auto* item = FindGlobalItem("@" + word.Text))
            {
                return MakeHover(document, word, item->Label, item->Description);
            }
            return Json::Value();
        }

        // スクリプト内の変数・関数
        const std::vector<Declaration> declarations = CollectDeclarations(text, &word);
        if (const Declaration* declaration = FindVisibleDeclaration(declarations, word.Text, word.Start))
        {
            const char* description = declaration->IsFunction ? "スクリプト内ユーザー定義関数"
                                      : declaration->BraceDepth == 0 ? "スクリプトのグローバル変数"
                                                                     : "ローカル変数";
            return MakeHover(document, word, declaration->Signature, description);
        }

        // キーワード・型・名前空間・コンポーネント・組み込み変数
        if (const auto* item = FindGlobalItem(word.Text))
        {
            return MakeHover(document, word, item->Detail == item->Label ? item->Label : item->Detail + " " + item->Label,
                             item->Description);
        }
        return Json::Value();
    }

    // =========================================================================
    // 引数ヒント（textDocument/signatureHelp）
    // =========================================================================
    Json::Value BuildSignatureHelp(const TextDocument& document, Position position)
    {
        const std::string& text = document.Text();
        const size_t cursor = document.ToByteOffset(position);
        if (IsInsideCommentOrString(text, cursor))
        {
            return Json::Value();
        }

        // カーソルより前のトークンを後ろから見て、閉じていない '(' を探す
        const std::vector<Una::Token> tokens = Tokenize(text.substr(0, cursor), false);
        int depth = 0;
        int activeParameter = 0;
        size_t openParenIndex = tokens.size();
        for (size_t i = tokens.size(); i-- > 0;)
        {
            const Una::TokenKind kind = tokens[i].Kind;
            if (kind == Una::TokenKind::RParen)
            {
                ++depth;
            }
            else if (kind == Una::TokenKind::LParen)
            {
                if (depth == 0)
                {
                    openParenIndex = i;
                    break;
                }
                --depth;
            }
            else if (kind == Una::TokenKind::Comma && depth == 0)
            {
                ++activeParameter;
            }
            else if ((kind == Una::TokenKind::Semicolon || kind == Una::TokenKind::LBrace ||
                      kind == Una::TokenKind::RBrace) &&
                     depth == 0)
            {
                return Json::Value();
            }
        }
        if (openParenIndex == tokens.size())
        {
            return Json::Value();
        }

        const std::vector<SignatureCandidate> candidates = FindCallSignatures(text, tokens, openParenIndex);
        if (candidates.empty())
        {
            return Json::Value();
        }

        Json::Value signatures = Json::Value::MakeArray();
        int activeSignature = 0;
        bool activeSignatureChosen = false;
        for (size_t i = 0; i < candidates.size(); ++i)
        {
            const SignatureCandidate& candidate = candidates[i];
            Json::Value parameters = Json::Value::MakeArray();
            for (const auto& parameter : candidate.Parameters)
            {
                Json::Value parameterInfo = Json::Value::MakeObject();
                parameterInfo.Set("label", parameter);
                parameters.Push(std::move(parameterInfo));
            }

            Json::Value signature = Json::Value::MakeObject();
            signature.Set("label", candidate.Label);
            signature.Set("documentation", MakeMarkdown("", candidate.Description));
            signature.Set("parameters", std::move(parameters));
            signatures.Push(std::move(signature));

            // 入力中の引数の数を受け付けるオーバーロードを優先して選ぶ
            if (!activeSignatureChosen && static_cast<int>(candidate.Parameters.size()) > activeParameter)
            {
                activeSignature = static_cast<int>(i);
                activeSignatureChosen = true;
            }
        }

        Json::Value result = Json::Value::MakeObject();
        result.Set("signatures", std::move(signatures));
        result.Set("activeSignature", activeSignature);
        result.Set("activeParameter", activeParameter);
        return result;
    }

    // =========================================================================
    // 定義へ移動（textDocument/definition）
    // =========================================================================
    Json::Value BuildDefinition(const TextDocument& document, Position position, const std::string& uri)
    {
        const std::string& text = document.Text();
        WordSpan word;
        if (!FindWordAt(text, document.ToByteOffset(position), word))
        {
            return Json::Value();
        }
        // メンバーや名前空間の関数はエンジン側の組み込みなので、移動先はない
        if ((word.Start >= 1 && (text[word.Start - 1] == '.' || text[word.Start - 1] == ':')) ||
            FindComponentReference(text, word).Type != Una::ValueType::Void)
        {
            return Json::Value();
        }

        const std::vector<Declaration> declarations = CollectDeclarations(text, &word);
        const Declaration* declaration = FindVisibleDeclaration(declarations, word.Text, word.Start);
        if (declaration == nullptr)
        {
            return Json::Value();
        }

        Json::Value location = Json::Value::MakeObject();
        location.Set("uri", uri);
        location.Set("range", MakeRange(document, declaration->NameStart, declaration->NameEnd));
        return location;
    }

    // =========================================================================
    // アウトライン（textDocument/documentSymbol）
    // =========================================================================
    Json::Value BuildDocumentSymbols(const TextDocument& document)
    {
        Json::Value symbols = Json::Value::MakeArray();
        for (const auto& declaration : CollectDeclarations(document.Text()))
        {
            if (!declaration.IsFunction && declaration.BraceDepth != 0)
            {
                continue; // ローカル変数・引数はアウトラインに出さない
            }

            const size_t rangeEnd = declaration.BodyEnd != kNoOffset ? declaration.BodyEnd : declaration.NameEnd;
            Json::Value symbol = Json::Value::MakeObject();
            symbol.Set("name", declaration.Name);
            symbol.Set("detail", declaration.Signature);
            symbol.Set("kind", declaration.IsEnum       ? LspSymbolKind::Enum
                               : declaration.IsFunction ? LspSymbolKind::Function
                                                        : LspSymbolKind::Variable);
            symbol.Set("range", MakeRange(document, declaration.DeclarationStart, rangeEnd));
            symbol.Set("selectionRange", MakeRange(document, declaration.NameStart, declaration.NameEnd));
            symbols.Push(std::move(symbol));
        }
        return symbols;
    }
} // namespace UnaLanguage
