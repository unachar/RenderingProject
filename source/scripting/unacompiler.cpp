#include "pch.h"
#include "unacompiler.h"
#include "unacompilestack.h"
#include "unacontrolflow.h"
#include <algorithm>
#include <cmath>
#include <memory>
#include <optional>
#include <string_view>
#include <unordered_map>

namespace Una
{
    namespace
    {
        enum class ExprKind : uint8_t
        {
            BoolLiteral = 0,
            IntLiteral,
            FloatLiteral,
            StringLiteral,
            NullLiteral,
            Self,
            SelfTransform,
            Identifier,
            VectorConstruct,
            ScalarCast,
            NamespaceConst,
            NamespaceCall,
            UserCall,
            ComponentQuerySelf,
            ComponentQueryEntity,
            MemberField,
            MemberMethod,
            Unary,
            IncDec,
            Binary,
            Assign,
            Conditional,
            Index,
            ArrayLiteral,
            SizedArray,
        };

        enum class ComponentQueryOp : uint8_t
        {
            Get = 0,
            Has,
            Add,
        };

        struct ExprNode
        {
            ExprKind Kind = ExprKind::NullLiteral;
            int Line = 1;
            int Column = 1;
            ValueType ResolvedType = ValueType::Void;

            bool BoolVal = false;
            int32_t IntVal = 0;
            float FloatVal = 0.0f;
            std::string TextA;
            std::string TextB;

            // Constructed or cast type, component type, or the array type of a literal ([] takes it from its context).
            ValueType TargetType = ValueType::Void;
            mutable ValueType InferredType = ValueType::Void;
            mutable bool HasInferredType = false;
            TokenKind Operator = TokenKind::Plus;
            bool IsPrefix = true;
            ComponentQueryOp QueryOp = ComponentQueryOp::Get;

            std::unique_ptr<ExprNode> Left;
            std::unique_ptr<ExprNode> Right;
            std::vector<std::unique_ptr<ExprNode>> Arguments;

            ~ExprNode()
            {
                // Parsing a + b + ... builds a long left spine without recursive calls.
                // Unwind it iteratively even when emission aborted with a depth diagnostic.
                while (Left && Left->Left)
                {
                    auto child = std::move(Left);
                    Left = std::move(child->Left);
                }
            }
        };

        enum class StmtKind : uint8_t
        {
            Block = 0,
            VarDecl,
            If,
            While,
            DoWhile,
            For,
            ForEach,
            Switch,
            Break,
            Continue,
            Return,
            Expr,
        };

        struct SwitchCaseClause
        {
            bool IsDefault = false;
            int Line = 1;
            int Column = 1;
            std::unique_ptr<ExprNode> MatchExpr;
            std::vector<std::unique_ptr<struct StmtNode>> Statements;
        };

        struct StmtNode
        {
            StmtKind Kind = StmtKind::Block;
            int Line = 1;
            int Column = 1;

            // VarDecl / If-condition-binding
            bool HasConditionBinding = false;
            bool IsConst = false;
            bool IsAutoType = false;
            ValueType DeclaredType = ValueType::Void;
            std::string DeclaredName;
            std::unique_ptr<ExprNode> InitExpr;

            // Expressions & child statements
            std::unique_ptr<ExprNode> Condition;
            std::unique_ptr<ExprNode> IterExpr;
            std::unique_ptr<StmtNode> InitStmt;
            std::unique_ptr<StmtNode> ThenBranch;
            std::unique_ptr<StmtNode> ElseBranch;
            std::vector<std::unique_ptr<StmtNode>> Statements;
            std::vector<SwitchCaseClause> Cases;
        };

        struct ParsedGlobalDecl
        {
            std::string Header;
            int Line = 1;
            int Column = 1;
            std::string Name;
            bool IsAutoType = false;
            ValueType DeclaredType = ValueType::Float;
            bool IsConst = false;
            bool IsEditable = false;
            bool HasRange = false;
            float MinValue = 0.0f;
            float MaxValue = 1.0f;
            bool IsColor = false;
            std::string EnumName;
            std::unique_ptr<ExprNode> Initializer;
        };

        struct ParsedFunctionDecl
        {
            bool IsCoroutine = false;
            int Line = 1;
            int Column = 1;
            std::string Name;
            ValueType ReturnType = ValueType::Void;
            std::vector<ValueType> ParamTypes;
            std::vector<std::string> ParamNames;
            std::vector<std::unique_ptr<ExprNode>> ParamDefaults; // Same length; null without a default value.
            std::unique_ptr<StmtNode> Body;
        };

        struct ParsedEnumDecl
        {
            std::string Name;
            std::vector<std::pair<std::string, int32_t>> Members;
        };

        // C precedence of a binary operator, or 0. && and || are included.
        int BinaryPrecedence(TokenKind kind)
        {
            switch (kind)
            {
                case TokenKind::PipePipe:
                    return 1;
                case TokenKind::AmpAmp:
                    return 2;
                case TokenKind::Pipe:
                    return 3;
                case TokenKind::Caret:
                    return 4;
                case TokenKind::Amp:
                    return 5;
                case TokenKind::EqualEqual:
                case TokenKind::BangEqual:
                    return 6;
                case TokenKind::Less:
                case TokenKind::LessEqual:
                case TokenKind::Greater:
                case TokenKind::GreaterEqual:
                    return 7;
                case TokenKind::LessLess:
                case TokenKind::GreaterGreater:
                    return 8;
                case TokenKind::Plus:
                case TokenKind::Minus:
                    return 9;
                case TokenKind::Star:
                case TokenKind::Slash:
                case TokenKind::Percent:
                    return 10;
                default:
                    return 0;
            }
        }

        bool IsAssignmentOperator(TokenKind kind)
        {
            switch (kind)
            {
                case TokenKind::Equal:
                case TokenKind::PlusEqual:
                case TokenKind::MinusEqual:
                case TokenKind::StarEqual:
                case TokenKind::SlashEqual:
                case TokenKind::PercentEqual:
                case TokenKind::AmpEqual:
                case TokenKind::PipeEqual:
                case TokenKind::CaretEqual:
                case TokenKind::LessLessEqual:
                case TokenKind::GreaterGreaterEqual:
                    return true;
                default:
                    return false;
            }
        }

        // Insertions, deletions, replacements and swaps of neighbours needed to turn one name into another,
        // ignoring case. Used for "did you mean".
        size_t NameDistance(std::string_view a, std::string_view b)
        {
            const auto lower = [](char c) { return static_cast<char>(c >= 'A' && c <= 'Z' ? c + 32 : c); };
            const size_t width = b.size() + 1;
            std::vector<size_t> cost((a.size() + 1) * width);
            for (size_t i = 0; i <= a.size(); ++i)
            {
                for (size_t j = 0; j <= b.size(); ++j)
                {
                    size_t& cell = cost[i * width + j];
                    if (i == 0 || j == 0)
                    {
                        cell = i + j;
                        continue;
                    }
                    const bool same = lower(a[i - 1]) == lower(b[j - 1]);
                    cell = (std::min)({cost[(i - 1) * width + j] + 1, cost[i * width + j - 1] + 1,
                                       cost[(i - 1) * width + j - 1] + (same ? 0u : 1u)});
                    if (i > 1 && j > 1 && lower(a[i - 1]) == lower(b[j - 2]) && lower(a[i - 2]) == lower(b[j - 1]))
                    {
                        cell = (std::min)(cell, cost[(i - 2) * width + j - 2] + 1);
                    }
                }
            }
            return cost.back();
        }

        // Collects candidates and returns " もしかして 'X' ですか？" for a close one.
        class NameSuggestion
        {
          public:
            explicit NameSuggestion(std::string_view wanted) : m_Wanted(wanted), m_Best(wanted.size() / 3 + 1)
            {
            }

            void Consider(std::string_view candidate)
            {
                if (candidate.empty() || candidate.starts_with("__") || candidate.size() > m_Wanted.size() + m_Best ||
                    m_Wanted.size() > candidate.size() + m_Best)
                {
                    return;
                }
                const size_t distance = NameDistance(m_Wanted, candidate);
                if (distance < m_Best || (distance == m_Best && m_Name.empty()))
                {
                    // Replacing most of a very short name is not a typing mistake.
                    if (distance * 2 <= m_Wanted.size())
                    {
                        m_Best = distance;
                        m_Name = candidate;
                    }
                }
            }

            std::string Text() const
            {
                return m_Name.empty() ? std::string() : " もしかして '" + m_Name + "' ですか？";
            }

          private:
            std::string_view m_Wanted;
            size_t m_Best;
            std::string m_Name;
        };

        int GetVectorElementIndex(const std::string& fieldName)
        {
            if (fieldName == "x" || fieldName == "r")
            {
                return 0;
            }
            if (fieldName == "y" || fieldName == "g")
            {
                return 1;
            }
            if (fieldName == "z" || fieldName == "b")
            {
                return 2;
            }
            if (fieldName == "w" || fieldName == "a")
            {
                return 3;
            }
            return -1;
        }

        BuiltinFieldId ElementIndexToBuiltinField(int elementIndex)
        {
            switch (elementIndex)
            {
                case 0:
                    return BuiltinFieldId::Vector_X;

                case 1:
                    return BuiltinFieldId::Vector_Y;

                case 2:
                    return BuiltinFieldId::Vector_Z;

                case 3:
                    return BuiltinFieldId::Vector_W;

                default:
                    return BuiltinFieldId::None;
            }
        }

        Value MakeDefaultValueForType(ValueType type)
        {
            switch (type)
            {
                case ValueType::Bool:
                    return Value::MakeBool(false);

                case ValueType::Int:
                    return Value::MakeInt(0);

                case ValueType::Float:
                    return Value::MakeFloat(0.0f);

                case ValueType::Float2:
                    return Value::MakeFloat2(0.0f, 0.0f);

                case ValueType::Float3:
                    return Value::MakeFloat3(0.0f, 0.0f, 0.0f);

                case ValueType::Float4:
                    return Value::MakeFloat4(0.0f, 0.0f, 0.0f, 0.0f);

                case ValueType::String:
                    return Value::MakeStringIndex(0);

                case ValueType::Entity:
                    return Value::MakeEntity(UINT32_MAX);

                default:
                    if (IsComponentHandleType(type))
                    {
                        return Value::MakeComponentHandle(type, UINT32_MAX, false);
                    }
                    return Value::MakeVoid();
            }
        }

        struct CompilationDepthError
        {
            int Line;
            int Column;
        };

        // Stop the entire compile rather than sending a partial AST to the next pass.
        void CheckDepth(const CompileStack& stack, int line, int column)
        {
            if (!stack.HasRoom())
            {
                throw CompilationDepthError{line, column};
            }
        }

        class Parser
        {
          private:
            const CompileStack m_Stack;
            const std::vector<Token>& m_Tokens;
            std::vector<Diagnostic>& m_Diagnostics;
            size_t m_Current = 0;
            // Enum types are ints. Their names are known before parsing so that order does not matter.
            std::vector<std::string> m_EnumNames;

          public:
            Parser(const std::vector<Token>& tokens, std::vector<Diagnostic>& diagnostics)
                : m_Tokens(tokens), m_Diagnostics(diagnostics)
            {
                for (size_t i = 0; i + 1 < tokens.size(); ++i)
                {
                    if (tokens[i].Kind == TokenKind::Identifier && tokens[i].Text == "enum" &&
                        tokens[i + 1].Kind == TokenKind::Identifier)
                    {
                        m_EnumNames.push_back(tokens[i + 1].Text);
                    }
                }
            }

            bool ParseProgram(std::vector<ParsedGlobalDecl>& outGlobals, std::vector<ParsedFunctionDecl>& outFunctions,
                              std::vector<ParsedEnumDecl>& outEnums)
            {
                m_Enums = &outEnums;
                bool defaultPublicInClass = false;
                while (!IsAtEnd())
                {
                    if (Match(TokenKind::Semicolon))
                    {
                        continue;
                    }

                    if (Peek().Kind == TokenKind::Identifier && Peek().Text == "enum")
                    {
                        ParseEnum();
                        continue;
                    }

                    // Support optional C++ / Unity-style `class MyScript { public: ... };` wrapper
                    if (Peek().Kind == TokenKind::Identifier && (Peek().Text == "class" || Peek().Text == "struct"))
                    {
                        Advance();
                        if (Peek().Kind == TokenKind::Identifier)
                        {
                            Advance();
                        }
                        // Skip optional `: public MonoBehaviour` / base class clause
                        if (Match(TokenKind::Colon))
                        {
                            while (!IsAtEnd() && Peek().Kind != TokenKind::LBrace)
                            {
                                Advance();
                            }
                        }
                        if (!Consume(TokenKind::LBrace, "クラス宣言の後に '{' が必要です"))
                        {
                            SynchronizeTopLevel();
                            continue;
                        }
                        defaultPublicInClass = (m_Tokens[m_Current - 2].Text == "struct");
                        while (!IsAtEnd() && Peek().Kind != TokenKind::RBrace)
                        {
                            if (Match(TokenKind::Semicolon))
                            {
                                continue;
                            }
                            if (Peek().Kind == TokenKind::Identifier &&
                                (Peek().Text == "public" || Peek().Text == "private" || Peek().Text == "protected") &&
                                PeekNext().Kind == TokenKind::Colon)
                            {
                                defaultPublicInClass = (Peek().Text == "public");
                                Advance();
                                Advance();
                                continue;
                            }
                            if (Peek().Kind == TokenKind::Identifier && Peek().Text == "enum")
                            {
                                ParseEnum();
                                continue;
                            }
                            ParseTopLevelMember(outGlobals, outFunctions, defaultPublicInClass);
                        }
                        Consume(TokenKind::RBrace, "クラス定義を閉じる '}' が必要です");
                        Match(TokenKind::Semicolon);
                        continue;
                    }

                    ParseTopLevelMember(outGlobals, outFunctions, false);
                }
                return m_Diagnostics.empty();
            }

          private:
            std::vector<ParsedEnumDecl>* m_Enums = nullptr;

            bool IsEnumName(const std::string& name) const
            {
                return std::find(m_EnumNames.begin(), m_EnumNames.end(), name) != m_EnumNames.end();
            }

            // float, float[], State (an enum). Does not consume anything unless it is a type.
            bool TryParseType(ValueType& outType, std::string* outEnumName = nullptr)
            {
                if (!Check(TokenKind::Identifier))
                {
                    return false;
                }
                ValueType type = ValueType::Void;
                if (IsEnumName(Peek().Text))
                {
                    type = ValueType::Int;
                    if (outEnumName)
                    {
                        *outEnumName = Peek().Text;
                    }
                }
                else if (!TryParseValueType(Peek().Text, type))
                {
                    return false;
                }
                const Token typeToken = Advance();
                if (Check(TokenKind::LBracket) && PeekNext().Kind == TokenKind::RBracket)
                {
                    Advance();
                    Advance();
                    const ValueType arrayType = ArrayTypeOf(type);
                    if (arrayType == ValueType::Void)
                    {
                        ReportError(typeToken, "型 '" + typeToken.Text +
                                                   "' は配列にできません（コンポーネントは Entity[] に入れて GetComponent で取り出してください）");
                    }
                    else
                    {
                        type = arrayType;
                    }
                    if (Check(TokenKind::LBracket) && PeekNext().Kind == TokenKind::RBracket)
                    {
                        ReportError(Peek(), "配列の配列は使えません");
                        Advance();
                        Advance();
                    }
                }
                outType = type;
                return true;
            }

            // Does a type followed by a name start here? Returns the index of the name, or 0.
            size_t FindDeclaredName(size_t look) const
            {
                if (look >= m_Tokens.size() || m_Tokens[look].Kind != TokenKind::Identifier)
                {
                    return 0;
                }
                const std::string& type = m_Tokens[look].Text;
                if (type != "auto" && !IsEnumName(type) && !Lexer::IsTypeKeyword(type))
                {
                    return 0;
                }
                ++look;
                while (look + 1 < m_Tokens.size() && m_Tokens[look].Kind == TokenKind::LBracket &&
                       m_Tokens[look + 1].Kind == TokenKind::RBracket)
                {
                    look += 2;
                }
                return look < m_Tokens.size() && m_Tokens[look].Kind == TokenKind::Identifier ? look : 0;
            }

            void ParseEnum()
            {
                Advance(); // 'enum'
                ParsedEnumDecl declaration;
                if (!Consume(TokenKind::Identifier, "'enum' の後に名前が必要です"))
                {
                    Advance();
                    SynchronizeTopLevel();
                    return;
                }
                const Token name = Previous();
                declaration.Name = name.Text;
                ValueType existing = ValueType::Void;
                if (TryParseValueType(name.Text, existing) || ApiCatalog::IsKnownNamespace(name.Text))
                {
                    ReportError(name, "'" + name.Text + "' は組み込みの名前なので enum に使えません");
                }
                for (const auto& other : *m_Enums)
                {
                    if (other.Name == declaration.Name)
                    {
                        ReportError(name, "enum '" + name.Text + "' が重複して定義されています");
                    }
                }
                if (!Consume(TokenKind::LBrace, "enum '" + name.Text + "' の '{' が必要です"))
                {
                    SynchronizeTopLevel();
                    return;
                }
                int64_t next = 0;
                while (!IsAtEnd() && !Check(TokenKind::RBrace))
                {
                    if (!Consume(TokenKind::Identifier, "enum の項目名が必要です"))
                    {
                        Advance();
                        continue;
                    }
                    const Token member = Previous();
                    if (Match(TokenKind::Equal))
                    {
                        const bool negative = Match(TokenKind::Minus);
                        if (Consume(TokenKind::IntLiteral, "enum の値には整数を指定してください"))
                        {
                            next = Previous().IntValue;
                            next = negative ? -next : next;
                        }
                    }
                    for (const auto& [otherName, value] : declaration.Members)
                    {
                        if (otherName == member.Text)
                        {
                            ReportError(member, "enum の項目 '" + member.Text + "' が重複しています");
                        }
                    }
                    if (next > INT32_MAX)
                    {
                        ReportError(member, "enum の値が int の範囲を超えました");
                        next = 0;
                    }
                    declaration.Members.emplace_back(member.Text, static_cast<int32_t>(next++));
                    if (!Match(TokenKind::Comma) && !Check(TokenKind::RBrace))
                    {
                        ReportError(Peek(), "enum の項目は ',' で区切ってください");
                        Advance();
                    }
                }
                Consume(TokenKind::RBrace, "enum を閉じる '}' が必要です");
                Match(TokenKind::Semicolon);
                if (declaration.Members.empty())
                {
                    ReportError(name, "enum '" + name.Text + "' に項目がありません");
                }
                m_Enums->push_back(std::move(declaration));
            }

            // An initializer. {1, 2, 3} is accepted for arrays, as in C#.
            std::unique_ptr<ExprNode> ParseInitializer(ValueType declaredType)
            {
                if (IsArrayType(declaredType) && Check(TokenKind::LBrace))
                {
                    const Token open = Advance();
                    return ParseArrayElements(open, TokenKind::RBrace);
                }
                return ParseExpression();
            }

            std::unique_ptr<ExprNode> ParseArrayElements(const Token& open, TokenKind close)
            {
                auto node = std::make_unique<ExprNode>();
                node->Kind = ExprKind::ArrayLiteral;
                node->Line = open.Line;
                node->Column = open.Column;
                while (!IsAtEnd() && !Check(close))
                {
                    node->Arguments.push_back(ParseExpression());
                    if (!Match(TokenKind::Comma)) // a trailing comma is fine
                    {
                        break;
                    }
                }
                Consume(close, close == TokenKind::RBrace ? "配列を閉じる '}' が必要です" : "配列を閉じる ']' が必要です");
                if (node->Arguments.size() > UINT16_MAX)
                {
                    ReportError(open, "配列リテラルの要素が多すぎます");
                }
                return node;
            }

            bool IsAtEnd() const
            {
                return Peek().Kind == TokenKind::EndOfFile;
            }

            const Token& Peek() const
            {
                return m_Tokens[m_Current];
            }

            const Token& PeekNext() const
            {
                if (m_Current + 1 < m_Tokens.size())
                {
                    return m_Tokens[m_Current + 1];
                }
                return m_Tokens.back();
            }

            const Token& Previous() const
            {
                return m_Tokens[m_Current - 1];
            }

            const Token& Advance()
            {
                if (!IsAtEnd())
                {
                    ++m_Current;
                }
                return Previous();
            }

            bool Check(TokenKind kind) const
            {
                if (IsAtEnd())
                {
                    return false;
                }
                return Peek().Kind == kind;
            }

            bool Match(TokenKind kind)
            {
                if (Check(kind))
                {
                    Advance();
                    return true;
                }
                return false;
            }

            void ReportError(const Token& token, const std::string& message)
            {
                m_Diagnostics.push_back({token.Line, token.Column, false, message});
            }

            bool Consume(TokenKind kind, const std::string& errorMessage)
            {
                if (Check(kind))
                {
                    Advance();
                    return true;
                }
                ReportError(Peek(), errorMessage);
                return false;
            }

            void SynchronizeTopLevel()
            {
                while (!IsAtEnd())
                {
                    if (Previous().Kind == TokenKind::Semicolon || Previous().Kind == TokenKind::RBrace)
                    {
                        return;
                    }
                    if (Check(TokenKind::At))
                    {
                        return;
                    }
                    if (Peek().Kind == TokenKind::Identifier)
                    {
                        if (Peek().Text == "void" || Peek().Text == "public" || Peek().Text == "auto" ||
                            Lexer::IsTypeKeyword(Peek().Text))
                        {
                            return;
                        }
                    }
                    Advance();
                }
            }

            void SynchronizeStatement()
            {
                while (!IsAtEnd())
                {
                    if (Previous().Kind == TokenKind::Semicolon)
                    {
                        return;
                    }
                    if (Check(TokenKind::RBrace))
                    {
                        return;
                    }
                    if (Peek().Kind == TokenKind::Identifier)
                    {
                        const std::string& word = Peek().Text;
                        if (word == "if" || word == "for" || word == "foreach" || word == "do" || word == "while" || word == "switch" || word == "return" ||
                            word == "break" || word == "continue")
                        {
                            return;
                        }
                    }
                    Advance();
                }
            }

            bool ParseSignedFloatConstant(float& outValue)
            {
                float sign = 1.0f;
                if (Match(TokenKind::Minus))
                {
                    sign = -1.0f;
                }
                else if (Match(TokenKind::Plus))
                {
                    sign = 1.0f;
                }

                if (Match(TokenKind::FloatLiteral))
                {
                    outValue = sign * Previous().FloatValue;
                    return true;
                }
                if (Match(TokenKind::IntLiteral))
                {
                    outValue = sign * static_cast<float>(Previous().IntValue);
                    return true;
                }
                return false;
            }

            void ParseTopLevelMember(std::vector<ParsedGlobalDecl>& outGlobals,
                                     std::vector<ParsedFunctionDecl>& outFunctions, bool defaultPublic)
            {
                bool isEditable = defaultPublic;
                std::string header;
                bool hasRange = false;
                float minVal = 0.0f;
                float maxVal = 1.0f;
                bool isColor = false;
                bool isConst = false;
                bool requestedEditable = false;

                while (Match(TokenKind::At))
                {
                    if (!Check(TokenKind::Identifier))
                    {
                        ReportError(Peek(), "'@' の後に属性名（editable, color など）が必要です");
                        SynchronizeTopLevel();
                        return;
                    }
                    const Token attrName = Advance();
                    requestedEditable = true; // every attribute exposes the variable
                    if (attrName.Text == "editable" || attrName.Text == "expose" || attrName.Text == "serialize")
                    {
                        isEditable = true;
                        if (Match(TokenKind::LParen))
                        {
                            float parsedMin = 0.0f;
                            float parsedMax = 1.0f;
                            if (ParseSignedFloatConstant(parsedMin) &&
                                Consume(TokenKind::Comma, "@editable(min, max) のカンマ ',' が必要です") &&
                                ParseSignedFloatConstant(parsedMax))
                            {
                                hasRange = true;
                                minVal = parsedMin;
                                maxVal = parsedMax;
                            }
                            else
                            {
                                ReportError(Peek(), "@editable(min, max) には数値定数を2つ指定してください");
                            }
                            Consume(TokenKind::RParen, "@editable の ')' が必要です");
                        }
                    }
                    else if (attrName.Text == "header")
                    {
                        if (Consume(TokenKind::LParen, "@header の後に '(' が必要です") &&
                            Consume(TokenKind::StringLiteral, "見出しを文字列で指定してください"))
                        {
                            header = Previous().Text;
                            isEditable = true;
                            Consume(TokenKind::RParen, "@header の ')' が必要です");
                        }
                    }
                    else if (attrName.Text == "color")
                    {
                        isEditable = true;
                        isColor = true;
                    }
                    else
                    {
                        ReportError(attrName, "未知の属性 '@" + attrName.Text + "' です");
                    }
                }

                while (Peek().Kind == TokenKind::Identifier)
                {
                    if (Peek().Text == "public")
                    {
                        isEditable = true;
                        Advance();
                    }
                    else if (Peek().Text == "private" || Peek().Text == "protected")
                    {
                        isEditable = false;
                        Advance();
                    }
                    else if (Peek().Text == "const")
                    {
                        isConst = true;
                        Advance();
                    }
                    else
                    {
                        break;
                    }
                }

                if (!Check(TokenKind::Identifier))
                {
                    ReportError(Peek(), "型名または関数・変数宣言が必要です");
                    Advance();
                    SynchronizeTopLevel();
                    return;
                }

                const Token typeToken = Peek();
                bool isAuto = false;
                ValueType parsedType = ValueType::Void;
                std::string enumName;
                if (typeToken.Text == "auto" || typeToken.Text == "coroutine")
                {
                    isAuto = typeToken.Text == "auto";
                    Advance();
                }
                else if (!TryParseType(parsedType, &enumName))
                {
                    Advance();
                    ReportError(typeToken, "未知の型名 '" + typeToken.Text + "' です" + SuggestType(typeToken.Text));
                    SynchronizeTopLevel();
                    return;
                }

                if (!Check(TokenKind::Identifier))
                {
                    ReportError(Peek(), "型 '" + typeToken.Text + "' の後に識別子（変数名または関数名）が必要です");
                    SynchronizeTopLevel();
                    return;
                }
                const Token nameToken = Advance();

                // Function declaration
                if (Match(TokenKind::LParen))
                {
                    if (isAuto)
                    {
                        ReportError(typeToken, "関数の戻り値型には具体的な型（void, float など）を指定してください");
                    }
                    ParsedFunctionDecl func{};
                    func.IsCoroutine = typeToken.Text == "coroutine";
                    func.Line = nameToken.Line;
                    func.Column = nameToken.Column;
                    func.Name = nameToken.Text;
                    func.ReturnType = parsedType;

                    if (!Check(TokenKind::RParen))
                    {
                        do
                        {
                            if (Peek().Kind == TokenKind::Identifier && Peek().Text == "const")
                            {
                                Advance();
                            }
                            if (!Check(TokenKind::Identifier))
                            {
                                ReportError(Peek(), "引数の型名が必要です");
                                break;
                            }
                            const Token paramTypeToken = Peek();
                            ValueType paramType = ValueType::Void;
                            const bool knownType = TryParseType(paramType);
                            if (!knownType)
                            {
                                Advance();
                            }
                            if (!knownType || paramType == ValueType::Void)
                            {
                                ReportError(paramTypeToken, "無効な引数型 '" + paramTypeToken.Text + "' です" +
                                                                SuggestType(paramTypeToken.Text));
                                paramType = ValueType::Float;
                            }
                            // Optional '&' reference syntax tolerance is unnecessary, check identifier
                            if (!Check(TokenKind::Identifier))
                            {
                                ReportError(Peek(), "引数名が必要です");
                                break;
                            }
                            const Token paramNameToken = Advance();
                            func.ParamTypes.push_back(paramType);
                            func.ParamNames.push_back(paramNameToken.Text);
                            std::unique_ptr<ExprNode> defaultValue;
                            if (Match(TokenKind::Equal))
                            {
                                defaultValue = ParseInitializer(paramType);
                            }
                            else if (!func.ParamDefaults.empty() && func.ParamDefaults.back())
                            {
                                ReportError(paramNameToken, "既定値のある引数より後の引数にも既定値が必要です");
                            }
                            func.ParamDefaults.push_back(std::move(defaultValue));
                        } while (Match(TokenKind::Comma));
                    }
                    Consume(TokenKind::RParen, "引数リストの後に ')' が必要です");
                    if (!Check(TokenKind::LBrace))
                    {
                        ReportError(Peek(), "関数 '" + func.Name + "' の本体 '{' が必要です");
                        SynchronizeTopLevel();
                        return;
                    }
                    func.Body = ParseBlockStatement();
                    outFunctions.push_back(std::move(func));
                    return;
                }

                // Global variable declaration
                if (!isAuto && parsedType == ValueType::Void)
                {
                    ReportError(nameToken, "void 型の変数は宣言できません");
                }
                ParsedGlobalDecl global{};
                global.Line = nameToken.Line;
                global.Column = nameToken.Column;
                global.Name = nameToken.Text;
                global.IsAutoType = isAuto;
                global.DeclaredType = parsedType;
                global.IsConst = isConst;
                global.IsEditable = isEditable && !isConst && !IsArrayType(parsedType);
                if (requestedEditable && IsArrayType(parsedType))
                {
                    ReportError(nameToken, "配列はインスペクターに公開できません");
                }
                global.EnumName = std::move(enumName);
                global.HasRange = hasRange;
                global.MinValue = minVal;
                global.MaxValue = maxVal;
                global.IsColor = isColor;
                global.Header = std::move(header);

                if (Match(TokenKind::Equal))
                {
                    global.Initializer = ParseInitializer(parsedType);
                }
                else if (isAuto)
                {
                    ReportError(nameToken, "'auto' 変数 '" + global.Name + "' には初期化式が必要です");
                }
                Consume(TokenKind::Semicolon, "変数宣言の末尾に ';' が必要です");
                outGlobals.push_back(std::move(global));
            }

            std::string SuggestType(const std::string& name) const
            {
                NameSuggestion suggestion(name);
                for (int type = static_cast<int>(ValueType::Void); type <= static_cast<int>(ValueType::AnimationModel);
                     ++type)
                {
                    suggestion.Consider(GetValueTypeName(static_cast<ValueType>(type)));
                }
                for (const auto& enumName : m_EnumNames)
                {
                    suggestion.Consider(enumName);
                }
                return suggestion.Text();
            }

            bool IsLocalDeclarationStart() const
            {
                size_t look = m_Current;
                if (look < m_Tokens.size() && m_Tokens[look].Kind == TokenKind::Identifier &&
                    m_Tokens[look].Text == "const")
                {
                    ++look;
                }
                return FindDeclaredName(look) != 0;
            }

            std::unique_ptr<StmtNode> ParseStatement()
            {
                CheckDepth(m_Stack, Peek().Line, Peek().Column);
                if (Check(TokenKind::LBrace))
                {
                    return ParseBlockStatement();
                }

                if (Match(TokenKind::Semicolon))
                {
                    auto emptyBlock = std::make_unique<StmtNode>();
                    emptyBlock->Kind = StmtKind::Block;
                    emptyBlock->Line = Previous().Line;
                    emptyBlock->Column = Previous().Column;
                    return emptyBlock;
                }

                if (Check(TokenKind::Identifier))
                {
                    const std::string& keyword = Peek().Text;
                    if (keyword == "if")
                    {
                        return ParseIfStatement();
                    }
                    if (keyword == "while")
                    {
                        return ParseWhileStatement();
                    }
                    if (keyword == "for" || (keyword == "foreach" && PeekNext().Kind == TokenKind::LParen))
                    {
                        return ParseForStatement();
                    }
                    if (keyword == "do" && PeekNext().Kind != TokenKind::Equal && PeekNext().Kind != TokenKind::Dot)
                    {
                        return ParseDoWhileStatement();
                    }
                    if (keyword == "switch")
                    {
                        return ParseSwitchStatement();
                    }
                    if (keyword == "break")
                    {
                        const Token kw = Advance();
                        Consume(TokenKind::Semicolon, "'break' の後に ';' が必要です");
                        auto node = std::make_unique<StmtNode>();
                        node->Kind = StmtKind::Break;
                        node->Line = kw.Line;
                        node->Column = kw.Column;
                        return node;
                    }
                    if (keyword == "continue")
                    {
                        const Token kw = Advance();
                        Consume(TokenKind::Semicolon, "'continue' の後に ';' が必要です");
                        auto node = std::make_unique<StmtNode>();
                        node->Kind = StmtKind::Continue;
                        node->Line = kw.Line;
                        node->Column = kw.Column;
                        return node;
                    }
                    if (keyword == "return")
                    {
                        const Token kw = Advance();
                        auto node = std::make_unique<StmtNode>();
                        node->Kind = StmtKind::Return;
                        node->Line = kw.Line;
                        node->Column = kw.Column;
                        if (!Check(TokenKind::Semicolon))
                        {
                            node->InitExpr = ParseExpression();
                        }
                        Consume(TokenKind::Semicolon, "'return' 文の末尾に ';' が必要です");
                        return node;
                    }
                    if (IsLocalDeclarationStart())
                    {
                        auto decl = ParseVarDeclNoSemicolon();
                        Consume(TokenKind::Semicolon, "ローカル変数宣言の末尾に ';' が必要です");
                        return decl;
                    }
                }

                auto exprStmt = std::make_unique<StmtNode>();
                exprStmt->Kind = StmtKind::Expr;
                exprStmt->Line = Peek().Line;
                exprStmt->Column = Peek().Column;
                exprStmt->InitExpr = ParseExpression();
                if (!Consume(TokenKind::Semicolon, "式の末尾に ';' が必要です"))
                {
                    SynchronizeStatement();
                }
                return exprStmt;
            }

            std::unique_ptr<StmtNode> ParseBlockStatement()
            {
                const Token brace = Peek();
                Consume(TokenKind::LBrace, "'{' が必要です");
                auto block = std::make_unique<StmtNode>();
                block->Kind = StmtKind::Block;
                block->Line = brace.Line;
                block->Column = brace.Column;

                while (!IsAtEnd() && !Check(TokenKind::RBrace))
                {
                    block->Statements.push_back(ParseStatement());
                }
                Consume(TokenKind::RBrace, "ブロックを閉じる '}' が必要です");
                return block;
            }

            std::unique_ptr<StmtNode> ParseVarDeclNoSemicolon()
            {
                auto decl = std::make_unique<StmtNode>();
                decl->Kind = StmtKind::VarDecl;
                decl->Line = Peek().Line;
                decl->Column = Peek().Column;

                if (Peek().Kind == TokenKind::Identifier && Peek().Text == "const")
                {
                    decl->IsConst = true;
                    Advance();
                }

                if (Peek().Text == "auto")
                {
                    decl->IsAutoType = true;
                    Advance();
                }
                else
                {
                    TryParseType(decl->DeclaredType);
                }

                const Token nameToken = Advance();
                decl->DeclaredName = nameToken.Text;
                decl->Line = nameToken.Line;
                decl->Column = nameToken.Column;

                if (Match(TokenKind::Equal))
                {
                    decl->InitExpr = ParseInitializer(decl->DeclaredType);
                }
                else if (decl->IsAutoType)
                {
                    ReportError(nameToken, "'auto' 変数 '" + decl->DeclaredName + "' には初期化式が必要です");
                }
                return decl;
            }

            std::unique_ptr<StmtNode> ParseIfStatement()
            {
                const Token kw = Advance(); // 'if'
                auto node = std::make_unique<StmtNode>();
                node->Kind = StmtKind::If;
                node->Line = kw.Line;
                node->Column = kw.Column;

                Consume(TokenKind::LParen, "'if' の後に '(' が必要です");

                // Verse / C++17 style safe optional binding: `if (auto rb = GetComponent<Physics>())`
                if (IsLocalDeclarationStart())
                {
                    auto binding = ParseVarDeclNoSemicolon();
                    node->HasConditionBinding = true;
                    node->IsConst = binding->IsConst;
                    node->IsAutoType = binding->IsAutoType;
                    node->DeclaredType = binding->DeclaredType;
                    node->DeclaredName = binding->DeclaredName;
                    node->InitExpr = std::move(binding->InitExpr);
                    if (!node->InitExpr)
                    {
                        ReportError(kw, "'if' 条件内の変数宣言には '= 式' が必要です");
                    }
                }
                else
                {
                    node->Condition = ParseExpression();
                }

                Consume(TokenKind::RParen, "'if' 条件の後に ')' が必要です");
                node->ThenBranch = ParseStatement();
                if (Check(TokenKind::Identifier) && Peek().Text == "else")
                {
                    Advance();
                    node->ElseBranch = ParseStatement();
                }
                return node;
            }

            std::unique_ptr<StmtNode> ParseWhileStatement()
            {
                const Token kw = Advance(); // 'while'
                auto node = std::make_unique<StmtNode>();
                node->Kind = StmtKind::While;
                node->Line = kw.Line;
                node->Column = kw.Column;

                Consume(TokenKind::LParen, "'while' の後に '(' が必要です");
                node->Condition = ParseExpression();
                Consume(TokenKind::RParen, "'while' 条件の後に ')' が必要です");
                node->ThenBranch = ParseStatement();
                return node;
            }

            std::unique_ptr<StmtNode> ParseDoWhileStatement()
            {
                const Token kw = Advance(); // 'do'
                auto node = std::make_unique<StmtNode>();
                node->Kind = StmtKind::DoWhile;
                node->Line = kw.Line;
                node->Column = kw.Column;
                node->ThenBranch = ParseStatement();
                if (Check(TokenKind::Identifier) && Peek().Text == "while")
                {
                    Advance();
                }
                else
                {
                    ReportError(Peek(), "'do' ブロックの後に 'while (条件);' が必要です");
                }
                Consume(TokenKind::LParen, "'while' の後に '(' が必要です");
                node->Condition = ParseExpression();
                Consume(TokenKind::RParen, "'while' 条件の後に ')' が必要です");
                Consume(TokenKind::Semicolon, "'do ... while (条件)' の末尾に ';' が必要です");
                return node;
            }

            std::unique_ptr<StmtNode> ParseForStatement()
            {
                const Token kw = Advance(); // 'for'
                auto node = std::make_unique<StmtNode>();
                node->Kind = StmtKind::For;
                node->Line = kw.Line;
                node->Column = kw.Column;

                Consume(TokenKind::LParen, "'" + kw.Text + "' の後に '(' が必要です");

                // for (float value : values) / foreach (float value in values)
                if (IsLocalDeclarationStart())
                {
                    const size_t name = FindDeclaredName(m_Current + (Peek().Text == "const" ? 1u : 0u));
                    const Token& after = name + 1 < m_Tokens.size() ? m_Tokens[name + 1] : m_Tokens.back();
                    if (after.Kind == TokenKind::Colon || (after.Kind == TokenKind::Identifier && after.Text == "in"))
                    {
                        node->Kind = StmtKind::ForEach;
                        if (Peek().Text == "const")
                        {
                            node->IsConst = true;
                            Advance();
                        }
                        if (Peek().Text == "auto")
                        {
                            node->IsAutoType = true;
                            Advance();
                        }
                        else
                        {
                            TryParseType(node->DeclaredType);
                        }
                        const Token nameToken = Advance();
                        node->DeclaredName = nameToken.Text;
                        node->Line = nameToken.Line;
                        node->Column = nameToken.Column;
                        Advance(); // ':' or 'in'
                        node->InitExpr = ParseExpression();
                        Consume(TokenKind::RParen, "配列の後に ')' が必要です");
                        node->ThenBranch = ParseStatement();
                        return node;
                    }
                }
                if (kw.Text == "foreach")
                {
                    ReportError(Peek(), "foreach (型 名前 in 配列) の形で書いてください");
                }

                if (!Match(TokenKind::Semicolon))
                {
                    if (IsLocalDeclarationStart())
                    {
                        node->InitStmt = ParseVarDeclNoSemicolon();
                    }
                    else
                    {
                        auto exprInit = std::make_unique<StmtNode>();
                        exprInit->Kind = StmtKind::Expr;
                        exprInit->Line = Peek().Line;
                        exprInit->Column = Peek().Column;
                        exprInit->InitExpr = ParseExpression();
                        node->InitStmt = std::move(exprInit);
                    }
                    Consume(TokenKind::Semicolon, "'for' 初期化節の後に ';' が必要です");
                }

                if (!Check(TokenKind::Semicolon))
                {
                    node->Condition = ParseExpression();
                }
                Consume(TokenKind::Semicolon, "'for' 条件式の後に ';' が必要です");

                if (!Check(TokenKind::RParen))
                {
                    node->IterExpr = ParseExpression();
                }
                Consume(TokenKind::RParen, "'for' ヘッダーの後に ')' が必要です");

                node->ThenBranch = ParseStatement();
                return node;
            }

            std::unique_ptr<StmtNode> ParseSwitchStatement()
            {
                const Token kw = Advance(); // 'switch'
                auto node = std::make_unique<StmtNode>();
                node->Kind = StmtKind::Switch;
                node->Line = kw.Line;
                node->Column = kw.Column;

                Consume(TokenKind::LParen, "'switch' の後に '(' が必要です");
                node->Condition = ParseExpression();
                Consume(TokenKind::RParen, "'switch' 式の後に ')' が必要です");
                Consume(TokenKind::LBrace, "'switch' の後に '{' が必要です");

                while (!IsAtEnd() && !Check(TokenKind::RBrace))
                {
                    if (Check(TokenKind::Identifier) && Peek().Text == "case")
                    {
                        const Token caseToken = Advance();
                        SwitchCaseClause clause{};
                        clause.IsDefault = false;
                        clause.Line = caseToken.Line;
                        clause.Column = caseToken.Column;
                        clause.MatchExpr = ParseExpression();
                        Consume(TokenKind::Colon, "'case' 値の後に ':' が必要です");
                        while (!IsAtEnd() && !Check(TokenKind::RBrace) &&
                               !(Check(TokenKind::Identifier) && (Peek().Text == "case" || Peek().Text == "default")))
                        {
                            clause.Statements.push_back(ParseStatement());
                        }
                        node->Cases.push_back(std::move(clause));
                    }
                    else if (Check(TokenKind::Identifier) && Peek().Text == "default")
                    {
                        const Token defaultToken = Advance();
                        Consume(TokenKind::Colon, "'default' の後に ':' が必要です");
                        SwitchCaseClause clause{};
                        clause.IsDefault = true;
                        clause.Line = defaultToken.Line;
                        clause.Column = defaultToken.Column;
                        while (!IsAtEnd() && !Check(TokenKind::RBrace) &&
                               !(Check(TokenKind::Identifier) && (Peek().Text == "case" || Peek().Text == "default")))
                        {
                            clause.Statements.push_back(ParseStatement());
                        }
                        node->Cases.push_back(std::move(clause));
                    }
                    else
                    {
                        ReportError(Peek(), "'switch' ブロック内には 'case' または 'default' が必要です");
                        Advance();
                    }
                }
                Consume(TokenKind::RBrace, "'switch' を閉じる '}' が必要です");
                return node;
            }

            std::unique_ptr<ExprNode> ParseExpression()
            {
                return ParseAssignment();
            }

            std::unique_ptr<ExprNode> ParseAssignment()
            {
                CheckDepth(m_Stack, Peek().Line, Peek().Column);
                auto left = ParseConditional();
                if (IsAssignmentOperator(Peek().Kind))
                {
                    const Token op = Advance();
                    auto right = ParseAssignment();
                    auto assign = std::make_unique<ExprNode>();
                    assign->Kind = ExprKind::Assign;
                    assign->Line = op.Line;
                    assign->Column = op.Column;
                    assign->Operator = op.Kind;
                    assign->Left = std::move(left);
                    assign->Right = std::move(right);
                    return assign;
                }
                return left;
            }

            // condition ? a : b
            std::unique_ptr<ExprNode> ParseConditional()
            {
                auto condition = ParseBinary(1);
                if (!Match(TokenKind::Question))
                {
                    return condition;
                }
                const Token op = Previous();
                CheckDepth(m_Stack, op.Line, op.Column);
                auto node = std::make_unique<ExprNode>();
                node->Kind = ExprKind::Conditional;
                node->Line = op.Line;
                node->Column = op.Column;
                node->Left = std::move(condition);
                node->Arguments.push_back(ParseExpression());
                Consume(TokenKind::Colon, "'?' に対応する ':' が必要です");
                node->Arguments.push_back(ParseConditional());
                return node;
            }

            // Precedence climbing. Equal precedence associates to the left, without recursion.
            std::unique_ptr<ExprNode> ParseBinary(int minimumPrecedence)
            {
                auto left = ParseUnary();
                while (true)
                {
                    const int precedence = BinaryPrecedence(Peek().Kind);
                    if (precedence < minimumPrecedence || precedence == 0)
                    {
                        return left;
                    }
                    const Token op = Advance();
                    auto right = ParseBinary(precedence + 1);
                    auto binary = std::make_unique<ExprNode>();
                    binary->Kind = ExprKind::Binary;
                    binary->Line = op.Line;
                    binary->Column = op.Column;
                    binary->Operator = op.Kind;
                    binary->Left = std::move(left);
                    binary->Right = std::move(right);
                    left = std::move(binary);
                }
            }

            std::unique_ptr<ExprNode> ParseUnary()
            {
                if (Match(TokenKind::PlusPlus) || Match(TokenKind::MinusMinus))
                {
                    const Token op = Previous();
                    CheckDepth(m_Stack, op.Line, op.Column);
                    auto operand = ParseUnary();
                    auto node = std::make_unique<ExprNode>();
                    node->Kind = ExprKind::IncDec;
                    node->Line = op.Line;
                    node->Column = op.Column;
                    node->Operator = op.Kind;
                    node->IsPrefix = true;
                    node->Left = std::move(operand);
                    return node;
                }

                if (Check(TokenKind::Minus) && PeekNext().Kind == TokenKind::IntLiteral &&
                    PeekNext().Text == "2147483648")
                {
                    const Token op = Advance();
                    Advance();
                    auto node = std::make_unique<ExprNode>();
                    node->Kind = ExprKind::IntLiteral;
                    node->Line = op.Line;
                    node->Column = op.Column;
                    node->IntVal = INT32_MIN;
                    return node;
                }

                if (Match(TokenKind::Minus) || Match(TokenKind::Bang) || Match(TokenKind::Plus) ||
                    Match(TokenKind::Tilde))
                {
                    const Token op = Previous();
                    CheckDepth(m_Stack, op.Line, op.Column);
                    auto operand = ParseUnary();
                    if (op.Kind == TokenKind::Plus)
                    {
                        return operand;
                    }
                    auto node = std::make_unique<ExprNode>();
                    node->Kind = ExprKind::Unary;
                    node->Line = op.Line;
                    node->Column = op.Column;
                    node->Operator = op.Kind;
                    node->Left = std::move(operand);
                    return node;
                }

                return ParsePostfix();
            }

            bool TryMatchComponentQueryName(const std::string& ident, ComponentQueryOp& outOp) const
            {
                if (ident == "GetComponent")
                {
                    outOp = ComponentQueryOp::Get;
                    return true;
                }
                if (ident == "HasComponent")
                {
                    outOp = ComponentQueryOp::Has;
                    return true;
                }
                if (ident == "AddComponent")
                {
                    outOp = ComponentQueryOp::Add;
                    return true;
                }
                return false;
            }

            ValueType ParseComponentTemplateArgument(const Token& contextToken)
            {
                Consume(TokenKind::Less, "'" + contextToken.Text + "' の後に '<ComponentType>' が必要です");
                ValueType compType = ValueType::Transform;
                if (Check(TokenKind::Identifier))
                {
                    const Token compToken = Advance();
                    if (!TryParseComponentType(compToken.Text, compType))
                    {
                        ReportError(
                            compToken,
                            "'" + compToken.Text +
                                "' は取得可能なコンポーネント型ではありません（Transform, Physics, Light, Material, Camera, Move, AnimationModel を指定してください）");
                    }
                }
                else
                {
                    ReportError(Peek(), "'<' の後にコンポーネント型名が必要です");
                }
                Consume(TokenKind::Greater, "コンポーネント型名の後に '>' が必要です");
                Consume(TokenKind::LParen, "'()' が必要です");
                Consume(TokenKind::RParen, "')' が必要です");
                return compType;
            }

            void ParseArgumentList(std::vector<std::unique_ptr<ExprNode>>& outArgs)
            {
                if (!Check(TokenKind::RParen))
                {
                    do
                    {
                        outArgs.push_back(ParseExpression());
                    } while (Match(TokenKind::Comma));
                }
                Consume(TokenKind::RParen, "引数リストを閉じる ')' が必要です");
            }

            std::unique_ptr<ExprNode> ParsePostfix()
            {
                auto expr = ParsePrimary();
                while (true)
                {
                    if (Match(TokenKind::LBracket))
                    {
                        const Token open = Previous();
                        auto indexNode = std::make_unique<ExprNode>();
                        indexNode->Kind = ExprKind::Index;
                        indexNode->Line = open.Line;
                        indexNode->Column = open.Column;
                        indexNode->Left = std::move(expr);
                        indexNode->Right = ParseExpression();
                        Consume(TokenKind::RBracket, "添字を閉じる ']' が必要です");
                        expr = std::move(indexNode);
                        continue;
                    }

                    if (Match(TokenKind::Dot))
                    {
                        if (!Check(TokenKind::Identifier))
                        {
                            ReportError(Peek(), "'.' の後にメンバ名が必要です");
                            break;
                        }
                        const Token memberToken = Advance();
                        ComponentQueryOp queryOp = ComponentQueryOp::Get;
                        if (TryMatchComponentQueryName(memberToken.Text, queryOp) && Check(TokenKind::Less))
                        {
                            const ValueType compType = ParseComponentTemplateArgument(memberToken);
                            auto queryNode = std::make_unique<ExprNode>();
                            queryNode->Kind = ExprKind::ComponentQueryEntity;
                            queryNode->Line = memberToken.Line;
                            queryNode->Column = memberToken.Column;
                            queryNode->QueryOp = queryOp;
                            queryNode->TargetType = compType;
                            queryNode->Left = std::move(expr);
                            expr = std::move(queryNode);
                            continue;
                        }

                        if (Match(TokenKind::LParen))
                        {
                            auto callNode = std::make_unique<ExprNode>();
                            callNode->Kind = ExprKind::MemberMethod;
                            callNode->Line = memberToken.Line;
                            callNode->Column = memberToken.Column;
                            callNode->TextA = memberToken.Text;
                            callNode->Left = std::move(expr);
                            ParseArgumentList(callNode->Arguments);
                            expr = std::move(callNode);
                            continue;
                        }

                        auto fieldNode = std::make_unique<ExprNode>();
                        fieldNode->Kind = ExprKind::MemberField;
                        fieldNode->Line = memberToken.Line;
                        fieldNode->Column = memberToken.Column;
                        fieldNode->TextA = memberToken.Text;
                        fieldNode->Left = std::move(expr);
                        expr = std::move(fieldNode);
                        continue;
                    }

                    if (Match(TokenKind::PlusPlus) || Match(TokenKind::MinusMinus))
                    {
                        const Token op = Previous();
                        auto incNode = std::make_unique<ExprNode>();
                        incNode->Kind = ExprKind::IncDec;
                        incNode->Line = op.Line;
                        incNode->Column = op.Column;
                        incNode->Operator = op.Kind;
                        incNode->IsPrefix = false;
                        incNode->Left = std::move(expr);
                        expr = std::move(incNode);
                        continue;
                    }

                    break;
                }
                return expr;
            }

            std::unique_ptr<ExprNode> MakeSizedArray(const Token& typeToken, ValueType elementType)
            {
                auto node = std::make_unique<ExprNode>();
                node->Kind = ExprKind::SizedArray;
                node->Line = typeToken.Line;
                node->Column = typeToken.Column;
                node->TargetType = ArrayTypeOf(elementType);
                if (node->TargetType == ValueType::Void)
                {
                    ReportError(typeToken, "型 '" + typeToken.Text + "' は配列にできません");
                    node->TargetType = ValueType::FloatArray;
                }
                return node;
            }

            static std::unique_ptr<ExprNode> MakeStringNode(const Token& token, std::string text)
            {
                auto node = std::make_unique<ExprNode>();
                node->Kind = ExprKind::StringLiteral;
                node->Line = token.Line;
                node->Column = token.Column;
                node->TextA = std::move(text);
                return node;
            }

            static std::unique_ptr<ExprNode> MakeConcat(std::unique_ptr<ExprNode> left, std::unique_ptr<ExprNode> right)
            {
                auto node = std::make_unique<ExprNode>();
                node->Kind = ExprKind::Binary;
                node->Line = right->Line;
                node->Column = right->Column;
                node->Operator = TokenKind::Plus;
                node->Left = std::move(left);
                node->Right = std::move(right);
                return node;
            }

            // $"HP {hp} / {max:1}" becomes "HP " + hp + " / " + String::FromFloat(max, 1).
            std::unique_ptr<ExprNode> ParseInterpolatedString(const Token token)
            {
                CheckDepth(m_Stack, token.Line, token.Column);
                const std::string& raw = token.Text;
                std::unique_ptr<ExprNode> result;
                std::string text;
                const auto append = [&](std::unique_ptr<ExprNode> part) {
                    result = result ? MakeConcat(std::move(result), std::move(part)) : std::move(part);
                };
                for (size_t i = 0; i < raw.size(); ++i)
                {
                    const char ch = raw[i];
                    if (ch == '\\' && i + 1 < raw.size())
                    {
                        const char escaped = raw[++i];
                        text.push_back(escaped == 'n' ? '\n' : escaped == 't' ? '\t' : escaped == 'r' ? '\r' : escaped);
                        continue;
                    }
                    if ((ch == '{' || ch == '}') && i + 1 < raw.size() && raw[i + 1] == ch)
                    {
                        text.push_back(ch);
                        ++i;
                        continue;
                    }
                    if (ch == '}')
                    {
                        ReportError(token, "文字列中の '}' は '}}' と書いてください");
                        continue;
                    }
                    if (ch != '{')
                    {
                        text.push_back(ch);
                        continue;
                    }

                    // Find the matching brace and an optional ":digits" outside nested brackets and strings.
                    const size_t start = i + 1;
                    size_t end = start;
                    size_t format = std::string::npos;
                    int depth = 0;
                    int questions = 0;
                    bool inString = false;
                    for (; end < raw.size(); ++end)
                    {
                        const char c = raw[end];
                        if (inString)
                        {
                            end += c == '\\' ? 1 : 0;
                            inString = c != '"';
                        }
                        else if (c == '"')
                        {
                            inString = true;
                        }
                        else if (c == '(' || c == '[' || c == '{')
                        {
                            ++depth;
                        }
                        else if (c == '}' && depth == 0)
                        {
                            break;
                        }
                        else if (c == ')' || c == ']' || c == '}')
                        {
                            --depth;
                        }
                        else if (c == '?' && depth == 0)
                        {
                            ++questions;
                        }
                        else if (c == ':' && depth == 0)
                        {
                            if (end + 1 < raw.size() && raw[end + 1] == ':')
                            {
                                ++end;
                            }
                            else if (questions > 0)
                            {
                                --questions;
                            }
                            else
                            {
                                format = end;
                            }
                        }
                    }
                    if (end >= raw.size())
                    {
                        ReportError(token, "文字列中の '{' が閉じられていません");
                        break;
                    }

                    // Positions inside the quotes: $" is two bytes, and the string never spans lines.
                    const size_t expressionEnd = format == std::string::npos ? end : format;
                    std::vector<Token> tokens;
                    std::vector<Diagnostic> diagnostics;
                    Lexer::Tokenize(raw.substr(start, expressionEnd - start), tokens, diagnostics, false);
                    const int shift = token.Column + 1 + static_cast<int>(start);
                    for (auto& inner : tokens)
                    {
                        inner.Line = token.Line;
                        inner.Column += shift;
                    }
                    for (auto& diagnostic : diagnostics)
                    {
                        diagnostic.Line = token.Line;
                        diagnostic.Column += shift;
                        m_Diagnostics.push_back(std::move(diagnostic));
                    }
                    if (tokens.size() <= 1)
                    {
                        ReportError(token, "文字列中の '{}' に式がありません");
                        i = end;
                        continue;
                    }
                    Parser inner(tokens, m_Diagnostics);
                    inner.m_EnumNames = m_EnumNames;
                    auto value = inner.ParseExpression();
                    if (!inner.IsAtEnd())
                    {
                        inner.ReportError(inner.Peek(), "文字列中の式の後に余分な '" + inner.Peek().Text + "' があります");
                    }
                    if (format != std::string::npos)
                    {
                        const std::string digits = raw.substr(format + 1, end - format - 1);
                        if (digits.size() != 1 || digits[0] < '0' || digits[0] > '9')
                        {
                            ReportError(token, "文字列中の ':' の後には小数の桁数（0〜9）を指定してください");
                        }
                        else
                        {
                            auto call = std::make_unique<ExprNode>();
                            call->Kind = ExprKind::NamespaceCall;
                            call->Line = token.Line;
                            call->Column = shift + 1;
                            call->TextA = "String";
                            call->TextB = "FromFloat";
                            call->Arguments.push_back(std::move(value));
                            auto count = std::make_unique<ExprNode>();
                            count->Kind = ExprKind::IntLiteral;
                            count->Line = token.Line;
                            count->Column = shift + 1;
                            count->IntVal = digits[0] - '0';
                            call->Arguments.push_back(std::move(count));
                            value = std::move(call);
                        }
                    }
                    // Starting with a string makes every following + a concatenation.
                    if (!text.empty() || !result)
                    {
                        append(MakeStringNode(token, std::move(text)));
                        text.clear();
                    }
                    append(std::move(value));
                    i = end;
                }
                if (!text.empty() || !result)
                {
                    append(MakeStringNode(token, std::move(text)));
                }
                return result;
            }

            std::unique_ptr<ExprNode> ParsePrimary()
            {
                if (Match(TokenKind::LBracket))
                {
                    return ParseArrayElements(Previous(), TokenKind::RBracket);
                }

                if (Match(TokenKind::InterpolatedString))
                {
                    return ParseInterpolatedString(Previous());
                }

                if (Match(TokenKind::IntLiteral))
                {
                    const Token& lit = Previous();
                    if (lit.Text == "2147483648")
                    {
                        ReportError(lit, "整数リテラル '2147483648' が int の範囲外です");
                    }
                    auto node = std::make_unique<ExprNode>();
                    node->Kind = ExprKind::IntLiteral;
                    node->Line = lit.Line;
                    node->Column = lit.Column;
                    node->IntVal = lit.IntValue;
                    return node;
                }

                if (Match(TokenKind::FloatLiteral))
                {
                    const Token& lit = Previous();
                    auto node = std::make_unique<ExprNode>();
                    node->Kind = ExprKind::FloatLiteral;
                    node->Line = lit.Line;
                    node->Column = lit.Column;
                    node->FloatVal = lit.FloatValue;
                    return node;
                }

                if (Match(TokenKind::StringLiteral))
                {
                    const Token& lit = Previous();
                    auto node = std::make_unique<ExprNode>();
                    node->Kind = ExprKind::StringLiteral;
                    node->Line = lit.Line;
                    node->Column = lit.Column;
                    node->TextA = lit.Text;
                    return node;
                }

                if (Match(TokenKind::LParen))
                {
                    auto inner = ParseExpression();
                    Consume(TokenKind::RParen, "括弧 '(' に対応する ')' が必要です");
                    return inner;
                }

                if (Match(TokenKind::Identifier))
                {
                    const Token ident = Previous();
                    if (ident.Text == "true" || ident.Text == "false")
                    {
                        auto node = std::make_unique<ExprNode>();
                        node->Kind = ExprKind::BoolLiteral;
                        node->Line = ident.Line;
                        node->Column = ident.Column;
                        node->BoolVal = (ident.Text == "true");
                        return node;
                    }
                    if (ident.Text == "null" || ident.Text == "nullptr")
                    {
                        auto node = std::make_unique<ExprNode>();
                        node->Kind = ExprKind::NullLiteral;
                        node->Line = ident.Line;
                        node->Column = ident.Column;
                        return node;
                    }
                    if (ident.Text == "self")
                    {
                        auto node = std::make_unique<ExprNode>();
                        node->Kind = ExprKind::Self;
                        node->Line = ident.Line;
                        node->Column = ident.Column;
                        return node;
                    }
                    if (ident.Text == "transform")
                    {
                        auto node = std::make_unique<ExprNode>();
                        node->Kind = ExprKind::SelfTransform;
                        node->Line = ident.Line;
                        node->Column = ident.Column;
                        return node;
                    }

                    // new float[8] and float[](8)
                    if (ident.Text == "new" && Check(TokenKind::Identifier))
                    {
                        const Token typeToken = Advance();
                        ValueType elementType = ValueType::Void;
                        if (IsEnumName(typeToken.Text))
                        {
                            elementType = ValueType::Int;
                        }
                        else if (!TryParseValueType(typeToken.Text, elementType))
                        {
                            ReportError(typeToken, "未知の型名 '" + typeToken.Text + "' です" + SuggestType(typeToken.Text));
                        }
                        if (Consume(TokenKind::LBracket, "new は配列だけに使えます（例: new float[8]）"))
                        {
                            if (Match(TokenKind::RBracket)) // new float[] {1, 2}
                            {
                                Consume(TokenKind::LBrace, "配列の要素 '{' が必要です");
                                auto literal = ParseArrayElements(ident, TokenKind::RBrace);
                                literal->TargetType = ArrayTypeOf(elementType);
                                return literal;
                            }
                            auto sized = MakeSizedArray(typeToken, elementType);
                            sized->Arguments.push_back(ParseExpression());
                            Consume(TokenKind::RBracket, "配列の長さの後に ']' が必要です");
                            return sized;
                        }
                    }
                    if (Check(TokenKind::LBracket) && PeekNext().Kind == TokenKind::RBracket)
                    {
                        ValueType elementType = ValueType::Void;
                        if (IsEnumName(ident.Text) || TryParseValueType(ident.Text, elementType))
                        {
                            Advance();
                            Advance();
                            auto sized =
                                MakeSizedArray(ident, IsEnumName(ident.Text) ? ValueType::Int : elementType);
                            Consume(TokenKind::LParen, "配列の長さを '(長さ)' で指定してください");
                            ParseArgumentList(sized->Arguments);
                            return sized;
                        }
                    }

                    // Component query on self: GetComponent<T>(), HasComponent<T>(), AddComponent<T>()
                    ComponentQueryOp queryOp = ComponentQueryOp::Get;
                    if (TryMatchComponentQueryName(ident.Text, queryOp) && Check(TokenKind::Less))
                    {
                        const ValueType compType = ParseComponentTemplateArgument(ident);
                        auto queryNode = std::make_unique<ExprNode>();
                        queryNode->Kind = ExprKind::ComponentQuerySelf;
                        queryNode->Line = ident.Line;
                        queryNode->Column = ident.Column;
                        queryNode->QueryOp = queryOp;
                        queryNode->TargetType = compType;
                        return queryNode;
                    }

                    // Namespace static access: Input::..., World::..., Math::..., Debug::..., Key::...
                    if (Match(TokenKind::ColonColon))
                    {
                        if (!Check(TokenKind::Identifier))
                        {
                            ReportError(Peek(), "'::' の後にメンバ名が必要です");
                            auto fallback = std::make_unique<ExprNode>();
                            fallback->Kind = ExprKind::IntLiteral;
                            return fallback;
                        }
                        const Token memberName = Advance();
                        if (Match(TokenKind::LParen))
                        {
                            auto nsCall = std::make_unique<ExprNode>();
                            nsCall->Kind = ExprKind::NamespaceCall;
                            nsCall->Line = ident.Line;
                            nsCall->Column = ident.Column;
                            nsCall->TextA = ident.Text;
                            nsCall->TextB = memberName.Text;
                            ParseArgumentList(nsCall->Arguments);
                            return nsCall;
                        }
                        auto nsConst = std::make_unique<ExprNode>();
                        nsConst->Kind = ExprKind::NamespaceConst;
                        nsConst->Line = ident.Line;
                        nsConst->Column = ident.Column;
                        nsConst->TextA = ident.Text;
                        nsConst->TextB = memberName.Text;
                        return nsConst;
                    }

                    // Type constructor or function call: float3(...), float(...), int(...), UserFunc(...)
                    if (Match(TokenKind::LParen))
                    {
                        ValueType constructedType = ValueType::Void;
                        if (TryParseValueType(ident.Text, constructedType) && IsVectorType(constructedType))
                        {
                            auto vecNode = std::make_unique<ExprNode>();
                            vecNode->Kind = ExprKind::VectorConstruct;
                            vecNode->Line = ident.Line;
                            vecNode->Column = ident.Column;
                            vecNode->TargetType = constructedType;
                            ParseArgumentList(vecNode->Arguments);
                            return vecNode;
                        }
                        if (ident.Text == "float" || ident.Text == "int" || ident.Text == "bool" ||
                            ident.Text == "string")
                        {
                            TryParseValueType(ident.Text, constructedType);
                            auto castNode = std::make_unique<ExprNode>();
                            castNode->Kind = ExprKind::ScalarCast;
                            castNode->Line = ident.Line;
                            castNode->Column = ident.Column;
                            castNode->TargetType = constructedType;
                            ParseArgumentList(castNode->Arguments);
                            return castNode;
                        }

                        auto callNode = std::make_unique<ExprNode>();
                        callNode->Kind = ExprKind::UserCall;
                        callNode->Line = ident.Line;
                        callNode->Column = ident.Column;
                        callNode->TextA = ident.Text;
                        ParseArgumentList(callNode->Arguments);
                        return callNode;
                    }

                    auto varNode = std::make_unique<ExprNode>();
                    varNode->Kind = ExprKind::Identifier;
                    varNode->Line = ident.Line;
                    varNode->Column = ident.Column;
                    varNode->TextA = ident.Text;
                    return varNode;
                }

                const Token unexpected = Peek();
                ReportError(unexpected, "予期しないトークン '" + unexpected.Text + "' です");
                Advance();
                auto dummy = std::make_unique<ExprNode>();
                dummy->Kind = ExprKind::IntLiteral;
                dummy->Line = unexpected.Line;
                dummy->Column = unexpected.Column;
                return dummy;
            }
        };

        class BytecodeEmitter
        {
          private:
            const CompileStack m_Stack;
            struct LocalVar
            {
                std::string Name;
                ValueType Type = ValueType::Float;
                uint16_t Slot = 0;
                int ScopeDepth = 0;
                bool IsConst = false;
                int Line = 0; // 0: compiler-generated or a parameter, never reported as unused
                int Column = 0;
                mutable bool IsRead = false;
            };

            struct LoopContext
            {
                std::vector<uint32_t> BreakJumps;
                std::vector<uint32_t> ContinueJumps;
                uint32_t ContinueTarget = UINT32_MAX;
                bool SupportsContinue = true;
            };

            CompiledProgram& m_Program;
            std::vector<Diagnostic>& m_Diagnostics;
            std::unordered_map<std::string, uint16_t> m_GlobalLookup;
            // Borrow names from the finished parse tree, not the growing bytecode table.
            std::optional<std::unordered_map<std::string_view, int32_t>> m_FunctionLookup;
            std::optional<std::vector<uint32_t>> m_LiteralHashes;

            std::vector<LocalVar> m_Locals;
            int m_ScopeDepth = 0;
            uint16_t m_NextLocalSlot = 0;
            uint16_t m_MaxLocalSlots = 0;
            ValueType m_CurrentReturnType = ValueType::Void;
            bool m_InCoroutine = false;
            std::vector<LoopContext> m_LoopStack;
            const std::vector<ParsedEnumDecl>& m_Enums;
            const std::vector<ParsedFunctionDecl>* m_Functions = nullptr;
            std::unordered_map<std::string_view, int32_t> m_ConstantInts; // const int globals usable as case labels
            std::vector<Diagnostic> m_Warnings;
            // Instructions before this index may be jump targets or already patched: never fold across it.
            size_t m_FoldBarrier = 0;
            size_t m_InitializingGlobal = SIZE_MAX;

          public:
            BytecodeEmitter(CompiledProgram& program, std::vector<Diagnostic>& diagnostics,
                            const std::vector<ParsedEnumDecl>& enums)
                : m_Program(program), m_Diagnostics(diagnostics), m_Enums(enums)
            {
            }

            void AppendWarnings()
            {
                std::stable_sort(m_Warnings.begin(), m_Warnings.end(), [](const Diagnostic& a, const Diagnostic& b) {
                    return a.Line != b.Line ? a.Line < b.Line : a.Column < b.Column;
                });
                m_Diagnostics.insert(m_Diagnostics.end(), m_Warnings.begin(), m_Warnings.end());
                m_Warnings.clear();
            }

            bool CompileParsed(std::vector<ParsedGlobalDecl>& globals, std::vector<ParsedFunctionDecl>& functions)
            {
                m_Functions = &functions;
                // Blueprint graphs can generate hundreds of helpers. Keep small scripts allocation-free
                // for lookups and discard the index when compilation ends.
                m_Program.Functions.reserve(functions.size() + 1);
                if (functions.size() >= 64)
                {
                    m_FunctionLookup.emplace().reserve(functions.size() + 1);
                }

                // 1. Register function headers first so functions and global initializers can reference any function
                for (const auto& fn : functions)
                {
                    if (!RegisterFunctionName(fn.Name))
                    {
                        m_Diagnostics.push_back(
                            {fn.Line, fn.Column, false, "関数 '" + fn.Name + "' が重複して定義されています"});
                        continue;
                    }
                    CompiledFunctionInfo info{};
                    info.IsCoroutine = fn.IsCoroutine;
                    if (fn.IsCoroutine && (fn.Name == "OnStart" || fn.Name == "OnUpdate" ||
                        fn.Name == "OnDestroy" || fn.Name == "OnFixedUpdate" ||
                        fn.Name.starts_with("OnCollision") || fn.Name.starts_with("OnTrigger")))
                    {
                        ReportError(fn.Line, fn.Column, "イベント関数は void で宣言してください");
                    }
                    info.Name = fn.Name;
                    info.ReturnType = fn.ReturnType;
                    info.ParameterTypes = fn.ParamTypes;
                    info.ParameterNames = fn.ParamNames;
                    while (info.RequiredParameterCount < fn.ParamDefaults.size() &&
                           !fn.ParamDefaults[info.RequiredParameterCount])
                    {
                        ++info.RequiredParameterCount;
                    }
                    m_Program.Functions.push_back(std::move(info));
                }

                // 2. Register globals, infer auto types, extract @editable metadata
                for (auto& g : globals)
                {
                    if (m_GlobalLookup.contains(g.Name))
                    {
                        m_Diagnostics.push_back(
                            {g.Line, g.Column, false, "グローバル変数 '" + g.Name + "' が重複して定義されています"});
                        continue;
                    }
                    if (g.Name == "self" || g.Name == "transform")
                    {
                        m_Diagnostics.push_back(
                            {g.Line, g.Column, false, "'" + g.Name + "' は組み込み変数名のため再宣言できません"});
                        continue;
                    }

                    ValueType resolvedType = g.DeclaredType;
                    if (g.IsAutoType)
                    {
                        if (g.Initializer)
                        {
                            resolvedType = InferExprType(*g.Initializer);
                        }
                        if (resolvedType == ValueType::Void)
                        {
                            m_Diagnostics.push_back(
                                {g.Line, g.Column, false, "変数 '" + g.Name + "' の型を推論できません"});
                            resolvedType = ValueType::Float;
                        }
                    }

                    const uint16_t slot = static_cast<uint16_t>(m_Program.Globals.size());
                    GlobalVariableInfo globalInfo{};
                    globalInfo.Name = g.Name;
                    globalInfo.Type = resolvedType;
                    globalInfo.Slot = slot;
                    globalInfo.IsConst = g.IsConst;
                    globalInfo.IsEditable = g.IsEditable;
                    m_Program.Globals.push_back(globalInfo);
                    m_GlobalLookup[g.Name] = slot;
                    g.DeclaredType = resolvedType;
                    int32_t constantInt = 0;
                    if (g.IsConst && resolvedType == ValueType::Int && g.Initializer &&
                        TryEvaluateCompileTimeInt(*g.Initializer, constantInt))
                    {
                        m_ConstantInts.emplace(g.Name, constantInt);
                    }

                    if (g.IsEditable && !IsComponentHandleType(resolvedType))
                    {
                        EditablePropertyInfo prop{};
                        prop.Name = g.Name;
                        prop.Type = resolvedType;
                        prop.GlobalSlot = slot;
                        prop.DefaultValue = MakeDefaultValueForType(resolvedType);
                        prop.HasRange = g.HasRange;
                        prop.MinValue = g.MinValue;
                        prop.MaxValue = g.MaxValue;
                        prop.IsColor = g.IsColor;
                        prop.Header = g.Header;
                        if (const auto* declaration = FindEnum(g.EnumName))
                        {
                            prop.EnumMembers = declaration->Members;
                        }

                        if (g.Initializer)
                        {
                            TryEvaluateCompileTimeConstant(*g.Initializer, resolvedType, prop.DefaultValue,
                                                           prop.DefaultString);
                        }
                        m_Program.EditableProperties.push_back(std::move(prop));
                    }
                }

                // 3. Emit synthetic `__init_globals` function
                {
                    ResetFunctionState(ValueType::Void);
                    const uint32_t initEntryIp = CurrentIp();
                    for (const auto& g : globals)
                    {
                        auto found = m_GlobalLookup.find(g.Name);
                        if (found == m_GlobalLookup.end())
                        {
                            continue;
                        }
                        const uint16_t slot = found->second;
                        const ValueType targetType = m_Program.Globals[slot].Type;
                        m_InitializingGlobal = slot;
                        if (g.Initializer)
                        {
                            HintArrayType(*g.Initializer, targetType);
                            WarnIntegerDivision(*g.Initializer, targetType);
                            const ValueType rhsType = EmitExpression(*g.Initializer, true);
                            EmitImplicitConversion(rhsType, targetType, g.Line, g.Column,
                                                   "グローバル変数 '", g.Name, "' の初期化");
                        }
                        else
                        {
                            EmitDefaultValue(targetType, g.Line);
                        }
                        Emit(OpCode::StoreGlobal, slot, 0, 0, g.Line);
                    }
                    m_InitializingGlobal = SIZE_MAX;
                    Emit(OpCode::Return, 0, 0, 0, 1);

                    CompiledFunctionInfo initFn{};
                    constexpr std::string_view initName = "__init_globals";
                    initFn.Name = initName;
                    initFn.ReturnType = ValueType::Void;
                    initFn.EntryIp = initEntryIp;
                    initFn.LocalSlotCount = m_MaxLocalSlots;
                    m_Program.InitGlobalsFunctionIndex = static_cast<int32_t>(m_Program.Functions.size());
                    m_Program.Functions.push_back(std::move(initFn));
                    if (m_FunctionLookup)
                    {
                        // The initializers above cannot see this function. A user declaration still wins.
                        m_FunctionLookup->try_emplace(initName, m_Program.InitGlobalsFunctionIndex);
                    }
                }

                // 4. Emit all user functions
                for (size_t fnIdx = 0; fnIdx < functions.size(); ++fnIdx)
                {
                    const auto& parsedFn = functions[fnIdx];
                    const int32_t registeredIdx = FindFunction(parsedFn.Name);
                    if (registeredIdx < 0)
                    {
                        continue;
                    }

                    ResetFunctionState(parsedFn.ReturnType);
                    m_InCoroutine = parsedFn.IsCoroutine;
                    const uint32_t entryIp = CurrentIp();

                    // Bind parameters to slots 0..N-1
                    m_ScopeDepth = 1;
                    for (size_t p = 0; p < parsedFn.ParamTypes.size(); ++p)
                    {
                        DeclareLocal(parsedFn.ParamNames[p], parsedFn.ParamTypes[p], false, parsedFn.Line,
                                     parsedFn.Column);
                    }

                    if (parsedFn.Body)
                    {
                        EmitStatements(parsedFn.Body->Statements);
                    }
                    for (const auto& local : m_Locals)
                    {
                        WarnIfUnused(local);
                    }
                    CurrentIp(); // a branch may end here

                    if (parsedFn.ReturnType != ValueType::Void)
                    {
                        if (ControlFlow::CanReachFunctionEnd(m_Program.Instructions, entryIp))
                        {
                            ReportError(parsedFn.Line, parsedFn.Column,
                                        "関数 '" + parsedFn.Name + "' に値を返さず終了する経路があります");
                        }
                    }
                    else
                    {
                        Emit(OpCode::Return, 0, 0, 0, parsedFn.Line);
                    }

                    m_Program.Functions[registeredIdx].EntryIp = entryIp;
                    m_Program.Functions[registeredIdx].LocalSlotCount = m_MaxLocalSlots;
                }

                WarnAboutLifecycleNames(functions);

                // 5. Cache lifecycle entry points
                m_Program.OnStartFunctionIndex = FindFunction("OnStart");
                if (m_Program.OnStartFunctionIndex >= 0)
                {
                    const auto& fn = m_Program.Functions[m_Program.OnStartFunctionIndex];
                    if (!fn.ParameterTypes.empty())
                    {
                        m_Diagnostics.push_back({1, 1, false, "OnStart() は引数なしで定義してください"});
                    }
                }

                m_Program.OnUpdateFunctionIndex = FindFunction("OnUpdate");
                if (m_Program.OnUpdateFunctionIndex >= 0)
                {
                    const auto& fn = m_Program.Functions[m_Program.OnUpdateFunctionIndex];
                    if (fn.ParameterTypes.size() == 1 && fn.ParameterTypes[0] == ValueType::Float)
                    {
                        m_Program.OnUpdateTakesDeltaTime = true;
                    }
                    else if (fn.ParameterTypes.empty())
                    {
                        m_Program.OnUpdateTakesDeltaTime = false;
                    }
                    else
                    {
                        m_Diagnostics.push_back(
                            {1, 1, false, "OnUpdate は OnUpdate(float dt) または OnUpdate() として定義してください"});
                    }
                }

                m_Program.OnDestroyFunctionIndex = FindFunction("OnDestroy");
                if (m_Program.OnDestroyFunctionIndex >= 0)
                {
                    const auto& fn = m_Program.Functions[m_Program.OnDestroyFunctionIndex];
                    if (!fn.ParameterTypes.empty())
                    {
                        m_Diagnostics.push_back({1, 1, false, "OnDestroy() は引数なしで定義してください"});
                    }
                }

                m_Program.OnFixedUpdateFunctionIndex = FindFunction("OnFixedUpdate");
                if (m_Program.OnFixedUpdateFunctionIndex >= 0)
                {
                    const auto& fn = m_Program.Functions[m_Program.OnFixedUpdateFunctionIndex];
                    if (fn.ParameterTypes.size() == 1 && fn.ParameterTypes[0] == ValueType::Float)
                    {
                        m_Program.OnFixedUpdateTakesDeltaTime = true;
                    }
                    else if (fn.ParameterTypes.empty())
                    {
                        m_Program.OnFixedUpdateTakesDeltaTime = false;
                    }
                    else
                    {
                        m_Diagnostics.push_back({1, 1, false,
                                                 "OnFixedUpdate は OnFixedUpdate(float dt) または OnFixedUpdate() "
                                                 "として定義してください"});
                    }
                }

                for (size_t index = 0; index < m_Program.ContactCallbacks.size(); ++index)
                {
                    ResolveContactCallback(static_cast<ContactCallback>(index));
                }

                return !HasErrors();
            }

            // OnCollisionEnter などを探し、引数の形を確かめる。
            // 衝突系は ()、(Entity other)、(Entity other, float3 point, float3 normal) を受け付ける。
            // トリガー系は接触点を持たないので ()、(Entity other) だけ。
            void ResolveContactCallback(ContactCallback callback)
            {
                const char* name = GetContactCallbackName(callback);
                ContactCallbackEntry& entry = m_Program.ContactCallbacks[static_cast<size_t>(callback)];
                entry = {};
                const int32_t functionIndex = FindFunction(name);
                if (functionIndex < 0)
                {
                    return;
                }

                const bool isTrigger = callback == ContactCallback::TriggerEnter ||
                                       callback == ContactCallback::TriggerStay ||
                                       callback == ContactCallback::TriggerExit;
                const auto& parameters = m_Program.Functions[static_cast<size_t>(functionIndex)].ParameterTypes;
                const bool noArguments = parameters.empty();
                const bool otherOnly = parameters.size() == 1 && parameters[0] == ValueType::Entity;
                const bool withContact = !isTrigger && parameters.size() == 3 && parameters[0] == ValueType::Entity &&
                                         parameters[1] == ValueType::Float3 && parameters[2] == ValueType::Float3;
                if (!noArguments && !otherOnly && !withContact)
                {
                    std::string message = std::string(name) + " は " + name + "()、" + name + "(Entity other)";
                    if (!isTrigger)
                    {
                        message += "、" + std::string(name) + "(Entity other, float3 point, float3 normal)";
                    }
                    message += " のいずれかで定義してください";
                    m_Diagnostics.push_back({1, 1, false, message});
                    return;
                }
                entry.FunctionIndex = functionIndex;
                entry.ArgumentCount = static_cast<uint8_t>(parameters.size());
            }

          private:
            bool RegisterFunctionName(const std::string& name)
            {
                if (!m_FunctionLookup)
                {
                    return m_Program.FindFunction(name) < 0;
                }
                const auto index = static_cast<int32_t>(m_Program.Functions.size());
                return m_FunctionLookup->try_emplace(name, index).second;
            }

            int32_t FindFunction(const std::string& name) const
            {
                if (!m_FunctionLookup)
                {
                    return m_Program.FindFunction(name);
                }
                const auto it = m_FunctionLookup->find(name);
                return it == m_FunctionLookup->end() ? -1 : it->second;
            }

            bool HasErrors() const
            {
                for (const auto& d : m_Diagnostics)
                {
                    if (!d.IsWarning)
                    {
                        return true;
                    }
                }
                return false;
            }

            void ReportError(int line, int column, const std::string& message)
            {
                m_Diagnostics.push_back({line, column, false, message});
            }

            void ReportWarning(int line, int column, const std::string& message)
            {
                m_Warnings.push_back({line, column, true, message});
            }

            void WarnIfUnused(const LocalVar& local)
            {
                if (local.Line > 0 && !local.IsRead && !local.Name.starts_with('_'))
                {
                    ReportWarning(local.Line, local.Column, "ローカル変数 '" + local.Name + "' の値は使われていません");
                }
            }

            const int32_t* FindEnumMember(const std::string& enumName, const std::string& member) const
            {
                for (const auto& declaration : m_Enums)
                {
                    if (declaration.Name == enumName)
                    {
                        for (const auto& [name, value] : declaration.Members)
                        {
                            if (name == member)
                            {
                                return &value;
                            }
                        }
                    }
                }
                return nullptr;
            }

            const ParsedEnumDecl* FindEnum(const std::string& name) const
            {
                for (const auto& declaration : m_Enums)
                {
                    if (declaration.Name == name)
                    {
                        return &declaration;
                    }
                }
                return nullptr;
            }

            std::string SuggestVariable(const std::string& name) const
            {
                NameSuggestion suggestion(name);
                for (const auto& local : m_Locals)
                {
                    suggestion.Consider(local.Name);
                }
                for (const auto& global : m_Program.Globals)
                {
                    suggestion.Consider(global.Name);
                }
                suggestion.Consider("transform");
                suggestion.Consider("self");
                suggestion.Consider("true");
                suggestion.Consider("false");
                return suggestion.Text();
            }

            std::string SuggestFunction(const std::string& name) const
            {
                NameSuggestion suggestion(name);
                for (const auto& function : m_Program.Functions)
                {
                    suggestion.Consider(function.Name);
                }
                suggestion.Consider("wait");
                return suggestion.Text();
            }

            static std::string SuggestStaticMember(const std::string& namespaceName, const std::string& name)
            {
                NameSuggestion suggestion(name);
                for (const auto& entry : ApiCatalog::GetStaticFunctions())
                {
                    if (entry.NamespaceName == namespaceName)
                    {
                        suggestion.Consider(entry.FunctionName);
                    }
                }
                for (const auto& entry : ApiCatalog::GetStaticConstants())
                {
                    if (entry.NamespaceName == namespaceName)
                    {
                        suggestion.Consider(entry.ConstantName);
                    }
                }
                return suggestion.Text();
            }

            static std::string SuggestMember(ValueType owner, const std::string& name)
            {
                NameSuggestion suggestion(name);
                for (const auto& entry : ApiCatalog::GetMemberFields())
                {
                    if (entry.OwnerType == owner)
                    {
                        suggestion.Consider(entry.FieldName);
                    }
                }
                for (const auto& entry : ApiCatalog::GetMemberMethods())
                {
                    if (entry.OwnerType == owner)
                    {
                        suggestion.Consider(entry.MethodName);
                    }
                }
                return suggestion.Text();
            }

            // Overload mismatch: show what was passed and what is accepted.
            template <typename Signature>
            std::string DescribeMismatch(const std::vector<const Signature*>& candidates,
                                         const std::vector<std::unique_ptr<ExprNode>>& arguments) const
            {
                std::string text = "（渡した型: ";
                for (size_t i = 0; i < arguments.size(); ++i)
                {
                    text += (i ? ", " : "") + std::string(GetValueTypeName(InferExprType(*arguments[i])));
                }
                text += arguments.empty() ? "なし、使える形: " : "、使える形: ";
                for (size_t i = 0; i < candidates.size(); ++i)
                {
                    text += (i ? " / " : "") + candidates[i]->DisplaySignature;
                }
                return text + "）";
            }

            void ResetFunctionState(ValueType returnType)
            {
                m_Locals.clear();
                m_ScopeDepth = 0;
                m_NextLocalSlot = 0;
                m_MaxLocalSlots = 0;
                m_CurrentReturnType = returnType;
                m_LoopStack.clear();
                m_FoldBarrier = m_Program.Instructions.size();
            }

            void BeginScope()
            {
                ++m_ScopeDepth;
            }

            void EndScope()
            {
                while (!m_Locals.empty() && m_Locals.back().ScopeDepth >= m_ScopeDepth)
                {
                    WarnIfUnused(m_Locals.back());
                    m_Locals.pop_back();
                }
                if (m_Locals.empty())
                {
                    m_NextLocalSlot = 0;
                }
                else
                {
                    m_NextLocalSlot = static_cast<uint16_t>(m_Locals.back().Slot + 1);
                }
                --m_ScopeDepth;
            }

            uint16_t DeclareLocal(const std::string& name, ValueType type, bool isConst, int line, int column)
            {
                if (name == "self" || name == "transform")
                {
                    ReportError(line, column, "'" + name + "' は組み込み変数名のためローカル変数に使用できません");
                }
                for (int i = static_cast<int>(m_Locals.size()) - 1; i >= 0; --i)
                {
                    if (m_Locals[i].ScopeDepth < m_ScopeDepth)
                    {
                        break;
                    }
                    if (m_Locals[i].Name == name)
                    {
                        ReportError(line, column, "同じスコープ内で変数 '" + name + "' が重複して宣言されています");
                        return m_Locals[i].Slot;
                    }
                }
                const uint16_t slot = m_NextLocalSlot++;
                if (m_NextLocalSlot > m_MaxLocalSlots)
                {
                    m_MaxLocalSlots = m_NextLocalSlot;
                }
                m_Locals.push_back({name, type, slot, m_ScopeDepth, isConst});
                return slot;
            }

            // The variable just declared was written by the user: report it if nothing reads it.
            void TrackUnused(const StmtNode& stmt)
            {
                m_Locals.back().Line = stmt.Line;
                m_Locals.back().Column = stmt.Column;
            }

            const LocalVar* FindLocal(const std::string& name) const
            {
                for (int i = static_cast<int>(m_Locals.size()) - 1; i >= 0; --i)
                {
                    if (m_Locals[i].Name == name)
                    {
                        return &m_Locals[i];
                    }
                }
                return nullptr;
            }

            const GlobalVariableInfo* FindGlobal(const std::string& name) const
            {
                auto it = m_GlobalLookup.find(name);
                if (it != m_GlobalLookup.end())
                {
                    return &m_Program.Globals[it->second];
                }
                return nullptr;
            }

            uint32_t EmitFalseBranch(ExprNode& condition, int line)
            {
                if (condition.Kind == ExprKind::BoolLiteral)
                {
                    // Keep the patch site and source line even for unconditional branches.
                    return Emit(condition.BoolVal ? OpCode::Nop : OpCode::Jump, 0, 0, 0, line);
                }
                EmitConditionAsBool(condition);
                return Emit(OpCode::JumpIfFalse, 0, 0, 0, line);
            }

            // The next instruction becomes a possible jump target.
            uint32_t CurrentIp()
            {
                m_FoldBarrier = m_Program.Instructions.size();
                return static_cast<uint32_t>(m_Program.Instructions.size());
            }

            static bool AcceptsDirectOperand(OpCode op)
            {
                switch (op)
                {
                    case OpCode::AddInt:
                    case OpCode::SubInt:
                    case OpCode::MulInt:
                    case OpCode::DivInt:
                    case OpCode::ModInt:
                    case OpCode::AddFloat:
                    case OpCode::SubFloat:
                    case OpCode::MulFloat:
                    case OpCode::DivFloat:
                    case OpCode::AddVec:
                    case OpCode::SubVec:
                    case OpCode::MulVecScalar:
                    case OpCode::EqInt:
                    case OpCode::NeqInt:
                    case OpCode::LtInt:
                    case OpCode::LeInt:
                    case OpCode::GtInt:
                    case OpCode::GeInt:
                    case OpCode::LtFloat:
                    case OpCode::LeFloat:
                    case OpCode::GtFloat:
                    case OpCode::GeFloat:
                        return true;
                    default:
                        return false;
                }
            }

            const Value* FoldableConstant(size_t fromEnd) const
            {
                const auto& code = m_Program.Instructions;
                if (code.size() < fromEnd || code.size() - fromEnd < m_FoldBarrier ||
                    code[code.size() - fromEnd].Op != OpCode::PushConst)
                {
                    return nullptr;
                }
                return &m_Program.Constants[code[code.size() - fromEnd].OperandA];
            }

            // Replace the last `count` PushConst instructions. Their constants were added in order just before.
            void ReplaceConstants(size_t count, const Value& value, int line)
            {
                for (size_t i = 0; i < count; ++i)
                {
                    if (m_Program.Instructions.back().OperandA + 1 == m_Program.Constants.size())
                    {
                        m_Program.Constants.pop_back();
                    }
                    m_Program.Instructions.pop_back();
                }
                Instruction push{};
                push.Op = OpCode::PushConst;
                push.OperandA = AddConstant(value);
                push.SourceLine = line;
                m_Program.Instructions.push_back(push);
            }

            // Evaluate operations on constants with the VM's rules. Anything that would raise a runtime
            // error (overflow, division by zero) is left for the VM to report.
            bool TryFold(OpCode op, uint32_t operandA, uint16_t operandB, int line)
            {
                const Value* last = FoldableConstant(1);
                if (!last)
                {
                    return false;
                }
                const Value b = *last;
                switch (op)
                {
                    case OpCode::IntToFloat:
                        ReplaceConstants(1, Value::MakeFloat(static_cast<float>(b.IntValue)), line);
                        return true;
                    case OpCode::NegateInt:
                        if (b.IntValue == INT32_MIN)
                        {
                            return false;
                        }
                        ReplaceConstants(1, Value::MakeInt(-b.IntValue), line);
                        return true;
                    case OpCode::NegateFloat:
                        ReplaceConstants(1, Value::MakeFloat(-b.VectorValue[0]), line);
                        return true;
                    case OpCode::BitNotInt:
                        ReplaceConstants(1, Value::MakeInt(~b.IntValue), line);
                        return true;
                    case OpCode::ConstructFloat2:
                    case OpCode::ConstructFloat3:
                    case OpCode::ConstructFloat4: {
                        const uint32_t dimension = 2 + static_cast<uint32_t>(op) -
                                                   static_cast<uint32_t>(OpCode::ConstructFloat2);
                        if (operandA != 1 && operandA != dimension)
                        {
                            return false; // float4(float3, float)
                        }
                        Value vector{};
                        vector.Type = static_cast<ValueType>(static_cast<uint32_t>(ValueType::Float2) + dimension - 2);
                        for (uint32_t i = 0; i < dimension; ++i)
                        {
                            const Value* component = FoldableConstant(operandA == 1 ? 1 : dimension - i);
                            if (!component || component->Type != ValueType::Float)
                            {
                                return false;
                            }
                            vector.VectorValue[i] = component->VectorValue[0];
                        }
                        ReplaceConstants(operandA == 1 ? 1 : dimension, vector, line);
                        return true;
                    }
                    default:
                        break;
                }

                const Value* first = FoldableConstant(2);
                if (!first)
                {
                    return false;
                }
                const Value a = *first;
                int64_t integer = 0;
                switch (op)
                {
                    case OpCode::AddInt:
                        integer = static_cast<int64_t>(a.IntValue) + b.IntValue;
                        break;
                    case OpCode::SubInt:
                        integer = static_cast<int64_t>(a.IntValue) - b.IntValue;
                        break;
                    case OpCode::MulInt:
                        integer = static_cast<int64_t>(a.IntValue) * b.IntValue;
                        break;
                    case OpCode::DivInt:
                    case OpCode::ModInt:
                        if (b.IntValue == 0)
                        {
                            return false;
                        }
                        integer = op == OpCode::DivInt ? static_cast<int64_t>(a.IntValue) / b.IntValue
                                                       : static_cast<int64_t>(a.IntValue) % b.IntValue;
                        break;
                    case OpCode::BitAndInt:
                        integer = a.IntValue & b.IntValue;
                        break;
                    case OpCode::BitOrInt:
                        integer = a.IntValue | b.IntValue;
                        break;
                    case OpCode::BitXorInt:
                        integer = a.IntValue ^ b.IntValue;
                        break;
                    case OpCode::ShiftLeftInt:
                        if (b.IntValue < 0 || b.IntValue > 31)
                        {
                            return false;
                        }
                        integer = static_cast<int32_t>(static_cast<uint32_t>(a.IntValue) << b.IntValue);
                        break;
                    case OpCode::AddFloat:
                        ReplaceConstants(2, Value::MakeFloat(a.VectorValue[0] + b.VectorValue[0]), line);
                        return true;
                    case OpCode::SubFloat:
                        ReplaceConstants(2, Value::MakeFloat(a.VectorValue[0] - b.VectorValue[0]), line);
                        return true;
                    case OpCode::MulFloat:
                        ReplaceConstants(2, Value::MakeFloat(a.VectorValue[0] * b.VectorValue[0]), line);
                        return true;
                    case OpCode::DivFloat:
                        ReplaceConstants(2,
                                         Value::MakeFloat(std::fabs(b.VectorValue[0]) <= 1.0e-20f
                                                              ? 0.0f
                                                              : a.VectorValue[0] / b.VectorValue[0]),
                                         line);
                        return true;
                    case OpCode::ConcatString: {
                        const std::string joined = m_Program.StringLiterals[static_cast<size_t>(a.IntValue)] +
                                                   m_Program.StringLiterals[static_cast<size_t>(b.IntValue)];
                        ReplaceConstants(2, Value::MakeStringIndex(AddStringLiteral(joined)), line);
                        return true;
                    }
                    default:
                        static_cast<void>(operandB);
                        return false;
                }
                if (integer < INT32_MIN || integer > INT32_MAX)
                {
                    return false;
                }
                ReplaceConstants(2, Value::MakeInt(static_cast<int32_t>(integer)), line);
                return true;
            }

            uint32_t Emit(OpCode op, uint32_t operandA, uint16_t operandB, uint8_t flags, int line)
            {
                if (TryFold(op, operandA, operandB, line))
                {
                    return static_cast<uint32_t>(m_Program.Instructions.size() - 1);
                }
                // x + 1 and x < y read their right side straight from the constant or local variable.
                auto& code = m_Program.Instructions;
                if (AcceptsDirectOperand(op) && code.size() > m_FoldBarrier && code.back().SourceLine == line &&
                    (code.back().Op == OpCode::LoadLocal || code.back().Op == OpCode::PushConst) &&
                    code.back().OperandA <= UINT16_MAX)
                {
                    flags = code.back().Op == OpCode::LoadLocal ? Instruction::kLocalOperand
                                                                : Instruction::kConstantOperand;
                    operandB = static_cast<uint16_t>(code.back().OperandA);
                    code.pop_back();
                }
                Instruction inst{};
                inst.Op = op;
                inst.Flags = flags;
                inst.OperandB = operandB;
                inst.OperandA = operandA;
                inst.SourceLine = line;
                m_Program.Instructions.push_back(inst);
                return static_cast<uint32_t>(m_Program.Instructions.size() - 1);
            }

            void PatchJump(uint32_t instructionIndex, uint32_t targetIp)
            {
                m_Program.Instructions[instructionIndex].OperandA = targetIp;
            }

            uint32_t AddConstant(const Value& val)
            {
                const uint32_t index = static_cast<uint32_t>(m_Program.Constants.size());
                m_Program.Constants.push_back(val);
                return index;
            }

            int32_t AddStringLiteral(const std::string& str)
            {
                auto& literals = m_Program.StringLiterals;
                constexpr size_t minPoolSize = 128;
                constexpr size_t maxKeyBytes = 128;
                const auto hash = [](const std::string& value) {
                    return value.size() <= maxKeyBytes ? static_cast<uint32_t>(std::hash<std::string>{}(value)) : 0u;
                };

                // Avoid a separate allocation for small pools. For larger pools, compare compact keys first.
                if (!m_LiteralHashes && literals.size() > minPoolSize && str.size() <= maxKeyBytes)
                {
                    auto& hashes = m_LiteralHashes.emplace();
                    hashes.reserve(2 * minPoolSize);
                    for (const auto& literal : literals)
                    {
                        hashes.push_back(hash(literal));
                    }
                }

                // A zero key (including long strings) uses the original scan.
                const uint32_t key = m_LiteralHashes ? hash(str) : 0u;
                if (key != 0)
                {
                    const auto begin = m_LiteralHashes->cbegin();
                    const auto end = m_LiteralHashes->cend();
                    auto it = begin;
                    while ((it = std::find(it, end, key)) != end)
                    {
                        const auto index = static_cast<size_t>(it - begin);
                        // The key is only a filter; collisions must never merge different strings.
                        if (literals.at(index) == str)
                        {
                            return static_cast<int32_t>(index);
                        }
                        ++it;
                    }
                }
                else
                {
                    for (size_t i = 0; i < literals.size(); ++i)
                    {
                        if (literals[i] == str)
                        {
                            return static_cast<int32_t>(i);
                        }
                    }
                }
                if (m_LiteralHashes)
                {
                    // Append even for unfiltered text so the indices always match the pool.
                    m_LiteralHashes->push_back(key);
                }
                const int32_t index = static_cast<int32_t>(literals.size());
                literals.push_back(str);
                return index;
            }

            bool TryEvaluateCompileTimeFloat(const ExprNode& expr, float& outVal) const
            {
                if (expr.Kind == ExprKind::FloatLiteral)
                {
                    outVal = expr.FloatVal;
                    return true;
                }
                if (expr.Kind == ExprKind::IntLiteral)
                {
                    outVal = static_cast<float>(expr.IntVal);
                    return true;
                }
                if (expr.Kind == ExprKind::Unary && expr.Operator == TokenKind::Minus && expr.Left)
                {
                    float inner = 0.0f;
                    if (TryEvaluateCompileTimeFloat(*expr.Left, inner))
                    {
                        outVal = -inner;
                        return true;
                    }
                }
                return false;
            }

            bool TryEvaluateCompileTimeInt(const ExprNode& expr, int32_t& outVal) const
            {
                if (expr.Kind == ExprKind::IntLiteral)
                {
                    outVal = expr.IntVal;
                    return true;
                }
                if (expr.Kind == ExprKind::Unary && expr.Operator == TokenKind::Minus && expr.Left)
                {
                    int32_t inner = 0;
                    if (TryEvaluateCompileTimeInt(*expr.Left, inner) && inner != INT32_MIN)
                    {
                        outVal = -inner;
                        return true;
                    }
                }
                if (expr.Kind == ExprKind::Identifier && !FindLocal(expr.TextA))
                {
                    if (const auto it = m_ConstantInts.find(expr.TextA); it != m_ConstantInts.end())
                    {
                        outVal = it->second;
                        return true;
                    }
                }
                if (expr.Kind == ExprKind::NamespaceConst)
                {
                    if (const int32_t* member = FindEnumMember(expr.TextA, expr.TextB))
                    {
                        outVal = *member;
                        return true;
                    }
                    if (const auto* c = ApiCatalog::FindStaticConstant(expr.TextA, expr.TextB))
                    {
                        if (c->ValueData.Type == ValueType::Int)
                        {
                            outVal = c->ValueData.IntValue;
                            return true;
                        }
                    }
                }
                return false;
            }

            bool TryEvaluateCompileTimeConstant(const ExprNode& expr, ValueType expectedType, Value& outValue,
                                                std::string& outString)
            {
                if (expectedType == ValueType::Bool && expr.Kind == ExprKind::BoolLiteral)
                {
                    outValue = Value::MakeBool(expr.BoolVal);
                    return true;
                }
                if (expectedType == ValueType::Int)
                {
                    int32_t iv = 0;
                    if (TryEvaluateCompileTimeInt(expr, iv))
                    {
                        outValue = Value::MakeInt(iv);
                        return true;
                    }
                }
                if (expectedType == ValueType::Float)
                {
                    float fv = 0.0f;
                    if (TryEvaluateCompileTimeFloat(expr, fv))
                    {
                        outValue = Value::MakeFloat(fv);
                        return true;
                    }
                }
                if (expectedType == ValueType::String && expr.Kind == ExprKind::StringLiteral)
                {
                    outString = expr.TextA;
                    const int32_t strIdx = AddStringLiteral(expr.TextA);
                    outValue = Value::MakeStringIndex(strIdx);
                    return true;
                }
                if (IsVectorType(expectedType) && expr.Kind == ExprKind::VectorConstruct &&
                    expr.TargetType == expectedType)
                {
                    const int dim = GetVectorDimension(expectedType);
                    if (expr.Arguments.size() == 1)
                    {
                        float scalar = 0.0f;
                        if (TryEvaluateCompileTimeFloat(*expr.Arguments[0], scalar))
                        {
                            outValue = MakeDefaultValueForType(expectedType);
                            for (int i = 0; i < dim; ++i)
                            {
                                outValue.VectorValue[i] = scalar;
                            }
                            return true;
                        }
                    }
                    else if (static_cast<int>(expr.Arguments.size()) == dim)
                    {
                        outValue = MakeDefaultValueForType(expectedType);
                        for (int i = 0; i < dim; ++i)
                        {
                            if (!TryEvaluateCompileTimeFloat(*expr.Arguments[i], outValue.VectorValue[i]))
                            {
                                return false;
                            }
                        }
                        return true;
                    }
                }
                return false;
            }

            // Types do not change while an expression is emitted, so each node is resolved once. Overloads look
            // at their arguments again and again, which would otherwise grow exponentially with nesting.
            ValueType InferExprType(const ExprNode& expr) const
            {
                if (!expr.HasInferredType)
                {
                    expr.InferredType = ComputeExprType(expr);
                    expr.HasInferredType = expr.InferredType != ValueType::Void;
                }
                return expr.InferredType;
            }

            static bool IsImplicitlyConvertible(ValueType from, ValueType to)
            {
                return from == to || (from == ValueType::Int && to == ValueType::Float) ||
                       (from == ValueType::Entity && IsComponentHandleType(to));
            }

            // The type both branches of ?: (or all elements of [...]) convert to, or Void.
            static ValueType CommonType(ValueType a, ValueType b)
            {
                if (IsImplicitlyConvertible(b, a))
                {
                    return a;
                }
                return IsImplicitlyConvertible(a, b) ? b : ValueType::Void;
            }

            ValueType ComputeExprType(const ExprNode& expr) const
            {
                CheckDepth(m_Stack, expr.Line, expr.Column);
                switch (expr.Kind)
                {
                    case ExprKind::BoolLiteral:
                        return ValueType::Bool;

                    case ExprKind::IntLiteral:
                        return ValueType::Int;

                    case ExprKind::FloatLiteral:
                        return ValueType::Float;

                    case ExprKind::StringLiteral:
                        return ValueType::String;

                    case ExprKind::NullLiteral:
                        return ValueType::Entity;

                    case ExprKind::Self:
                        return ValueType::Entity;

                    case ExprKind::SelfTransform:
                        return ValueType::Transform;

                    case ExprKind::VectorConstruct:
                    case ExprKind::ScalarCast:
                        return expr.TargetType;

                    case ExprKind::ComponentQuerySelf:
                    case ExprKind::ComponentQueryEntity:
                        if (expr.QueryOp == ComponentQueryOp::Has)
                        {
                            return ValueType::Bool;
                        }
                        return expr.TargetType;

                    case ExprKind::NamespaceConst:
                        if (FindEnumMember(expr.TextA, expr.TextB))
                        {
                            return ValueType::Int;
                        }
                        if (const auto* c = ApiCatalog::FindStaticConstant(expr.TextA, expr.TextB))
                        {
                            return c->ValueData.Type;
                        }
                        return ValueType::Void;

                    case ExprKind::Conditional:
                        return CommonType(InferExprType(*expr.Arguments[0]), InferExprType(*expr.Arguments[1]));

                    case ExprKind::Index:
                        if (const ValueType array = InferExprType(*expr.Left); IsArrayType(array))
                        {
                            return ArrayElementType(array);
                        }
                        return ValueType::Void;

                    case ExprKind::SizedArray:
                        return expr.TargetType;

                    case ExprKind::ArrayLiteral: {
                        if (expr.TargetType != ValueType::Void)
                        {
                            return expr.TargetType;
                        }
                        ValueType element = ValueType::Void;
                        for (const auto& argument : expr.Arguments)
                        {
                            const ValueType type = InferExprType(*argument);
                            element = element == ValueType::Void ? type : CommonType(element, type);
                        }
                        return ArrayTypeOf(element);
                    }

                    case ExprKind::NamespaceCall: {
                        const auto candidates = ApiCatalog::FindStaticFunctions(expr.TextA, expr.TextB);
                        if (const auto* selected = SelectStaticFunction(candidates, expr.Arguments))
                        {
                            return selected->ReturnType;
                        }
                        return candidates.empty() ? ValueType::Void : candidates[0]->ReturnType;
                    }

                    case ExprKind::UserCall: {
                        const int32_t fnIdx = FindFunction(expr.TextA);
                        if (fnIdx >= 0)
                        {
                            return m_Program.Functions[fnIdx].ReturnType;
                        }
                        return ValueType::Void;
                    }

                    case ExprKind::Identifier:
                        if (const auto* local = FindLocal(expr.TextA))
                        {
                            return local->Type;
                        }
                        if (const auto* global = FindGlobal(expr.TextA))
                        {
                            return global->Type;
                        }
                        return ValueType::Void;

                    case ExprKind::MemberField:
                        if (expr.Left)
                        {
                            const ValueType owner = InferExprType(*expr.Left);
                            if (const auto* field = ApiCatalog::FindMemberField(owner, expr.TextA))
                            {
                                return field->FieldType;
                            }
                            uint16_t components = 0;
                            return SwizzleType(owner, expr.TextA, components);
                        }
                        return ValueType::Void;

                    case ExprKind::MemberMethod:
                        if (expr.Left)
                        {
                            const ValueType owner = InferExprType(*expr.Left);
                            const auto methods = ApiCatalog::FindMemberMethods(owner, expr.TextA);
                            if (const auto* selected = SelectOverload(methods, expr.Arguments))
                            {
                                return selected->ReturnType;
                            }
                            if (!methods.empty())
                            {
                                return methods[0]->ReturnType;
                            }
                        }
                        return ValueType::Void;

                    case ExprKind::Unary:
                        if (expr.Operator == TokenKind::Bang)
                        {
                            return ValueType::Bool;
                        }
                        if (expr.Left)
                        {
                            return InferExprType(*expr.Left);
                        }
                        return ValueType::Void;

                    case ExprKind::IncDec:
                        if (expr.Left)
                        {
                            return InferExprType(*expr.Left);
                        }
                        return ValueType::Void;

                    case ExprKind::Binary:
                        if (expr.Operator == TokenKind::EqualEqual || expr.Operator == TokenKind::BangEqual ||
                            expr.Operator == TokenKind::Less || expr.Operator == TokenKind::LessEqual ||
                            expr.Operator == TokenKind::Greater || expr.Operator == TokenKind::GreaterEqual ||
                            expr.Operator == TokenKind::AmpAmp || expr.Operator == TokenKind::PipePipe)
                        {
                            return ValueType::Bool;
                        }
                        if (expr.Left && expr.Right)
                        {
                            const ValueType lt = InferExprType(*expr.Left);
                            const ValueType rt = InferExprType(*expr.Right);
                            if (expr.Operator == TokenKind::Plus &&
                                (lt == ValueType::String || rt == ValueType::String))
                            {
                                return ValueType::String;
                            }
                            if (IsVectorType(lt))
                            {
                                return lt;
                            }
                            if (IsVectorType(rt))
                            {
                                return rt;
                            }
                            if (lt == ValueType::Float || rt == ValueType::Float)
                            {
                                return ValueType::Float;
                            }
                            return lt;
                        }
                        return ValueType::Void;

                    case ExprKind::Assign:
                        if (expr.Left)
                        {
                            return InferExprType(*expr.Left);
                        }
                        return ValueType::Void;
                }
                return ValueType::Void;
            }

            bool EmitImplicitConversion(ValueType fromType, ValueType toType, int line, int column,
                                        std::string_view contextPrefix, std::string_view name = "",
                                        std::string_view contextSuffix = "")
            {
                if (fromType == toType)
                {
                    return true;
                }
                if (fromType == ValueType::Int && toType == ValueType::Float)
                {
                    Emit(OpCode::IntToFloat, 0, 0, 0, line);
                    return true;
                }
                if (fromType == ValueType::Entity && IsComponentHandleType(toType))
                {
                    // Entity（null を含む）をコンポーネント型として渡す・返す・代入するときは、
                    // GetComponent<T>() と同じ変換で正しい型のハンドルにする。
                    // 変換しないと実行時の値が Entity 型のままになり、フィールドへのアクセスが必ず失敗する。
                    // null やコンポーネントを持たない Entity は無効なハンドルになる。
                    Emit(OpCode::GetComponentEntity, static_cast<uint32_t>(toType), 0, 0, line);
                    return true;
                }
                // Only a failed conversion needs an owned diagnostic label.
                std::string contextLabel(contextPrefix);
                contextLabel.append(name).append(contextSuffix);
                ReportError(line, column,
                            contextLabel + " で型が一致しません（期待: " + GetValueTypeName(toType) +
                                ", 実際: " + GetValueTypeName(fromType) + "）");
                return false;
            }

            void EmitDefaultValue(ValueType type, int line)
            {
                if (IsArrayType(type))
                {
                    Emit(OpCode::NewArray, static_cast<uint32_t>(type), 0, 0, line);
                    return;
                }
                Emit(OpCode::PushConst, AddConstant(MakeDefaultValueForType(type)), 0, 0, line);
            }

            // [] and [1, 2] get their element type from the variable, parameter or return type they initialize.
            static void HintArrayType(ExprNode& expr, ValueType target)
            {
                if (!IsArrayType(target))
                {
                    return;
                }
                if (expr.Kind == ExprKind::ArrayLiteral && expr.TargetType == ValueType::Void)
                {
                    expr.TargetType = target;
                    expr.HasInferredType = false;
                }
                else if (expr.Kind == ExprKind::Conditional)
                {
                    for (auto& branch : expr.Arguments)
                    {
                        HintArrayType(*branch, target);
                    }
                    expr.HasInferredType = false;
                }
            }

            void WarnIntegerDivision(const ExprNode& expr, ValueType target)
            {
                if (target == ValueType::Float && expr.Kind == ExprKind::Binary && expr.Operator == TokenKind::Slash &&
                    InferExprType(*expr.Left) == ValueType::Int && InferExprType(*expr.Right) == ValueType::Int)
                {
                    ReportWarning(expr.Line, expr.Column,
                                  "整数どうしの割り算なので小数は切り捨てられます。小数が必要なら 1.0f のように書いてください");
                }
            }

            // Functions the engine never calls because the name is slightly off.
            void WarnAboutLifecycleNames(const std::vector<ParsedFunctionDecl>& functions)
            {
                static constexpr const char* names[] = {"OnStart",         "OnUpdate",         "OnFixedUpdate",
                                                        "OnDestroy",       "OnCollisionEnter", "OnCollisionStay",
                                                        "OnCollisionExit", "OnTriggerEnter",   "OnTriggerStay",
                                                        "OnTriggerExit"};
                for (const auto& function : functions)
                {
                    const std::string_view written = function.Name;
                    const char* intended = nullptr;
                    for (const char* name : names)
                    {
                        if (written == name)
                        {
                            intended = nullptr;
                            break;
                        }
                        // Unity style without "On", or one typing mistake.
                        const std::string_view expected = name;
                        if (written.size() > expected.size() + 1 || written.size() + 2 < expected.size())
                        {
                            continue;
                        }
                        if (!intended && (written == expected.substr(2) ||
                                          (written.size() > 4 && NameDistance(written, expected) <= 1)))
                        {
                            intended = name;
                        }
                    }
                    if (!intended)
                    {
                        continue;
                    }
                    const auto index = static_cast<uint32_t>(FindFunction(function.Name));
                    const bool called = std::any_of(
                        m_Program.Instructions.begin(), m_Program.Instructions.end(), [index](const Instruction& code) {
                            return (code.Op == OpCode::CallUser || code.Op == OpCode::Schedule) &&
                                   code.OperandA == index;
                        });
                    if (!called)
                    {
                        ReportWarning(function.Line, function.Column,
                                      "関数 '" + function.Name + "' はエンジンから呼ばれません。'" + intended +
                                          "' の間違いではありませんか？");
                    }
                }
            }

            void EmitStatements(std::vector<std::unique_ptr<StmtNode>>& statements)
            {
                bool leaves = false;
                for (auto& statement : statements)
                {
                    const bool empty = statement->Kind == StmtKind::Block && statement->Statements.empty();
                    if (leaves && !empty)
                    {
                        ReportWarning(statement->Line, statement->Column, "この文には到達しません");
                        leaves = false; // once per block
                    }
                    EmitStatement(*statement);
                    leaves |= statement->Kind == StmtKind::Return || statement->Kind == StmtKind::Break ||
                              statement->Kind == StmtKind::Continue;
                }
            }

            // while (true) without break, return or wait never gives control back.
            void WarnIfEndless(const StmtNode& stmt, uint32_t begin)
            {
                const bool always = !stmt.Condition || (stmt.Condition->Kind == ExprKind::BoolLiteral && stmt.Condition->BoolVal);
                if (!always || !m_LoopStack.back().BreakJumps.empty())
                {
                    return;
                }
                const auto& code = m_Program.Instructions;
                const bool leaves = std::any_of(code.begin() + begin, code.end(), [](const Instruction& instruction) {
                    return instruction.Op == OpCode::Return || instruction.Op == OpCode::Wait;
                });
                if (!leaves)
                {
                    ReportWarning(stmt.Line, stmt.Column,
                                  "このループは終わりません（break か return、coroutine なら wait が必要です）");
                }
            }

            void EmitConditionAsBool(ExprNode& condExpr)
            {
                if (condExpr.Kind == ExprKind::Assign && condExpr.Operator == TokenKind::Equal)
                {
                    ReportWarning(condExpr.Line, condExpr.Column, "条件の中で代入しています。比較なら '==' を使ってください");
                }
                const ValueType condType = EmitExpression(condExpr, true);
                if (condType == ValueType::Bool)
                {
                    return;
                }
                if (condType == ValueType::Int || condType == ValueType::Float || IsHandleType(condType))
                {
                    Emit(OpCode::ToBool, 0, 0, 0, condExpr.Line);
                    return;
                }
                ReportError(condExpr.Line, condExpr.Column,
                            "条件式に '" + std::string(GetValueTypeName(condType)) + "' 型は使用できません");
            }

            void EmitStatement(StmtNode& stmt)
            {
                CheckDepth(m_Stack, stmt.Line, stmt.Column);
                switch (stmt.Kind)
                {
                    case StmtKind::Block: {
                        BeginScope();
                        EmitStatements(stmt.Statements);
                        EndScope();
                        break;
                    }

                    case StmtKind::VarDecl: {
                        EmitVarDeclaration(stmt);
                        break;
                    }

                    case StmtKind::If: {
                        if (stmt.HasConditionBinding)
                        {
                            BeginScope();
                            ValueType initType = ValueType::Float;
                            if (stmt.InitExpr)
                            {
                                initType = EmitExpression(*stmt.InitExpr, true);
                            }
                            else
                            {
                                const uint32_t zeroIdx = AddConstant(Value::MakeInt(0));
                                Emit(OpCode::PushConst, zeroIdx, 0, 0, stmt.Line);
                            }

                            ValueType varType = stmt.DeclaredType;
                            if (stmt.IsAutoType)
                            {
                                varType = initType;
                            }
                            else
                            {
                                EmitImplicitConversion(initType, varType, stmt.Line, stmt.Column,
                                                       "if 条件内の変数 '", stmt.DeclaredName, "'");
                            }
                            if (varType == ValueType::Void)
                            {
                                ReportError(stmt.Line, stmt.Column,
                                            "if 条件内の変数 '" + stmt.DeclaredName + "' に void は代入できません");
                                varType = ValueType::Bool;
                            }

                            const uint16_t slot =
                                DeclareLocal(stmt.DeclaredName, varType, stmt.IsConst, stmt.Line, stmt.Column);
                            Emit(OpCode::StoreLocal, slot, 1, 0, stmt.Line); // Keep value on stack for bool test
                            if (varType != ValueType::Bool)
                            {
                                Emit(OpCode::ToBool, 0, 0, 0, stmt.Line);
                            }

                            const uint32_t jumpToElse = Emit(OpCode::JumpIfFalse, 0, 0, 0, stmt.Line);
                            if (stmt.ThenBranch)
                            {
                                EmitStatement(*stmt.ThenBranch);
                            }
                            if (stmt.ElseBranch)
                            {
                                const uint32_t jumpOverElse = Emit(OpCode::Jump, 0, 0, 0, stmt.Line);
                                PatchJump(jumpToElse, CurrentIp());
                                EmitStatement(*stmt.ElseBranch);
                                PatchJump(jumpOverElse, CurrentIp());
                            }
                            else
                            {
                                PatchJump(jumpToElse, CurrentIp());
                            }
                            EndScope();
                        }
                        else
                        {
                            const uint32_t jumpToElse = EmitFalseBranch(*stmt.Condition, stmt.Line);
                            if (stmt.ThenBranch)
                            {
                                EmitStatement(*stmt.ThenBranch);
                            }
                            if (stmt.ElseBranch)
                            {
                                const uint32_t jumpOverElse = Emit(OpCode::Jump, 0, 0, 0, stmt.Line);
                                PatchJump(jumpToElse, CurrentIp());
                                EmitStatement(*stmt.ElseBranch);
                                PatchJump(jumpOverElse, CurrentIp());
                            }
                            else
                            {
                                PatchJump(jumpToElse, CurrentIp());
                            }
                        }
                        break;
                    }

                    case StmtKind::While: {
                        const uint32_t loopStartIp = CurrentIp();
                        m_LoopStack.push_back({{}, {}, loopStartIp, true});

                        const uint32_t exitJump = EmitFalseBranch(*stmt.Condition, stmt.Line);

                        if (stmt.ThenBranch)
                        {
                            EmitStatement(*stmt.ThenBranch);
                        }
                        Emit(OpCode::Jump, loopStartIp, 0, 0, stmt.Line);
                        WarnIfEndless(stmt, loopStartIp);

                        const uint32_t loopEndIp = CurrentIp();
                        PatchJump(exitJump, loopEndIp);
                        for (uint32_t brk : m_LoopStack.back().BreakJumps)
                        {
                            PatchJump(brk, loopEndIp);
                        }
                        for (uint32_t cnt : m_LoopStack.back().ContinueJumps)
                        {
                            PatchJump(cnt, loopStartIp);
                        }
                        m_LoopStack.pop_back();
                        break;
                    }

                    case StmtKind::DoWhile: {
                        const uint32_t loopStartIp = CurrentIp();
                        m_LoopStack.push_back({{}, {}, UINT32_MAX, true});
                        if (stmt.ThenBranch)
                        {
                            EmitStatement(*stmt.ThenBranch);
                        }
                        const uint32_t conditionIp = CurrentIp();
                        const uint32_t exitJump = EmitFalseBranch(*stmt.Condition, stmt.Line);
                        Emit(OpCode::Jump, loopStartIp, 0, 0, stmt.Line);
                        WarnIfEndless(stmt, loopStartIp);

                        const uint32_t loopEndIp = CurrentIp();
                        PatchJump(exitJump, loopEndIp);
                        for (uint32_t brk : m_LoopStack.back().BreakJumps)
                        {
                            PatchJump(brk, loopEndIp);
                        }
                        for (uint32_t cnt : m_LoopStack.back().ContinueJumps)
                        {
                            PatchJump(cnt, conditionIp);
                        }
                        m_LoopStack.pop_back();
                        break;
                    }

                    case StmtKind::ForEach: {
                        BeginScope();
                        ValueType arrayType = EmitExpression(*stmt.InitExpr, true);
                        if (!IsArrayType(arrayType))
                        {
                            ReportError(stmt.InitExpr->Line, stmt.InitExpr->Column,
                                        "型 '" + std::string(GetValueTypeName(arrayType)) +
                                            "' は順に取り出せません。配列を指定してください");
                            arrayType = ValueType::FloatArray;
                        }
                        const uint16_t arraySlot =
                            DeclareLocal("__foreach_array", arrayType, true, stmt.Line, stmt.Column);
                        Emit(OpCode::StoreLocal, arraySlot, 0, 0, stmt.Line);
                        const uint16_t indexSlot =
                            DeclareLocal("__foreach_index", ValueType::Int, true, stmt.Line, stmt.Column);
                        Emit(OpCode::PushConst, AddConstant(Value::MakeInt(0)), 0, 0, stmt.Line);
                        Emit(OpCode::StoreLocal, indexSlot, 0, 0, stmt.Line);

                        // The length is read every time: the body may add or remove elements.
                        const uint32_t conditionIp = CurrentIp();
                        m_LoopStack.push_back({{}, {}, UINT32_MAX, true});
                        Emit(OpCode::LoadLocal, indexSlot, 0, 0, stmt.Line);
                        Emit(OpCode::LoadLocal, arraySlot, 0, 0, stmt.Line);
                        Emit(OpCode::ArrayLength, 0, 0, 0, stmt.Line);
                        Emit(OpCode::LtInt, 0, 0, 0, stmt.Line);
                        const uint32_t exitJump = Emit(OpCode::JumpIfFalse, 0, 0, 0, stmt.Line);

                        BeginScope();
                        const ValueType elementType = ArrayElementType(arrayType);
                        const ValueType variableType = stmt.IsAutoType ? elementType : stmt.DeclaredType;
                        Emit(OpCode::LoadLocal, arraySlot, 0, 0, stmt.Line);
                        Emit(OpCode::LoadLocal, indexSlot, 0, 0, stmt.Line);
                        Emit(OpCode::LoadElement, 0, 0, 0, stmt.Line);
                        EmitImplicitConversion(elementType, variableType, stmt.Line, stmt.Column, "変数 '",
                                               stmt.DeclaredName, "' への取り出し");
                        const uint16_t valueSlot =
                            DeclareLocal(stmt.DeclaredName, variableType, stmt.IsConst, stmt.Line, stmt.Column);
                        Emit(OpCode::StoreLocal, valueSlot, 0, 0, stmt.Line);
                        if (stmt.ThenBranch)
                        {
                            EmitStatement(*stmt.ThenBranch);
                        }
                        EndScope();

                        const uint32_t nextIp = CurrentIp();
                        Emit(OpCode::LoadLocal, indexSlot, 0, 0, stmt.Line);
                        Emit(OpCode::PushConst, AddConstant(Value::MakeInt(1)), 0, 0, stmt.Line);
                        Emit(OpCode::AddInt, 0, 0, 0, stmt.Line);
                        Emit(OpCode::StoreLocal, indexSlot, 0, 0, stmt.Line);
                        Emit(OpCode::Jump, conditionIp, 0, 0, stmt.Line);

                        const uint32_t endIp = CurrentIp();
                        PatchJump(exitJump, endIp);
                        for (uint32_t brk : m_LoopStack.back().BreakJumps)
                        {
                            PatchJump(brk, endIp);
                        }
                        for (uint32_t cnt : m_LoopStack.back().ContinueJumps)
                        {
                            PatchJump(cnt, nextIp);
                        }
                        m_LoopStack.pop_back();
                        EndScope();
                        break;
                    }

                    case StmtKind::For: {
                        BeginScope();
                        if (stmt.InitStmt)
                        {
                            EmitStatement(*stmt.InitStmt);
                        }

                        const uint32_t condIp = CurrentIp();
                        m_LoopStack.push_back({{}, {}, UINT32_MAX, true});

                        uint32_t exitJump = UINT32_MAX;
                        if (stmt.Condition)
                        {
                            exitJump = EmitFalseBranch(*stmt.Condition, stmt.Line);
                        }

                        if (stmt.ThenBranch)
                        {
                            EmitStatement(*stmt.ThenBranch);
                        }

                        const uint32_t iterIp = CurrentIp();
                        if (stmt.IterExpr)
                        {
                            EmitExpression(*stmt.IterExpr, false);
                        }
                        Emit(OpCode::Jump, condIp, 0, 0, stmt.Line);
                        WarnIfEndless(stmt, condIp);

                        const uint32_t endIp = CurrentIp();
                        if (exitJump != UINT32_MAX)
                        {
                            PatchJump(exitJump, endIp);
                        }
                        for (uint32_t brk : m_LoopStack.back().BreakJumps)
                        {
                            PatchJump(brk, endIp);
                        }
                        for (uint32_t cnt : m_LoopStack.back().ContinueJumps)
                        {
                            PatchJump(cnt, iterIp);
                        }
                        m_LoopStack.pop_back();
                        EndScope();
                        break;
                    }

                    case StmtKind::Switch: {
                        const ValueType switchType = EmitExpression(*stmt.Condition, true);
                        if (switchType != ValueType::Int)
                        {
                            ReportError(stmt.Line, stmt.Column, "'switch' の条件式には int 型を指定してください");
                        }
                        BeginScope();
                        const uint16_t tempSwitchSlot =
                            DeclareLocal("__switch_val", ValueType::Int, true, stmt.Line, stmt.Column);
                        Emit(OpCode::StoreLocal, tempSwitchSlot, 0, 0, stmt.Line);

                        m_LoopStack.push_back({{}, {}, UINT32_MAX, false});

                        std::vector<uint32_t> caseBodyJumpPatches;
                        caseBodyJumpPatches.resize(stmt.Cases.size(), UINT32_MAX);
                        int defaultCaseIndex = -1;
                        std::vector<int32_t> seenCases;

                        for (size_t i = 0; i < stmt.Cases.size(); ++i)
                        {
                            const auto& clause = stmt.Cases[i];
                            if (clause.IsDefault)
                            {
                                defaultCaseIndex = static_cast<int>(i);
                                continue;
                            }
                            int32_t caseConstant = 0;
                            if (!clause.MatchExpr || !TryEvaluateCompileTimeInt(*clause.MatchExpr, caseConstant))
                            {
                                ReportError(clause.Line, clause.Column, "'case' ラベルには int 定数を指定してください");
                            }
                            if (std::find(seenCases.begin(), seenCases.end(), caseConstant) != seenCases.end())
                            {
                                ReportError(clause.Line, clause.Column,
                                            "'case' の値 " + std::to_string(caseConstant) + " が重複しています");
                            }
                            seenCases.push_back(caseConstant);
                            Emit(OpCode::LoadLocal, tempSwitchSlot, 0, 0, clause.Line);
                            const uint32_t cIdx = AddConstant(Value::MakeInt(caseConstant));
                            Emit(OpCode::PushConst, cIdx, 0, 0, clause.Line);
                            Emit(OpCode::EqInt, 0, 0, 0, clause.Line);
                            caseBodyJumpPatches[i] = Emit(OpCode::JumpIfTrue, 0, 0, 0, clause.Line);
                        }

                        const uint32_t jumpToDefaultOrEnd = Emit(OpCode::Jump, 0, 0, 0, stmt.Line);

                        for (size_t i = 0; i < stmt.Cases.size(); ++i)
                        {
                            const uint32_t bodyIp = CurrentIp();
                            if (caseBodyJumpPatches[i] != UINT32_MAX)
                            {
                                PatchJump(caseBodyJumpPatches[i], bodyIp);
                            }
                            if (static_cast<int>(i) == defaultCaseIndex)
                            {
                                PatchJump(jumpToDefaultOrEnd, bodyIp);
                            }
                            BeginScope();
                            EmitStatements(stmt.Cases[i].Statements);
                            EndScope();
                        }

                        const uint32_t switchEndIp = CurrentIp();
                        if (defaultCaseIndex < 0)
                        {
                            PatchJump(jumpToDefaultOrEnd, switchEndIp);
                        }
                        for (uint32_t brk : m_LoopStack.back().BreakJumps)
                        {
                            PatchJump(brk, switchEndIp);
                        }
                        m_LoopStack.pop_back();
                        EndScope();
                        break;
                    }

                    case StmtKind::Break: {
                        if (m_LoopStack.empty())
                        {
                            ReportError(stmt.Line, stmt.Column,
                                        "'break' はループまたは switch の内部でのみ使用できます");
                            break;
                        }
                        const uint32_t jmp = Emit(OpCode::Jump, 0, 0, 0, stmt.Line);
                        m_LoopStack.back().BreakJumps.push_back(jmp);
                        break;
                    }

                    case StmtKind::Continue: {
                        int targetLoop = -1;
                        for (int i = static_cast<int>(m_LoopStack.size()) - 1; i >= 0; --i)
                        {
                            if (m_LoopStack[i].SupportsContinue)
                            {
                                targetLoop = i;
                                break;
                            }
                        }
                        if (targetLoop < 0)
                        {
                            ReportError(stmt.Line, stmt.Column, "'continue' はループの内部でのみ使用できます");
                            break;
                        }
                        const uint32_t jmp = Emit(OpCode::Jump, 0, 0, 0, stmt.Line);
                        m_LoopStack[targetLoop].ContinueJumps.push_back(jmp);
                        break;
                    }

                    case StmtKind::Return: {
                        if (m_CurrentReturnType == ValueType::Void)
                        {
                            if (stmt.InitExpr)
                            {
                                ReportError(stmt.Line, stmt.Column, "void 関数から値を返すことはできません");
                                EmitExpression(*stmt.InitExpr, false);
                            }
                            Emit(OpCode::Return, 0, 0, 0, stmt.Line);
                        }
                        else
                        {
                            if (!stmt.InitExpr)
                            {
                                ReportError(stmt.Line, stmt.Column,
                                            "戻り値型 '" + std::string(GetValueTypeName(m_CurrentReturnType)) +
                                                "' の関数では return に値が必要です");
                                const uint32_t zeroIdx = AddConstant(MakeDefaultValueForType(m_CurrentReturnType));
                                Emit(OpCode::PushConst, zeroIdx, 0, 0, stmt.Line);
                            }
                            else
                            {
                                HintArrayType(*stmt.InitExpr, m_CurrentReturnType);
                                WarnIntegerDivision(*stmt.InitExpr, m_CurrentReturnType);
                                const ValueType actual = EmitExpression(*stmt.InitExpr, true);
                                EmitImplicitConversion(actual, m_CurrentReturnType, stmt.Line, stmt.Column,
                                                       "return 文");
                            }
                            Emit(OpCode::Return, 1, 0, 0, stmt.Line);
                        }
                        break;
                    }

                    case StmtKind::Expr: {
                        if (stmt.InitExpr)
                        {
                            EmitExpression(*stmt.InitExpr, false);
                        }
                        break;
                    }
                }
            }

            void EmitVarDeclaration(StmtNode& stmt)
            {
                ValueType varType = stmt.DeclaredType;
                if (stmt.InitExpr)
                {
                    HintArrayType(*stmt.InitExpr, varType);
                    WarnIntegerDivision(*stmt.InitExpr, varType);
                    const ValueType rhsType = EmitExpression(*stmt.InitExpr, true);
                    if (stmt.IsAutoType)
                    {
                        varType = rhsType;
                    }
                    else
                    {
                        EmitImplicitConversion(rhsType, varType, stmt.Line, stmt.Column,
                                               "変数 '", stmt.DeclaredName, "' の初期化");
                    }
                }
                else
                {
                    if (stmt.IsAutoType)
                    {
                        varType = ValueType::Float;
                    }
                    EmitDefaultValue(varType, stmt.Line);
                }

                if (varType == ValueType::Void)
                {
                    ReportError(stmt.Line, stmt.Column,
                                "void 型のローカル変数 '" + stmt.DeclaredName + "' は宣言できません");
                    varType = ValueType::Float;
                }

                const uint16_t slot = DeclareLocal(stmt.DeclaredName, varType, stmt.IsConst, stmt.Line, stmt.Column);
                if (m_Locals.back().Slot == slot) // not a duplicate declaration
                {
                    TrackUnused(stmt);
                }
                Emit(OpCode::StoreLocal, slot, 0, 0, stmt.Line);
            }

            OpCode ResolveCompoundNumericOrVecOp(TokenKind assignOp, ValueType lhsType, ValueType& inOutRhsType,
                                                 uint32_t& outOperandA, int line, int column)
            {
                outOperandA = 0;
                if (lhsType == ValueType::Int)
                {
                    if (inOutRhsType != ValueType::Int)
                    {
                        ReportError(line, column,
                                    "int 変数への複合代入には int 型の右辺が必要です（小数を切り捨てるなら int(...) で変換してください）");
                    }
                    switch (assignOp)
                    {
                        case TokenKind::PlusEqual:
                            return OpCode::AddInt;

                        case TokenKind::MinusEqual:
                            return OpCode::SubInt;

                        case TokenKind::StarEqual:
                            return OpCode::MulInt;

                        case TokenKind::SlashEqual:
                            return OpCode::DivInt;

                        case TokenKind::PercentEqual:
                            return OpCode::ModInt;

                        case TokenKind::AmpEqual:
                            return OpCode::BitAndInt;

                        case TokenKind::PipeEqual:
                            return OpCode::BitOrInt;

                        case TokenKind::CaretEqual:
                            return OpCode::BitXorInt;

                        case TokenKind::LessLessEqual:
                            return OpCode::ShiftLeftInt;

                        case TokenKind::GreaterGreaterEqual:
                            return OpCode::ShiftRightInt;

                        default:
                            return OpCode::AddInt;
                    }
                }
                if (lhsType == ValueType::Float)
                {
                    if (inOutRhsType == ValueType::Int)
                    {
                        Emit(OpCode::IntToFloat, 0, 0, 0, line);
                        inOutRhsType = ValueType::Float;
                    }
                    else if (inOutRhsType != ValueType::Float)
                    {
                        ReportError(line, column, "float への複合代入には数値型の右辺が必要です");
                    }
                    switch (assignOp)
                    {
                        case TokenKind::PlusEqual:
                            return OpCode::AddFloat;

                        case TokenKind::MinusEqual:
                            return OpCode::SubFloat;

                        case TokenKind::StarEqual:
                            return OpCode::MulFloat;

                        case TokenKind::SlashEqual:
                            return OpCode::DivFloat;

                        case TokenKind::PercentEqual:
                            return OpCode::ModFloat;

                        default:
                            ReportError(line, column, "ビット演算は int にのみ使用できます");
                            return OpCode::AddFloat;
                    }
                }
                if (lhsType == ValueType::String && assignOp == TokenKind::PlusEqual)
                {
                    if (inOutRhsType != ValueType::String)
                    {
                        Emit(OpCode::ToString, 0, 0, 0, line);
                        inOutRhsType = ValueType::String;
                    }
                    return OpCode::ConcatString;
                }
                if (IsVectorType(lhsType))
                {
                    outOperandA = static_cast<uint32_t>(GetVectorDimension(lhsType));
                    if (inOutRhsType == lhsType &&
                        (assignOp == TokenKind::PlusEqual || assignOp == TokenKind::MinusEqual ||
                         assignOp == TokenKind::StarEqual || assignOp == TokenKind::SlashEqual))
                    {
                        switch (assignOp)
                        {
                            case TokenKind::PlusEqual:
                                return OpCode::AddVec;

                            case TokenKind::MinusEqual:
                                return OpCode::SubVec;

                            case TokenKind::StarEqual:
                                return OpCode::MulVec;

                            case TokenKind::SlashEqual:
                                return OpCode::DivVec;

                            default:
                                return OpCode::AddVec;
                        }
                    }
                    if ((assignOp == TokenKind::StarEqual || assignOp == TokenKind::SlashEqual) &&
                        IsNumericType(inOutRhsType))
                    {
                        if (inOutRhsType == ValueType::Int)
                        {
                            Emit(OpCode::IntToFloat, 0, 0, 0, line);
                            inOutRhsType = ValueType::Float;
                        }
                        if (assignOp == TokenKind::StarEqual)
                        {
                            return OpCode::MulVecScalar;
                        }
                        return OpCode::DivVecScalar;
                    }
                }
                ReportError(line, column,
                            "型 '" + std::string(GetValueTypeName(lhsType)) +
                                "' に対してこの複合代入演算子は使用できません");
                return OpCode::Nop;
            }

            static std::string DescribeBadComponent(ValueType vectorType, const std::string& name)
            {
                uint16_t components = 0;
                if (SwizzleType(vectorType, name, components) != ValueType::Void)
                {
                    return "'." + name + "' は読み取り専用です。1成分ずつ代入してください";
                }
                return std::string(GetValueTypeName(vectorType)) + " に要素 '." + name + "' は存在しません";
            }

            ValueType EmitAssignment(ExprNode& expr, bool keepValue, int savedValueSlot = -1)
            {
                auto savePreviousValue = [&]() {
                    if (savedValueSlot >= 0)
                    {
                        Emit(OpCode::StoreLocal, savedValueSlot, 1, 0, expr.Line);
                    }
                };
                const uint16_t keepFlag = keepValue ? 1u : 0u;
                ExprNode& lhs = *expr.Left;
                ExprNode& rhs = *expr.Right;

                // 1. Direct variable assignment (Local or Global)
                if (lhs.Kind == ExprKind::Identifier)
                {
                    if (const LocalVar* local = FindLocal(lhs.TextA))
                    {
                        if (local->IsConst)
                        {
                            ReportError(expr.Line, expr.Column, "const 変数 '" + local->Name + "' には代入できません");
                        }
                        if (expr.Operator == TokenKind::Equal)
                        {
                            HintArrayType(rhs, local->Type);
                            WarnIntegerDivision(rhs, local->Type);
                            const ValueType rhsType = EmitExpression(rhs, true);
                            EmitImplicitConversion(rhsType, local->Type, expr.Line, expr.Column, "代入");
                            Emit(OpCode::StoreLocal, local->Slot, keepFlag, 0, expr.Line);
                        }
                        else
                        {
                            Emit(OpCode::LoadLocal, local->Slot, 0, 0, expr.Line);
                            ValueType rhsType = EmitExpression(rhs, true);
                            uint32_t opA = 0;
                            const OpCode arithOp = ResolveCompoundNumericOrVecOp(expr.Operator, local->Type, rhsType,
                                                                                 opA, expr.Line, expr.Column);
                            Emit(arithOp, opA, 0, 0, expr.Line);
                            Emit(OpCode::StoreLocal, local->Slot, keepFlag, 0, expr.Line);
                        }
                        local->IsRead |= keepValue;
                        return keepValue ? local->Type : ValueType::Void;
                    }

                    if (const GlobalVariableInfo* global = FindGlobal(lhs.TextA))
                    {
                        if (global->IsConst)
                        {
                            ReportError(expr.Line, expr.Column, "const 変数 '" + global->Name + "' には代入できません");
                        }
                        if (expr.Operator == TokenKind::Equal)
                        {
                            HintArrayType(rhs, global->Type);
                            WarnIntegerDivision(rhs, global->Type);
                            const ValueType rhsType = EmitExpression(rhs, true);
                            EmitImplicitConversion(rhsType, global->Type, expr.Line, expr.Column, "代入");
                            Emit(OpCode::StoreGlobal, global->Slot, keepFlag, 0, expr.Line);
                        }
                        else
                        {
                            Emit(OpCode::LoadGlobal, global->Slot, 0, 0, expr.Line);
                            ValueType rhsType = EmitExpression(rhs, true);
                            uint32_t opA = 0;
                            const OpCode arithOp = ResolveCompoundNumericOrVecOp(expr.Operator, global->Type, rhsType,
                                                                                 opA, expr.Line, expr.Column);
                            Emit(arithOp, opA, 0, 0, expr.Line);
                            Emit(OpCode::StoreGlobal, global->Slot, keepFlag, 0, expr.Line);
                        }
                        return keepValue ? global->Type : ValueType::Void;
                    }

                    ReportError(lhs.Line, lhs.Column, "未定義の変数 '" + lhs.TextA + "' への代入です" + SuggestVariable(lhs.TextA));
                    EmitExpression(rhs, false);
                    return ValueType::Void;
                }

                // Array element: `values[i] = 1` or `values[i] += 1`
                if (lhs.Kind == ExprKind::Index)
                {
                    const ValueType elementType = EmitArrayAndIndex(lhs);
                    if (expr.Operator == TokenKind::Equal)
                    {
                        WarnIntegerDivision(rhs, elementType);
                        const ValueType rhsType = EmitExpression(rhs, true);
                        EmitImplicitConversion(rhsType, elementType, expr.Line, expr.Column, "配列の要素への代入");
                    }
                    else
                    {
                        Emit(OpCode::LoadElementPeek, 0, 0, 0, expr.Line);
                        savePreviousValue();
                        ValueType rhsType = EmitExpression(rhs, true);
                        uint32_t opA = 0;
                        const OpCode arithOp = ResolveCompoundNumericOrVecOp(expr.Operator, elementType, rhsType, opA,
                                                                             expr.Line, expr.Column);
                        Emit(arithOp, opA, 0, 0, expr.Line);
                    }
                    Emit(OpCode::StoreElement, 0, keepFlag, 0, expr.Line);
                    return keepValue ? elementType : ValueType::Void;
                }

                // Component of a vector in an array: `points[i].y += 1`
                if (lhs.Kind == ExprKind::MemberField && lhs.Left && lhs.Left->Kind == ExprKind::Index &&
                    IsVectorType(InferExprType(*lhs.Left)))
                {
                    const ValueType vectorType = EmitArrayAndIndex(*lhs.Left);
                    const int component = GetVectorElementIndex(lhs.TextA);
                    if (component < 0 || component >= GetVectorDimension(vectorType))
                    {
                        ReportError(lhs.Line, lhs.Column, DescribeBadComponent(vectorType, lhs.TextA));
                        return ValueType::Void;
                    }
                    Emit(OpCode::LoadElementPeek, 0, 0, 0, expr.Line);
                    if (expr.Operator == TokenKind::Equal)
                    {
                        const ValueType rhsType = EmitExpression(rhs, true);
                        EmitImplicitConversion(rhsType, ValueType::Float, expr.Line, expr.Column, "ベクトル要素への代入");
                    }
                    else
                    {
                        Emit(OpCode::Dup, 0, 0, 0, expr.Line);
                        Emit(OpCode::GetMemberField, static_cast<uint32_t>(ElementIndexToBuiltinField(component)), 0, 0,
                             expr.Line);
                        savePreviousValue();
                        ValueType rhsType = EmitExpression(rhs, true);
                        uint32_t opA = 0;
                        const OpCode arithOp = ResolveCompoundNumericOrVecOp(expr.Operator, ValueType::Float, rhsType,
                                                                             opA, expr.Line, expr.Column);
                        Emit(arithOp, opA, 0, 0, expr.Line);
                    }
                    const uint16_t valueSlot = m_NextLocalSlot++;
                    m_MaxLocalSlots = (std::max)(m_MaxLocalSlots, m_NextLocalSlot);
                    if (keepValue)
                    {
                        Emit(OpCode::StoreLocal, valueSlot, 1, 0, expr.Line);
                    }
                    Emit(OpCode::InsertVecElem, 0, static_cast<uint16_t>(component), 0, expr.Line);
                    Emit(OpCode::StoreElement, 0, 0, 0, expr.Line);
                    if (keepValue)
                    {
                        Emit(OpCode::LoadLocal, valueSlot, 0, 0, expr.Line);
                    }
                    --m_NextLocalSlot;
                    return keepValue ? ValueType::Float : ValueType::Void;
                }

                // 2. Member field assignment (vector element, component field, or component vector element!)
                if (lhs.Kind == ExprKind::MemberField && lhs.Left)
                {
                    ExprNode& receiver = *lhs.Left;

                    // 2a. Local or Global vector variable element: `pos.y = 1.0f` or `pos.y += 2.0f`
                    if (receiver.Kind == ExprKind::Identifier)
                    {
                        const LocalVar* localVec = FindLocal(receiver.TextA);
                        const GlobalVariableInfo* globalVec =
                            (localVec == nullptr) ? FindGlobal(receiver.TextA) : nullptr;
                        const ValueType vecType =
                            localVec ? localVec->Type : (globalVec ? globalVec->Type : ValueType::Void);

                        if (IsVectorType(vecType))
                        {
                            const int elemIdx = GetVectorElementIndex(lhs.TextA);
                            const int dim = GetVectorDimension(vecType);
                            if (elemIdx < 0 || elemIdx >= dim)
                            {
                                ReportError(lhs.Line, lhs.Column, DescribeBadComponent(vecType, lhs.TextA));
                                return ValueType::Void;
                            }
                            if ((localVec && localVec->IsConst) || (globalVec && globalVec->IsConst))
                            {
                                ReportError(lhs.Line, lhs.Column,
                                            "const ベクトル '" + receiver.TextA + "' の要素は変更できません");
                            }

                            if (expr.Operator == TokenKind::Equal)
                            {
                                const ValueType rhsType = EmitExpression(rhs, true);
                                EmitImplicitConversion(rhsType, ValueType::Float, expr.Line, expr.Column,
                                                       "ベクトル要素への代入");
                            }
                            else
                            {
                                if (localVec)
                                {
                                    Emit(OpCode::LoadLocal, localVec->Slot, 0, 0, expr.Line);
                                }
                                else
                                {
                                    Emit(OpCode::LoadGlobal, globalVec->Slot, 0, 0, expr.Line);
                                }
                                Emit(OpCode::GetMemberField, static_cast<uint32_t>(ElementIndexToBuiltinField(elemIdx)),
                                     0, 0, expr.Line);
                                savePreviousValue();
                                ValueType rhsType = EmitExpression(rhs, true);
                                uint32_t opA = 0;
                                const OpCode arithOp = ResolveCompoundNumericOrVecOp(
                                    expr.Operator, ValueType::Float, rhsType, opA, expr.Line, expr.Column);
                                Emit(arithOp, opA, 0, 0, expr.Line);
                            }

                            if (localVec)
                            {
                                Emit(OpCode::SetLocalVecElem, localVec->Slot, static_cast<uint16_t>(elemIdx),
                                     static_cast<uint8_t>(keepFlag), expr.Line);
                            }
                            else
                            {
                                Emit(OpCode::SetGlobalVecElem, globalVec->Slot, static_cast<uint16_t>(elemIdx),
                                     static_cast<uint8_t>(keepFlag), expr.Line);
                            }
                            return keepValue ? ValueType::Float : ValueType::Void;
                        }
                    }

                    // 2b. Component vector field element: `transform.Position.y += 2.0f * dt`
                    if (receiver.Kind == ExprKind::MemberField && receiver.Left)
                    {
                        const ValueType compOwnerType = InferExprType(*receiver.Left);
                        if (IsComponentHandleType(compOwnerType))
                        {
                            const MemberFieldSignature* compField =
                                ApiCatalog::FindMemberField(compOwnerType, receiver.TextA);
                            if (compField && IsVectorType(compField->FieldType))
                            {
                                const int elemIdx = GetVectorElementIndex(lhs.TextA);
                                const int dim = GetVectorDimension(compField->FieldType);
                                if (elemIdx < 0 || elemIdx >= dim)
                                {
                                    ReportError(lhs.Line, lhs.Column,
                                                DescribeBadComponent(compField->FieldType, lhs.TextA));
                                    return ValueType::Void;
                                }

                                EmitExpression(*receiver.Left, true); // Push ComponentHandle
                                if (expr.Operator == TokenKind::Equal)
                                {
                                    const ValueType rhsType = EmitExpression(rhs, true);
                                    EmitImplicitConversion(rhsType, ValueType::Float, expr.Line, expr.Column,
                                                           "コンポーネントベクトル要素への代入");
                                }
                                else
                                {
                                    Emit(OpCode::Dup, 0, 0, 0, expr.Line);
                                    Emit(OpCode::GetMemberField, static_cast<uint32_t>(compField->Id), 0, 0, expr.Line);
                                    Emit(OpCode::GetMemberField,
                                         static_cast<uint32_t>(ElementIndexToBuiltinField(elemIdx)), 0, 0, expr.Line);
                                    savePreviousValue();
                                    ValueType rhsType = EmitExpression(rhs, true);
                                    uint32_t opA = 0;
                                    const OpCode arithOp = ResolveCompoundNumericOrVecOp(
                                        expr.Operator, ValueType::Float, rhsType, opA, expr.Line, expr.Column);
                                    Emit(arithOp, opA, 0, 0, expr.Line);
                                }

                                Emit(OpCode::SetCompVecElem, static_cast<uint32_t>(compField->Id),
                                     static_cast<uint16_t>(elemIdx), static_cast<uint8_t>(keepFlag), expr.Line);
                                return keepValue ? ValueType::Float : ValueType::Void;
                            }
                        }
                    }

                    // 2c. Direct component field assignment: `tr.Position = ...` or `light.Intensity += ...`
                    const ValueType ownerType = EmitExpression(receiver, true);
                    if (!IsComponentHandleType(ownerType))
                    {
                        ReportError(lhs.Line, lhs.Column,
                                    "型 '" + std::string(GetValueTypeName(ownerType)) + "' のメンバ '." + lhs.TextA +
                                        "' には代入できません");
                        Emit(OpCode::Pop, 0, 0, 0, expr.Line);
                        EmitExpression(rhs, false);
                        return ValueType::Void;
                    }

                    const MemberFieldSignature* fieldSig = ApiCatalog::FindMemberField(ownerType, lhs.TextA);
                    if (!fieldSig)
                    {
                        ReportError(lhs.Line, lhs.Column,
                                    std::string(GetValueTypeName(ownerType)) + " にフィールド '" + lhs.TextA +
                                        "' は存在しません" + SuggestMember(ownerType, lhs.TextA));
                        Emit(OpCode::Pop, 0, 0, 0, expr.Line);
                        EmitExpression(rhs, false);
                        return ValueType::Void;
                    }

                    if (expr.Operator == TokenKind::Equal)
                    {
                        const ValueType rhsType = EmitExpression(rhs, true);
                        EmitImplicitConversion(rhsType, fieldSig->FieldType, expr.Line, expr.Column,
                                               "", fieldSig->FieldName, " への代入");
                    }
                    else
                    {
                        Emit(OpCode::Dup, 0, 0, 0, expr.Line);
                        Emit(OpCode::GetMemberField, static_cast<uint32_t>(fieldSig->Id), 0, 0, expr.Line);
                        savePreviousValue();
                        ValueType rhsType = EmitExpression(rhs, true);
                        uint32_t opA = 0;
                        const OpCode arithOp = ResolveCompoundNumericOrVecOp(expr.Operator, fieldSig->FieldType,
                                                                             rhsType, opA, expr.Line, expr.Column);
                        Emit(arithOp, opA, 0, 0, expr.Line);
                    }

                    Emit(OpCode::SetMemberField, static_cast<uint32_t>(fieldSig->Id), keepFlag, 0, expr.Line);
                    return keepValue ? fieldSig->FieldType : ValueType::Void;
                }

                ReportError(lhs.Line, lhs.Column, "代入式の左辺が代入可能な変数またはプロパティではありません");
                EmitExpression(rhs, false);
                return ValueType::Void;
            }

            ValueType EmitIncDec(ExprNode& expr, bool keepValue)
            {
                if (!expr.Left)
                {
                    return ValueType::Void;
                }
                const ValueType targetType = InferExprType(*expr.Left);
                if (!IsNumericType(targetType))
                {
                    ReportError(expr.Line, expr.Column, "'++' / '--' は int または float 変数にのみ使用できます");
                    return ValueType::Void;
                }

                // Save the value during the compound assignment so the receiver is evaluated once.
                const bool saveMember = !expr.IsPrefix && keepValue && expr.Left->Kind != ExprKind::Identifier;
                if (expr.IsPrefix || !keepValue || saveMember)
                {
                    ExprNode syntheticAssign{};
                    syntheticAssign.Kind = ExprKind::Assign;
                    syntheticAssign.Line = expr.Line;
                    syntheticAssign.Column = expr.Column;
                    if (expr.Operator == TokenKind::PlusPlus)
                    {
                        syntheticAssign.Operator = TokenKind::PlusEqual;
                    }
                    else
                    {
                        syntheticAssign.Operator = TokenKind::MinusEqual;
                    }

                    // Temporarily borrow expr.Left
                    syntheticAssign.Left = std::move(expr.Left);
                    auto oneNode = std::make_unique<ExprNode>();
                    oneNode->Line = expr.Line;
                    oneNode->Column = expr.Column;
                    if (targetType == ValueType::Float)
                    {
                        oneNode->Kind = ExprKind::FloatLiteral;
                        oneNode->FloatVal = 1.0f;
                    }
                    else
                    {
                        oneNode->Kind = ExprKind::IntLiteral;
                        oneNode->IntVal = 1;
                    }
                    syntheticAssign.Right = std::move(oneNode);

                    if (saveMember)
                    {
                        const uint16_t slot = m_NextLocalSlot++;
                        m_MaxLocalSlots = (std::max)(m_MaxLocalSlots, m_NextLocalSlot);
                        EmitAssignment(syntheticAssign, false, slot);
                        Emit(OpCode::LoadLocal, slot, 0, 0, expr.Line);
                        --m_NextLocalSlot;
                        expr.Left = std::move(syntheticAssign.Left);
                        return targetType;
                    }
                    const ValueType res = EmitAssignment(syntheticAssign, keepValue);
                    expr.Left = std::move(syntheticAssign.Left);
                    return res;
                }

                // Postfix `x++` where old value IS used on Local or Global variable
                if (expr.Left->Kind == ExprKind::Identifier)
                {
                    const LocalVar* local = FindLocal(expr.Left->TextA);
                    const GlobalVariableInfo* global = (local == nullptr) ? FindGlobal(expr.Left->TextA) : nullptr;
                    if (local || global)
                    {
                        if ((local && local->IsConst) || (global && global->IsConst))
                        {
                            ReportError(expr.Line, expr.Column, "const 変数は変更できません");
                        }
                        if (local)
                        {
                            local->IsRead = true;
                            Emit(OpCode::LoadLocal, local->Slot, 0, 0, expr.Line);
                        }
                        else
                        {
                            Emit(OpCode::LoadGlobal, global->Slot, 0, 0, expr.Line);
                        }
                        Emit(OpCode::Dup, 0, 0, 0, expr.Line);
                        if (targetType == ValueType::Float)
                        {
                            const uint32_t one = AddConstant(Value::MakeFloat(1.0f));
                            Emit(OpCode::PushConst, one, 0, 0, expr.Line);
                            Emit(expr.Operator == TokenKind::PlusPlus ? OpCode::AddFloat : OpCode::SubFloat, 0, 0, 0,
                                 expr.Line);
                        }
                        else
                        {
                            const uint32_t one = AddConstant(Value::MakeInt(1));
                            Emit(OpCode::PushConst, one, 0, 0, expr.Line);
                            Emit(expr.Operator == TokenKind::PlusPlus ? OpCode::AddInt : OpCode::SubInt, 0, 0, 0,
                                 expr.Line);
                        }
                        if (local)
                        {
                            Emit(OpCode::StoreLocal, local->Slot, 0, 0, expr.Line);
                        }
                        else
                        {
                            Emit(OpCode::StoreGlobal, global->Slot, 0, 0, expr.Line);
                        }
                        return targetType;
                    }
                }

                ReportError(expr.Line, expr.Column, "変更できない変数です");
                return ValueType::Void;
            }

            ValueType EmitBinary(ExprNode& expr)
            {
                // Short-circuit logical operators
                if (expr.Operator == TokenKind::AmpAmp)
                {
                    EmitConditionAsBool(*expr.Left);
                    const uint32_t shortJump = Emit(OpCode::JumpIfFalsePeek, 0, 0, 0, expr.Line);
                    EmitConditionAsBool(*expr.Right);
                    PatchJump(shortJump, CurrentIp());
                    return ValueType::Bool;
                }
                if (expr.Operator == TokenKind::PipePipe)
                {
                    EmitConditionAsBool(*expr.Left);
                    const uint32_t shortJump = Emit(OpCode::JumpIfTruePeek, 0, 0, 0, expr.Line);
                    EmitConditionAsBool(*expr.Right);
                    PatchJump(shortJump, CurrentIp());
                    return ValueType::Bool;
                }

                const ValueType rightPreview = InferExprType(*expr.Right);
                ValueType lt = EmitExpression(*expr.Left, true);

                // String concatenation: `"Pos = " + transform.Position` or `count + " items"`
                if (expr.Operator == TokenKind::Plus && (lt == ValueType::String || rightPreview == ValueType::String))
                {
                    if (lt != ValueType::String)
                    {
                        Emit(OpCode::ToString, 0, 0, 0, expr.Line);
                    }
                    const ValueType rt = EmitExpression(*expr.Right, true);
                    if (rt != ValueType::String)
                    {
                        Emit(OpCode::ToString, 0, 0, 0, expr.Line);
                    }
                    Emit(OpCode::ConcatString, 0, 0, 0, expr.Line);
                    return ValueType::String;
                }

                // Numeric promotion where left is Int and right is Float (or Scalar * Vector where left is Int)
                if (lt == ValueType::Int && (rightPreview == ValueType::Float ||
                                             (expr.Operator == TokenKind::Star && IsVectorType(rightPreview))))
                {
                    Emit(OpCode::IntToFloat, 0, 0, 0, expr.Line);
                    lt = ValueType::Float;
                }

                ValueType rt = EmitExpression(*expr.Right, true);
                if (expr.Operator == TokenKind::Amp || expr.Operator == TokenKind::Pipe ||
                    expr.Operator == TokenKind::Caret || expr.Operator == TokenKind::LessLess ||
                    expr.Operator == TokenKind::GreaterGreater)
                {
                    if (lt != ValueType::Int || rt != ValueType::Int)
                    {
                        ReportError(expr.Line, expr.Column,
                                    "ビット演算は int どうしにのみ使用できます（条件をつなぐなら '&&' か '||' です）");
                        return ValueType::Int;
                    }
                    Emit(expr.Operator == TokenKind::Amp        ? OpCode::BitAndInt
                         : expr.Operator == TokenKind::Pipe     ? OpCode::BitOrInt
                         : expr.Operator == TokenKind::Caret    ? OpCode::BitXorInt
                         : expr.Operator == TokenKind::LessLess ? OpCode::ShiftLeftInt
                                                                : OpCode::ShiftRightInt,
                         0, 0, 0, expr.Line);
                    return ValueType::Int;
                }
                if (lt == ValueType::Float && rt == ValueType::Int)
                {
                    Emit(OpCode::IntToFloat, 0, 0, 0, expr.Line);
                    rt = ValueType::Float;
                }
                else if (IsVectorType(lt) && rt == ValueType::Int &&
                         (expr.Operator == TokenKind::Star || expr.Operator == TokenKind::Slash))
                {
                    Emit(OpCode::IntToFloat, 0, 0, 0, expr.Line);
                    rt = ValueType::Float;
                }

                // Equality & Inequality
                if (expr.Operator == TokenKind::EqualEqual || expr.Operator == TokenKind::BangEqual)
                {
                    const bool isEq = (expr.Operator == TokenKind::EqualEqual);
                    if (lt == ValueType::Int && rt == ValueType::Int)
                    {
                        Emit(isEq ? OpCode::EqInt : OpCode::NeqInt, 0, 0, 0, expr.Line);
                        return ValueType::Bool;
                    }
                    if (lt == ValueType::Float && rt == ValueType::Float)
                    {
                        Emit(isEq ? OpCode::EqFloat : OpCode::NeqFloat, 0, 0, 0, expr.Line);
                        return ValueType::Bool;
                    }
                    if (lt == ValueType::Bool && rt == ValueType::Bool)
                    {
                        Emit(isEq ? OpCode::EqBool : OpCode::NeqBool, 0, 0, 0, expr.Line);
                        return ValueType::Bool;
                    }
                    if (lt == ValueType::String && rt == ValueType::String)
                    {
                        Emit(isEq ? OpCode::EqString : OpCode::NeqString, 0, 0, 0, expr.Line);
                        return ValueType::Bool;
                    }
                    if (IsVectorType(lt) && lt == rt)
                    {
                        Emit(isEq ? OpCode::EqVec : OpCode::NeqVec, static_cast<uint32_t>(GetVectorDimension(lt)), 0, 0,
                             expr.Line);
                        return ValueType::Bool;
                    }
                    if (IsHandleType(lt) && IsHandleType(rt))
                    {
                        Emit(isEq ? OpCode::EqHandle : OpCode::NeqHandle, 0, 0, 0, expr.Line);
                        return ValueType::Bool;
                    }
                    ReportError(expr.Line, expr.Column,
                                "型 '" + std::string(GetValueTypeName(lt)) + "' と '" + GetValueTypeName(rt) +
                                    "' は比較できません");
                    return ValueType::Bool;
                }

                // Relational < <= > >=
                if (expr.Operator == TokenKind::Less || expr.Operator == TokenKind::LessEqual ||
                    expr.Operator == TokenKind::Greater || expr.Operator == TokenKind::GreaterEqual)
                {
                    if (lt == ValueType::Int && rt == ValueType::Int)
                    {
                        switch (expr.Operator)
                        {
                            case TokenKind::Less:
                                Emit(OpCode::LtInt, 0, 0, 0, expr.Line);
                                break;

                            case TokenKind::LessEqual:
                                Emit(OpCode::LeInt, 0, 0, 0, expr.Line);
                                break;

                            case TokenKind::Greater:
                                Emit(OpCode::GtInt, 0, 0, 0, expr.Line);
                                break;

                            default:
                                Emit(OpCode::GeInt, 0, 0, 0, expr.Line);
                                break;
                        }
                        return ValueType::Bool;
                    }
                    if (lt == ValueType::Float && rt == ValueType::Float)
                    {
                        switch (expr.Operator)
                        {
                            case TokenKind::Less:
                                Emit(OpCode::LtFloat, 0, 0, 0, expr.Line);
                                break;

                            case TokenKind::LessEqual:
                                Emit(OpCode::LeFloat, 0, 0, 0, expr.Line);
                                break;

                            case TokenKind::Greater:
                                Emit(OpCode::GtFloat, 0, 0, 0, expr.Line);
                                break;

                            default:
                                Emit(OpCode::GeFloat, 0, 0, 0, expr.Line);
                                break;
                        }
                        return ValueType::Bool;
                    }
                    ReportError(expr.Line, expr.Column, "大小比較演算子は int または float にのみ使用できます");
                    return ValueType::Bool;
                }

                // Arithmetic + - * / %
                if (lt == ValueType::Int && rt == ValueType::Int)
                {
                    switch (expr.Operator)
                    {
                        case TokenKind::Plus:
                            Emit(OpCode::AddInt, 0, 0, 0, expr.Line);
                            break;

                        case TokenKind::Minus:
                            Emit(OpCode::SubInt, 0, 0, 0, expr.Line);
                            break;

                        case TokenKind::Star:
                            Emit(OpCode::MulInt, 0, 0, 0, expr.Line);
                            break;

                        case TokenKind::Slash:
                            Emit(OpCode::DivInt, 0, 0, 0, expr.Line);
                            break;

                        case TokenKind::Percent:
                            Emit(OpCode::ModInt, 0, 0, 0, expr.Line);
                            break;

                        default:
                            break;
                    }
                    return ValueType::Int;
                }

                if (lt == ValueType::Float && rt == ValueType::Float)
                {
                    switch (expr.Operator)
                    {
                        case TokenKind::Plus:
                            Emit(OpCode::AddFloat, 0, 0, 0, expr.Line);
                            break;

                        case TokenKind::Minus:
                            Emit(OpCode::SubFloat, 0, 0, 0, expr.Line);
                            break;

                        case TokenKind::Star:
                            Emit(OpCode::MulFloat, 0, 0, 0, expr.Line);
                            break;

                        case TokenKind::Slash:
                            Emit(OpCode::DivFloat, 0, 0, 0, expr.Line);
                            break;

                        case TokenKind::Percent:
                            Emit(OpCode::ModFloat, 0, 0, 0, expr.Line);
                            break;

                        default:
                            break;
                    }
                    return ValueType::Float;
                }

                if (IsVectorType(lt) && lt == rt)
                {
                    const uint32_t dim = static_cast<uint32_t>(GetVectorDimension(lt));
                    switch (expr.Operator)
                    {
                        case TokenKind::Plus:
                            Emit(OpCode::AddVec, dim, 0, 0, expr.Line);
                            return lt;

                        case TokenKind::Minus:
                            Emit(OpCode::SubVec, dim, 0, 0, expr.Line);
                            return lt;

                        case TokenKind::Star:
                            Emit(OpCode::MulVec, dim, 0, 0, expr.Line);
                            return lt;

                        case TokenKind::Slash:
                            Emit(OpCode::DivVec, dim, 0, 0, expr.Line);
                            return lt;

                        default:
                            break;
                    }
                }

                if (IsVectorType(lt) && rt == ValueType::Float)
                {
                    const uint32_t dim = static_cast<uint32_t>(GetVectorDimension(lt));
                    if (expr.Operator == TokenKind::Star)
                    {
                        Emit(OpCode::MulVecScalar, dim, 0, 0, expr.Line);
                        return lt;
                    }
                    if (expr.Operator == TokenKind::Slash)
                    {
                        Emit(OpCode::DivVecScalar, dim, 0, 0, expr.Line);
                        return lt;
                    }
                }

                if (lt == ValueType::Float && IsVectorType(rt) && expr.Operator == TokenKind::Star)
                {
                    const uint32_t dim = static_cast<uint32_t>(GetVectorDimension(rt));
                    Emit(OpCode::MulScalarVec, dim, 0, 0, expr.Line);
                    return rt;
                }

                ReportError(expr.Line, expr.Column,
                            "型 '" + std::string(GetValueTypeName(lt)) + "' と '" + GetValueTypeName(rt) +
                                "' の間でこの演算は実行できません");
                return lt;
            }

            // xz, xyz, rgb, ... as a value. Two bits per component in outComponents.
            static ValueType SwizzleType(ValueType owner, const std::string& name, uint16_t& outComponents)
            {
                outComponents = 0;
                if (!IsVectorType(owner) || name.size() < 2 || name.size() > 4)
                {
                    return ValueType::Void;
                }
                const bool colors = name[0] == 'r' || name[0] == 'g' || name[0] == 'b' || name[0] == 'a';
                for (size_t i = 0; i < name.size(); ++i)
                {
                    const size_t component = std::string_view(colors ? "rgba" : "xyzw").find(name[i]);
                    if (component == std::string_view::npos ||
                        component >= static_cast<size_t>(GetVectorDimension(owner)))
                    {
                        return ValueType::Void;
                    }
                    outComponents |= static_cast<uint16_t>(component << (2 * i));
                }
                return static_cast<ValueType>(static_cast<size_t>(ValueType::Float2) + name.size() - 2);
            }

            template <typename Signature>
            const Signature* SelectOverload(const std::vector<const Signature*>& candidates,
                                            const std::vector<std::unique_ptr<ExprNode>>& arguments) const
            {
                const Signature* selected = nullptr;
                for (const auto* candidate : candidates)
                {
                    bool needsPromotion = false;
                    if (MatchesParameters(candidate->ParameterTypes, arguments, needsPromotion))
                    {
                        if (!needsPromotion)
                        {
                            return candidate;
                        }
                        selected = selected ? selected : candidate;
                    }
                }
                return selected;
            }

            const StaticFunctionSignature* SelectStaticFunction(
                const std::vector<const StaticFunctionSignature*>& candidates,
                const std::vector<std::unique_ptr<ExprNode>>& arguments) const
            {
                for (const auto* candidate : candidates)
                {
                    if (candidate->AcceptsAnySingleArgument && arguments.size() == 1)
                    {
                        return candidate;
                    }
                }
                return SelectOverload(candidates, arguments);
            }

            bool MatchesParameters(const std::vector<ValueType>& expected,
                                   const std::vector<std::unique_ptr<ExprNode>>& args, bool& outNeedsPromotion) const
            {
                outNeedsPromotion = false;
                if (expected.size() != args.size())
                {
                    return false;
                }
                for (size_t i = 0; i < expected.size(); ++i)
                {
                    const ValueType actual = InferExprType(*args[i]);
                    if (actual == expected[i])
                    {
                        continue;
                    }
                    // [] has no type of its own.
                    const bool emptyArray = args[i]->Kind == ExprKind::ArrayLiteral && args[i]->Arguments.empty() &&
                                            IsArrayType(expected[i]);
                    if (emptyArray || IsImplicitlyConvertible(actual, expected[i]))
                    {
                        outNeedsPromotion = true;
                        continue;
                    }
                    return false;
                }
                return true;
            }

            ExprNode* FindDefaultArgument(const std::string& functionName, size_t index) const
            {
                for (const auto& function : *m_Functions)
                {
                    if (function.Name == functionName)
                    {
                        return index < function.ParamDefaults.size() ? function.ParamDefaults[index].get() : nullptr;
                    }
                }
                return nullptr;
            }

            // Default values are written next to the declaration, so the caller's local variables are not visible.
            ValueType EmitDefaultArgument(ExprNode& value)
            {
                std::vector<LocalVar> hidden;
                hidden.swap(m_Locals);
                value.HasInferredType = false;
                const ValueType type = EmitExpression(value, true);
                hidden.swap(m_Locals);
                return type;
            }

            void EmitBranchValue(ExprNode& expr, ValueType type)
            {
                HintArrayType(expr, type);
                const ValueType actual = EmitExpression(expr, type != ValueType::Void);
                if (type != ValueType::Void)
                {
                    EmitImplicitConversion(actual, type, expr.Line, expr.Column, "'?:' の値");
                }
            }

            // Pushes the array and the index. Returns the element type.
            ValueType EmitArrayAndIndex(ExprNode& expr)
            {
                ValueType arrayType = EmitExpression(*expr.Left, true);
                if (!IsArrayType(arrayType))
                {
                    ReportError(expr.Line, expr.Column,
                                arrayType == ValueType::String
                                    ? "string は [ ] で取り出せません。Substring(位置, 1) を使ってください"
                                    : "型 '" + std::string(GetValueTypeName(arrayType)) + "' は配列ではないので [ ] を使えません");
                    arrayType = ValueType::FloatArray;
                }
                const ValueType indexType = EmitExpression(*expr.Right, true);
                if (indexType != ValueType::Int)
                {
                    ReportError(expr.Right->Line, expr.Right->Column, "配列の添字には int を指定してください");
                }
                return ArrayElementType(arrayType);
            }

            ValueType EmitExpression(ExprNode& expr, bool keepValue)
            {
                CheckDepth(m_Stack, expr.Line, expr.Column);
                ValueType resultType = ValueType::Void;

                switch (expr.Kind)
                {
                    case ExprKind::BoolLiteral: {
                        const uint32_t idx = AddConstant(Value::MakeBool(expr.BoolVal));
                        Emit(OpCode::PushConst, idx, 0, 0, expr.Line);
                        resultType = ValueType::Bool;
                        break;
                    }

                    case ExprKind::IntLiteral: {
                        const uint32_t idx = AddConstant(Value::MakeInt(expr.IntVal));
                        Emit(OpCode::PushConst, idx, 0, 0, expr.Line);
                        resultType = ValueType::Int;
                        break;
                    }

                    case ExprKind::FloatLiteral: {
                        const uint32_t idx = AddConstant(Value::MakeFloat(expr.FloatVal));
                        Emit(OpCode::PushConst, idx, 0, 0, expr.Line);
                        resultType = ValueType::Float;
                        break;
                    }

                    case ExprKind::StringLiteral: {
                        const int32_t strIdx = AddStringLiteral(expr.TextA);
                        const uint32_t idx = AddConstant(Value::MakeStringIndex(strIdx));
                        Emit(OpCode::PushConst, idx, 0, 0, expr.Line);
                        resultType = ValueType::String;
                        break;
                    }

                    case ExprKind::NullLiteral: {
                        const uint32_t idx = AddConstant(Value::MakeEntity(UINT32_MAX));
                        Emit(OpCode::PushConst, idx, 0, 0, expr.Line);
                        resultType = ValueType::Entity;
                        break;
                    }

                    case ExprKind::Self: {
                        Emit(OpCode::PushSelf, 0, 0, 0, expr.Line);
                        resultType = ValueType::Entity;
                        break;
                    }

                    case ExprKind::SelfTransform: {
                        Emit(OpCode::PushSelfTransform, 0, 0, 0, expr.Line);
                        resultType = ValueType::Transform;
                        break;
                    }

                    case ExprKind::Identifier: {
                        if (const LocalVar* local = FindLocal(expr.TextA))
                        {
                            local->IsRead = true;
                            Emit(OpCode::LoadLocal, local->Slot, 0, 0, expr.Line);
                            resultType = local->Type;
                        }
                        else if (const GlobalVariableInfo* global = FindGlobal(expr.TextA))
                        {
                            if (m_InitializingGlobal != SIZE_MAX && global->Slot >= m_InitializingGlobal)
                            {
                                ReportWarning(expr.Line, expr.Column,
                                              "変数 '" + expr.TextA +
                                                  "' はまだ初期化されていないため、ここでは初期値（0）になります。宣言を前に移してください");
                            }
                            Emit(OpCode::LoadGlobal, global->Slot, 0, 0, expr.Line);
                            resultType = global->Type;
                        }
                        else
                        {
                            ReportError(expr.Line, expr.Column, "未定義の識別子 '" + expr.TextA + "' です" + SuggestVariable(expr.TextA));
                            const uint32_t zero = AddConstant(Value::MakeFloat(0.0f));
                            Emit(OpCode::PushConst, zero, 0, 0, expr.Line);
                            resultType = ValueType::Float;
                        }
                        break;
                    }

                    case ExprKind::VectorConstruct: {
                        const int dim = GetVectorDimension(expr.TargetType);
                        const size_t argCount = expr.Arguments.size();
                        if (argCount == 1)
                        {
                            const ValueType t0 = EmitExpression(*expr.Arguments[0], true);
                            EmitImplicitConversion(t0, ValueType::Float, expr.Line, expr.Column,
                                                   "ベクトルコンストラクタ");
                            if (dim == 2)
                            {
                                Emit(OpCode::ConstructFloat2, 1, 0, 0, expr.Line);
                            }
                            else if (dim == 3)
                            {
                                Emit(OpCode::ConstructFloat3, 1, 0, 0, expr.Line);
                            }
                            else
                            {
                                Emit(OpCode::ConstructFloat4, 1, 0, 0, expr.Line);
                            }
                        }
                        else if (dim == 4 && argCount == 2 && InferExprType(*expr.Arguments[0]) == ValueType::Float3)
                        {
                            EmitExpression(*expr.Arguments[0], true);
                            const ValueType tw = EmitExpression(*expr.Arguments[1], true);
                            EmitImplicitConversion(tw, ValueType::Float, expr.Line, expr.Column,
                                                   "float4(float3, float)");
                            Emit(OpCode::ConstructFloat4, 2, 0, 0, expr.Line);
                        }
                        else if (static_cast<int>(argCount) == dim)
                        {
                            for (size_t i = 0; i < argCount; ++i)
                            {
                                const ValueType ti = EmitExpression(*expr.Arguments[i], true);
                                EmitImplicitConversion(ti, ValueType::Float, expr.Line, expr.Column,
                                                       "ベクトルコンストラクタ引数");
                            }
                            if (dim == 2)
                            {
                                Emit(OpCode::ConstructFloat2, 2, 0, 0, expr.Line);
                            }
                            else if (dim == 3)
                            {
                                Emit(OpCode::ConstructFloat3, 3, 0, 0, expr.Line);
                            }
                            else
                            {
                                Emit(OpCode::ConstructFloat4, 4, 0, 0, expr.Line);
                            }
                        }
                        else
                        {
                            ReportError(expr.Line, expr.Column,
                                        std::string(GetValueTypeName(expr.TargetType)) +
                                            " コンストラクタの引数数が正しくありません");
                            const uint32_t zero = AddConstant(MakeDefaultValueForType(expr.TargetType));
                            Emit(OpCode::PushConst, zero, 0, 0, expr.Line);
                        }
                        resultType = expr.TargetType;
                        break;
                    }

                    case ExprKind::ScalarCast: {
                        if (expr.Arguments.size() != 1)
                        {
                            ReportError(expr.Line, expr.Column, "型キャストには引数を1つ指定してください");
                            const uint32_t zero = AddConstant(MakeDefaultValueForType(expr.TargetType));
                            Emit(OpCode::PushConst, zero, 0, 0, expr.Line);
                            resultType = expr.TargetType;
                            break;
                        }
                        const ValueType src = EmitExpression(*expr.Arguments[0], true);
                        if (expr.TargetType == ValueType::Float)
                        {
                            if (src == ValueType::Int)
                            {
                                Emit(OpCode::IntToFloat, 0, 0, 0, expr.Line);
                            }
                            else if (src != ValueType::Float)
                            {
                                ReportError(expr.Line, expr.Column, "float へ変換できない型です");
                            }
                        }
                        else if (expr.TargetType == ValueType::Int)
                        {
                            if (src == ValueType::Float)
                            {
                                Emit(OpCode::FloatToInt, 0, 0, 0, expr.Line);
                            }
                            else if (src != ValueType::Int)
                            {
                                ReportError(expr.Line, expr.Column, "int へ変換できない型です");
                            }
                        }
                        else if (expr.TargetType == ValueType::Bool)
                        {
                            if (src != ValueType::Bool)
                            {
                                Emit(OpCode::ToBool, 0, 0, 0, expr.Line);
                            }
                        }
                        else if (expr.TargetType == ValueType::String)
                        {
                            if (src != ValueType::String)
                            {
                                Emit(OpCode::ToString, 0, 0, 0, expr.Line);
                            }
                        }
                        resultType = expr.TargetType;
                        break;
                    }

                    case ExprKind::ComponentQuerySelf: {
                        const uint32_t typeOperand = static_cast<uint32_t>(expr.TargetType);
                        if (expr.QueryOp == ComponentQueryOp::Get)
                        {
                            Emit(OpCode::GetComponentSelf, typeOperand, 0, 0, expr.Line);
                            resultType = expr.TargetType;
                        }
                        else if (expr.QueryOp == ComponentQueryOp::Has)
                        {
                            Emit(OpCode::HasComponentSelf, typeOperand, 0, 0, expr.Line);
                            resultType = ValueType::Bool;
                        }
                        else
                        {
                            Emit(OpCode::AddComponentSelf, typeOperand, 0, 0, expr.Line);
                            resultType = expr.TargetType;
                        }
                        break;
                    }

                    case ExprKind::ComponentQueryEntity: {
                        const ValueType entityType = EmitExpression(*expr.Left, true);
                        if (entityType != ValueType::Entity)
                        {
                            ReportError(
                                expr.Line, expr.Column,
                                "GetComponent / HasComponent / AddComponent は Entity 型に対して呼び出してください");
                        }
                        const uint32_t typeOperand = static_cast<uint32_t>(expr.TargetType);
                        if (expr.QueryOp == ComponentQueryOp::Get)
                        {
                            Emit(OpCode::GetComponentEntity, typeOperand, 0, 0, expr.Line);
                            resultType = expr.TargetType;
                        }
                        else if (expr.QueryOp == ComponentQueryOp::Has)
                        {
                            Emit(OpCode::HasComponentEntity, typeOperand, 0, 0, expr.Line);
                            resultType = ValueType::Bool;
                        }
                        else
                        {
                            Emit(OpCode::AddComponentEntity, typeOperand, 0, 0, expr.Line);
                            resultType = expr.TargetType;
                        }
                        break;
                    }

                    case ExprKind::NamespaceConst: {
                        if (const auto* declaration = FindEnum(expr.TextA))
                        {
                            const int32_t* member = FindEnumMember(expr.TextA, expr.TextB);
                            if (!member)
                            {
                                NameSuggestion suggestion(expr.TextB);
                                for (const auto& [name, value] : declaration->Members)
                                {
                                    suggestion.Consider(name);
                                }
                                ReportError(expr.Line, expr.Column,
                                            "enum '" + expr.TextA + "' に項目 '" + expr.TextB + "' はありません" +
                                                suggestion.Text());
                            }
                            Emit(OpCode::PushConst, AddConstant(Value::MakeInt(member ? *member : 0)), 0, 0, expr.Line);
                            resultType = ValueType::Int;
                            break;
                        }
                        const StaticConstantSignature* constant =
                            ApiCatalog::FindStaticConstant(expr.TextA, expr.TextB);
                        if (!constant)
                        {
                            ReportError(expr.Line, expr.Column,
                                        "未知の定数 '" + expr.TextA + "::" + expr.TextB + "' です" +
                                            SuggestStaticMember(expr.TextA, expr.TextB));
                            const uint32_t zero = AddConstant(Value::MakeInt(0));
                            Emit(OpCode::PushConst, zero, 0, 0, expr.Line);
                            resultType = ValueType::Int;
                            break;
                        }
                        const uint32_t idx = AddConstant(constant->ValueData);
                        Emit(OpCode::PushConst, idx, 0, 0, expr.Line);
                        resultType = constant->ValueData.Type;
                        break;
                    }

                    case ExprKind::NamespaceCall: {
                        const auto candidates = ApiCatalog::FindStaticFunctions(expr.TextA, expr.TextB);
                        if (candidates.empty())
                        {
                            ReportError(expr.Line, expr.Column,
                                        "未知の組み込み関数 '" + expr.TextA + "::" + expr.TextB + "' です" +
                                            SuggestStaticMember(expr.TextA, expr.TextB));
                            resultType = ValueType::Void;
                            break;
                        }

                        const StaticFunctionSignature* selected = SelectStaticFunction(candidates, expr.Arguments);

                        if (!selected)
                        {
                            ReportError(expr.Line, expr.Column,
                                        "関数 '" + expr.TextA + "::" + expr.TextB +
                                            "' の引数の型または個数が一致しません" +
                                            DescribeMismatch(candidates, expr.Arguments));
                            selected = candidates[0];
                        }

                        if (selected->AcceptsAnySingleArgument)
                        {
                            if (expr.Arguments.size() == 1)
                            {
                                const ValueType argType = EmitExpression(*expr.Arguments[0], true);
                                if (argType != ValueType::String)
                                {
                                    Emit(OpCode::ToString, 0, 0, 0, expr.Line);
                                }
                            }
                            else
                            {
                                const int32_t emptyIdx = AddStringLiteral("");
                                const uint32_t cIdx = AddConstant(Value::MakeStringIndex(emptyIdx));
                                Emit(OpCode::PushConst, cIdx, 0, 0, expr.Line);
                            }
                            Emit(OpCode::CallBuiltinStatic, static_cast<uint32_t>(selected->Id), 1, 0, expr.Line);
                        }
                        else
                        {
                            for (size_t i = 0; i < expr.Arguments.size(); ++i)
                            {
                                if (i < selected->ParameterTypes.size())
                                {
                                    HintArrayType(*expr.Arguments[i], selected->ParameterTypes[i]);
                                }
                                const ValueType argType = EmitExpression(*expr.Arguments[i], true);
                                if (i < selected->ParameterTypes.size())
                                {
                                    EmitImplicitConversion(argType, selected->ParameterTypes[i], expr.Line, expr.Column,
                                                           selected->DisplaySignature);
                                }
                            }
                            Emit(OpCode::CallBuiltinStatic, static_cast<uint32_t>(selected->Id),
                                 static_cast<uint16_t>(expr.Arguments.size()), 0, expr.Line);
                        }
                        resultType = selected->ReturnType;
                        break;
                    }

                    case ExprKind::UserCall: {
                        const int32_t fnIdx = FindFunction(expr.TextA);
                        if (fnIdx < 0 && expr.TextA == "wait")
                        {
                            if (!m_InCoroutine || keepValue || expr.Arguments.size() != 1)
                            {
                                ReportError(expr.Line, expr.Column, "wait(秒数); は coroutine 内で単独で使ってください");
                                return ValueType::Void;
                            }
                            const auto seconds = EmitExpression(*expr.Arguments.front(), true);
                            EmitImplicitConversion(seconds, ValueType::Float, expr.Line, expr.Column, "wait");
                            Emit(OpCode::Wait, 0, 0, 0, expr.Line);
                            return ValueType::Void;
                        }
                        if (fnIdx < 0)
                        {
                            ReportError(expr.Line, expr.Column, "未定義の関数 '" + expr.TextA + "' です" + SuggestFunction(expr.TextA));
                            for (auto& arg : expr.Arguments)
                            {
                                EmitExpression(*arg, false);
                            }
                            resultType = ValueType::Void;
                            break;
                        }
                        const ValueType fnReturnType = m_Program.Functions[fnIdx].ReturnType;
                        // Headers stay fixed during argument emission. __init_globals is appended
                        // only after every global initializer expression has returned.
                        const auto& expectedParams = m_Program.Functions[fnIdx].ParameterTypes;
                        const auto& fnName = m_Program.Functions[fnIdx].Name;

                        const size_t requiredCount = m_Program.Functions[fnIdx].RequiredParameterCount;
                        if (expr.Arguments.size() < requiredCount || expr.Arguments.size() > expectedParams.size())
                        {
                            const std::string expected =
                                requiredCount == expectedParams.size()
                                    ? std::to_string(requiredCount)
                                    : std::to_string(requiredCount) + "〜" + std::to_string(expectedParams.size());
                            ReportError(expr.Line, expr.Column,
                                        "関数 '" + fnName +
                                            "' の引数数が一致しません（期待: " + expected +
                                            ", 実際: " + std::to_string(expr.Arguments.size()) + "）");
                        }
                        const size_t emitCount = expectedParams.size();
                        for (size_t i = 0; i < emitCount; ++i)
                        {
                            if (i < expr.Arguments.size())
                            {
                                HintArrayType(*expr.Arguments[i], expectedParams[i]);
                                const ValueType argType = EmitExpression(*expr.Arguments[i], true);
                                EmitImplicitConversion(argType, expectedParams[i], expr.Line, expr.Column,
                                                       "関数 '", fnName, "' の引数");
                            }
                            else if (ExprNode* defaultValue = FindDefaultArgument(fnName, i))
                            {
                                HintArrayType(*defaultValue, expectedParams[i]);
                                const ValueType argType = EmitDefaultArgument(*defaultValue);
                                EmitImplicitConversion(argType, expectedParams[i], defaultValue->Line,
                                                       defaultValue->Column, "関数 '", fnName, "' の引数の既定値");
                            }
                            else
                            {
                                const uint32_t defIdx = AddConstant(MakeDefaultValueForType(expectedParams[i]));
                                Emit(OpCode::PushConst, defIdx, 0, 0, expr.Line);
                            }
                        }
                        const bool schedule = m_Program.Functions[fnIdx].IsCoroutine;
                        if (schedule && keepValue)
                        {
                            ReportError(expr.Line, expr.Column, "coroutine は値を返しません");
                        }
                        Emit(schedule ? OpCode::Schedule : OpCode::CallUser, static_cast<uint32_t>(fnIdx), static_cast<uint16_t>(emitCount), 0,
                             expr.Line);
                        resultType = fnReturnType;
                        break;
                    }

                    case ExprKind::MemberField: {
                        const ValueType ownerType = EmitExpression(*expr.Left, true);
                        const MemberFieldSignature* fieldSig = ApiCatalog::FindMemberField(ownerType, expr.TextA);
                        uint16_t components = 0;
                        if (const ValueType swizzle = SwizzleType(ownerType, expr.TextA, components);
                            !fieldSig && swizzle != ValueType::Void)
                        {
                            Emit(OpCode::Swizzle, static_cast<uint32_t>(GetVectorDimension(swizzle)), components, 0,
                                 expr.Line);
                            resultType = swizzle;
                            break;
                        }
                        if (!fieldSig)
                        {
                            const bool isMethod = !ApiCatalog::FindMemberMethods(ownerType, expr.TextA).empty();
                            ReportError(expr.Line, expr.Column,
                                        "型 '" + std::string(GetValueTypeName(ownerType)) + "' にフィールド '" +
                                            expr.TextA + "' は存在しません" +
                                            (isMethod ? "。メソッドなので '" + expr.TextA + "()' と書いてください"
                                                      : SuggestMember(ownerType, expr.TextA)));
                            Emit(OpCode::Pop, 0, 0, 0, expr.Line);
                            const uint32_t zero = AddConstant(Value::MakeFloat(0.0f));
                            Emit(OpCode::PushConst, zero, 0, 0, expr.Line);
                            resultType = ValueType::Float;
                            break;
                        }
                        Emit(OpCode::GetMemberField, static_cast<uint32_t>(fieldSig->Id), 0, 0, expr.Line);
                        resultType = fieldSig->FieldType;
                        break;
                    }

                    case ExprKind::MemberMethod: {
                        const ValueType ownerType = EmitExpression(*expr.Left, true);
                        const auto methods = ApiCatalog::FindMemberMethods(ownerType, expr.TextA);
                        if (methods.empty())
                        {
                            ReportError(expr.Line, expr.Column,
                                        "型 '" + std::string(GetValueTypeName(ownerType)) + "' にメソッド '" +
                                            expr.TextA + "' は存在しません" + SuggestMember(ownerType, expr.TextA));
                            Emit(OpCode::Pop, 0, 0, 0, expr.Line);
                            for (auto& arg : expr.Arguments)
                            {
                                EmitExpression(*arg, false);
                            }
                            resultType = ValueType::Void;
                            break;
                        }

                        const MemberMethodSignature* selected = SelectOverload(methods, expr.Arguments);
                        if (!selected)
                        {
                            ReportError(expr.Line, expr.Column,
                                        "メソッド '" + std::string(GetValueTypeName(ownerType)) + "::" + expr.TextA +
                                            "' の引数が一致しません" + DescribeMismatch(methods, expr.Arguments));
                            selected = methods[0];
                        }

                        const size_t emitCount = selected->ParameterTypes.size();
                        for (size_t i = 0; i < emitCount; ++i)
                        {
                            if (i < expr.Arguments.size())
                            {
                                HintArrayType(*expr.Arguments[i], selected->ParameterTypes[i]);
                                const ValueType argType = EmitExpression(*expr.Arguments[i], true);
                                EmitImplicitConversion(argType, selected->ParameterTypes[i], expr.Line, expr.Column,
                                                       selected->DisplaySignature);
                            }
                            else
                            {
                                const uint32_t defIdx =
                                    AddConstant(MakeDefaultValueForType(selected->ParameterTypes[i]));
                                Emit(OpCode::PushConst, defIdx, 0, 0, expr.Line);
                            }
                        }

                        Emit(OpCode::CallBuiltinMethod, static_cast<uint32_t>(selected->Id),
                             static_cast<uint16_t>(emitCount), 0, expr.Line);
                        resultType = selected->ReturnType;
                        break;
                    }

                    case ExprKind::Unary: {
                        if (expr.Operator == TokenKind::Bang)
                        {
                            EmitConditionAsBool(*expr.Left);
                            Emit(OpCode::LogicalNot, 0, 0, 0, expr.Line);
                            resultType = ValueType::Bool;
                        }
                        else if (expr.Operator == TokenKind::Tilde)
                        {
                            if (EmitExpression(*expr.Left, true) != ValueType::Int)
                            {
                                ReportError(expr.Line, expr.Column, "'~' は int にのみ使用できます");
                            }
                            Emit(OpCode::BitNotInt, 0, 0, 0, expr.Line);
                            resultType = ValueType::Int;
                        }
                        else if (expr.Operator == TokenKind::Minus)
                        {
                            const ValueType operandType = EmitExpression(*expr.Left, true);
                            if (operandType == ValueType::Int)
                            {
                                Emit(OpCode::NegateInt, 0, 0, 0, expr.Line);
                            }
                            else if (operandType == ValueType::Float)
                            {
                                Emit(OpCode::NegateFloat, 0, 0, 0, expr.Line);
                            }
                            else if (IsVectorType(operandType))
                            {
                                Emit(OpCode::NegateVector, static_cast<uint32_t>(GetVectorDimension(operandType)), 0, 0,
                                     expr.Line);
                            }
                            else
                            {
                                ReportError(expr.Line, expr.Column, "単項 '-' は数値またはベクトルにのみ使用できます");
                            }
                            resultType = operandType;
                        }
                        break;
                    }

                    case ExprKind::Conditional: {
                        resultType = InferExprType(expr);
                        const ValueType first = InferExprType(*expr.Arguments[0]);
                        const ValueType second = InferExprType(*expr.Arguments[1]);
                        if (resultType == ValueType::Void && first != ValueType::Void && second != ValueType::Void)
                        {
                            ReportError(expr.Line, expr.Column,
                                        "'?:' の2つの値の型が違います（" + std::string(GetValueTypeName(first)) + " と " +
                                            GetValueTypeName(second) + "）");
                            resultType = first;
                        }
                        const uint32_t jumpToElse = EmitFalseBranch(*expr.Left, expr.Line);
                        EmitBranchValue(*expr.Arguments[0], resultType);
                        const uint32_t jumpToEnd = Emit(OpCode::Jump, 0, 0, 0, expr.Line);
                        PatchJump(jumpToElse, CurrentIp());
                        EmitBranchValue(*expr.Arguments[1], resultType);
                        PatchJump(jumpToEnd, CurrentIp());
                        break;
                    }

                    case ExprKind::ArrayLiteral: {
                        ValueType arrayType = InferExprType(expr);
                        if (arrayType == ValueType::Void)
                        {
                            ReportError(expr.Line, expr.Column,
                                        expr.Arguments.empty()
                                            ? "空の配列 [] の型が分かりません。float[] a = []; のように型を書いてください"
                                            : "配列の要素の型をそろえてください（使える型は数値・ベクトル・string・Entity です）");
                            arrayType = ValueType::FloatArray;
                            for (auto& argument : expr.Arguments)
                            {
                                EmitExpression(*argument, false);
                            }
                            expr.Arguments.clear();
                        }
                        for (auto& argument : expr.Arguments)
                        {
                            const ValueType type = EmitExpression(*argument, true);
                            EmitImplicitConversion(type, ArrayElementType(arrayType), argument->Line, argument->Column,
                                                   "配列の要素");
                        }
                        Emit(OpCode::NewArray, static_cast<uint32_t>(arrayType),
                             static_cast<uint16_t>(expr.Arguments.size()), 0, expr.Line);
                        resultType = arrayType;
                        break;
                    }

                    case ExprKind::SizedArray: {
                        if (expr.Arguments.size() != 1 || InferExprType(*expr.Arguments[0]) != ValueType::Int)
                        {
                            ReportError(expr.Line, expr.Column, "配列の長さには int を1つ指定してください");
                            Emit(OpCode::PushConst, AddConstant(Value::MakeInt(0)), 0, 0, expr.Line);
                        }
                        else
                        {
                            EmitExpression(*expr.Arguments[0], true);
                        }
                        Emit(OpCode::NewArraySized, static_cast<uint32_t>(expr.TargetType), 0, 0, expr.Line);
                        resultType = expr.TargetType;
                        break;
                    }

                    case ExprKind::Index: {
                        const ValueType elementType = EmitArrayAndIndex(expr);
                        Emit(OpCode::LoadElement, 0, 0, 0, expr.Line);
                        resultType = elementType;
                        break;
                    }

                    case ExprKind::IncDec: {
                        return EmitIncDec(expr, keepValue);
                    }

                    case ExprKind::Binary: {
                        resultType = EmitBinary(expr);
                        break;
                    }

                    case ExprKind::Assign: {
                        return EmitAssignment(expr, keepValue);
                    }
                }

                if (!keepValue && resultType != ValueType::Void)
                {
                    Emit(OpCode::Pop, 0, 0, 0, expr.Line);
                    return ValueType::Void;
                }
                return resultType;
            }
        };

        // Fault-tolerant symbol & receiver type scanner for live UNA Code Space autocomplete
        struct ScopedEditorSymbol
        {
            EditorSymbolInfo Info;
            int BraceDepth = 0;
        };

        ValueType GuessInitializerTokensType(const std::vector<Token>& tokens, size_t startIdx,
                                             const std::vector<ScopedEditorSymbol>& activeSymbols)
        {
            if (startIdx >= tokens.size())
            {
                return ValueType::Void;
            }
            const Token& first = tokens[startIdx];
            if (first.Kind == TokenKind::FloatLiteral)
            {
                return ValueType::Float;
            }
            if (first.Kind == TokenKind::IntLiteral)
            {
                return ValueType::Int;
            }
            if (first.Kind == TokenKind::StringLiteral || first.Kind == TokenKind::InterpolatedString)
            {
                return ValueType::String;
            }
            if (first.Kind == TokenKind::LBracket) // [1, 2]
            {
                return ArrayTypeOf(GuessInitializerTokensType(tokens, startIdx + 1, activeSymbols));
            }
            if (first.Kind != TokenKind::Identifier)
            {
                return ValueType::Void;
            }
            if (first.Text == "new" && startIdx + 1 < tokens.size()) // new float[8]
            {
                ValueType element = ValueType::Void;
                return TryParseValueType(tokens[startIdx + 1].Text, element) ? ArrayTypeOf(element) : ValueType::Void;
            }
            if (first.Text == "true" || first.Text == "false")
            {
                return ValueType::Bool;
            }
            if (first.Text == "self")
            {
                return ValueType::Entity;
            }
            if (first.Text == "transform")
            {
                return ValueType::Transform;
            }

            ValueType vecType = ValueType::Void;
            if (TryParseValueType(first.Text, vecType))
            {
                if (startIdx + 1 < tokens.size() && tokens[startIdx + 1].Kind == TokenKind::LBracket) // float[](8)
                {
                    return ArrayTypeOf(vecType);
                }
                if (IsVectorType(vecType) || vecType == ValueType::String || vecType == ValueType::Int ||
                    vecType == ValueType::Float || vecType == ValueType::Bool)
                {
                    return vecType;
                }
            }

            // GetComponent<T>() or AddComponent<T>()
            if ((first.Text == "GetComponent" || first.Text == "AddComponent") && startIdx + 2 < tokens.size() &&
                tokens[startIdx + 1].Kind == TokenKind::Less && tokens[startIdx + 2].Kind == TokenKind::Identifier)
            {
                ValueType comp = ValueType::Void;
                if (TryParseComponentType(tokens[startIdx + 2].Text, comp))
                {
                    return comp;
                }
            }
            if (first.Text == "HasComponent")
            {
                return ValueType::Bool;
            }

            // Namespace::Member
            if (startIdx + 2 < tokens.size() && tokens[startIdx + 1].Kind == TokenKind::ColonColon &&
                tokens[startIdx + 2].Kind == TokenKind::Identifier)
            {
                const std::string& ns = first.Text;
                const std::string& mem = tokens[startIdx + 2].Text;
                if (const auto* c = ApiCatalog::FindStaticConstant(ns, mem))
                {
                    return c->ValueData.Type;
                }
                const auto fns = ApiCatalog::FindStaticFunctions(ns, mem);
                if (!fns.empty())
                {
                    return fns[0]->ReturnType;
                }
            }

            // idx が '(' を指していれば、対応する ')' の次まで進める
            auto skipParenGroup = [&tokens](size_t& idx) {
                if (idx >= tokens.size() || tokens[idx].Kind != TokenKind::LParen)
                {
                    return;
                }
                int parenDepth = 1;
                ++idx;
                while (idx < tokens.size() && parenDepth > 0)
                {
                    if (tokens[idx].Kind == TokenKind::LParen)
                    {
                        ++parenDepth;
                    }
                    else if (tokens[idx].Kind == TokenKind::RParen)
                    {
                        --parenDepth;
                    }
                    ++idx;
                }
            };

            // Lookup variable and optional member chain (`entity.GetComponent<Transform>()` or `tr.Position`)
            ValueType currentType = ValueType::Void;
            for (int i = static_cast<int>(activeSymbols.size()) - 1; i >= 0; --i)
            {
                if (!activeSymbols[i].Info.IsFunction && activeSymbols[i].Info.Name == first.Text)
                {
                    currentType = activeSymbols[i].Info.Type;
                    break;
                }
            }

            size_t idx = startIdx + 1;

            // ユーザー定義関数の呼び出し（`FindCamera().Position` など）は戻り値型から辿る
            const bool isCall = idx < tokens.size() && tokens[idx].Kind == TokenKind::LParen;
            if (currentType == ValueType::Void && isCall)
            {
                for (const auto& symbol : activeSymbols)
                {
                    if (symbol.Info.IsFunction && symbol.Info.Name == first.Text)
                    {
                        currentType = symbol.Info.Type;
                        skipParenGroup(idx);
                        break;
                    }
                }
            }

            // values[i] → the element type
            const auto takeIndexes = [&] {
                while (IsArrayType(currentType) && idx < tokens.size() && tokens[idx].Kind == TokenKind::LBracket)
                {
                    int depth = 0;
                    do
                    {
                        depth += tokens[idx].Kind == TokenKind::LBracket   ? 1
                                 : tokens[idx].Kind == TokenKind::RBracket ? -1
                                                                           : 0;
                        ++idx;
                    } while (idx < tokens.size() && depth > 0);
                    currentType = ArrayElementType(currentType);
                }
            };
            takeIndexes();
            while (currentType != ValueType::Void && idx + 1 < tokens.size() && tokens[idx].Kind == TokenKind::Dot &&
                   tokens[idx + 1].Kind == TokenKind::Identifier)
            {
                const std::string& member = tokens[idx + 1].Text;
                idx += 2;
                if ((member == "GetComponent" || member == "AddComponent") && idx + 1 < tokens.size() &&
                    tokens[idx].Kind == TokenKind::Less && tokens[idx + 1].Kind == TokenKind::Identifier)
                {
                    ValueType comp = ValueType::Void;
                    if (TryParseComponentType(tokens[idx + 1].Text, comp))
                    {
                        currentType = comp;
                    }
                    break;
                }
                if (const auto* field = ApiCatalog::FindMemberField(currentType, member))
                {
                    currentType = field->FieldType;
                    takeIndexes();
                    continue;
                }
                const auto methods = ApiCatalog::FindMemberMethods(currentType, member);
                if (!methods.empty())
                {
                    currentType = methods[0]->ReturnType;
                    skipParenGroup(idx);
                    takeIndexes();
                    continue;
                }
                break;
            }
            return currentType;
        }

        std::vector<Token> TokenizeEditorPrefix(const std::string& source, size_t limitOffset)
        {
            const size_t clampedOffset = (limitOffset < source.size()) ? limitOffset : source.size();
            std::vector<Token> tokens;
            std::vector<Diagnostic> ignoredDiagnostics;
            Lexer::Tokenize(source.substr(0, clampedOffset), tokens, ignoredDiagnostics, false);
            return tokens;
        }

        void ScanActiveScopedSymbols(const std::vector<Token>& tokens, std::vector<ScopedEditorSymbol>& outActive)
        {
            outActive.clear();
            int braceDepth = 0;
            int parenDepth = 0;
            bool pendingHeaderScope = false;
            std::vector<std::string_view> enums;
            for (size_t i = 0; i + 1 < tokens.size(); ++i)
            {
                if (tokens[i].Kind == TokenKind::Identifier && tokens[i].Text == "enum")
                {
                    enums.push_back(tokens[i + 1].Text);
                }
            }

            for (size_t i = 0; i + 1 < tokens.size(); ++i)
            {
                const Token& tok = tokens[i];
                if (tok.Kind == TokenKind::LParen)
                {
                    ++parenDepth;
                    continue;
                }
                if (tok.Kind == TokenKind::RParen)
                {
                    if (parenDepth > 0)
                    {
                        --parenDepth;
                    }
                    continue;
                }
                if (tok.Kind == TokenKind::LBrace)
                {
                    ++braceDepth;
                    pendingHeaderScope = false;
                    continue;
                }
                if (tok.Kind == TokenKind::RBrace)
                {
                    while (!outActive.empty() && outActive.back().BraceDepth >= braceDepth)
                    {
                        outActive.pop_back();
                    }
                    if (braceDepth > 0)
                    {
                        --braceDepth;
                    }
                    continue;
                }

                if (tok.Kind != TokenKind::Identifier)
                {
                    continue;
                }

                ValueType parsedType = ValueType::Void;
                const bool isAuto = (tok.Text == "auto");
                bool isExplicitType = !isAuto && TryParseValueType(tok.Text, parsedType);
                if (!isAuto && !isExplicitType && std::find(enums.begin(), enums.end(), tok.Text) != enums.end())
                {
                    parsedType = ValueType::Int;
                    isExplicitType = true;
                }
                if (!isAuto && !isExplicitType)
                {
                    continue;
                }
                if (isExplicitType && i + 2 < tokens.size() && tokens[i + 1].Kind == TokenKind::LBracket &&
                    tokens[i + 2].Kind == TokenKind::RBracket)
                {
                    parsedType = ArrayTypeOf(parsedType);
                    i += 2;
                }
                if (i + 1 >= tokens.size() || tokens[i + 1].Kind != TokenKind::Identifier)
                {
                    continue;
                }
                const Token& nameTok = tokens[i + 1];
                if (Lexer::IsKeyword(nameTok.Text) || Lexer::IsTypeKeyword(nameTok.Text))
                {
                    continue;
                }

                // Function header declaration: `ReturnType FuncName(...)`
                if (isExplicitType && i + 2 < tokens.size() && tokens[i + 2].Kind == TokenKind::LParen &&
                    parenDepth == 0)
                {
                    EditorSymbolInfo fnInfo{};
                    fnInfo.Name = nameTok.Text;
                    fnInfo.Type = parsedType;
                    fnInfo.IsFunction = true;
                    fnInfo.Signature = std::string(GetValueTypeName(parsedType)) + " " + nameTok.Text + "(...)";
                    outActive.push_back({std::move(fnInfo), braceDepth});
                    pendingHeaderScope = true;
                    ++i;
                    continue;
                }

                // Variable or parameter declaration
                ValueType resolved = parsedType;
                if (isAuto && i + 3 < tokens.size() && tokens[i + 2].Kind == TokenKind::Equal)
                {
                    resolved = GuessInitializerTokensType(tokens, i + 3, outActive);
                }
                else if (isAuto && i + 3 < tokens.size() &&
                         (tokens[i + 2].Kind == TokenKind::Colon || tokens[i + 2].Text == "in"))
                {
                    const ValueType array = GuessInitializerTokensType(tokens, i + 3, outActive);
                    resolved = IsArrayType(array) ? ArrayElementType(array) : ValueType::Void;
                }
                if (resolved == ValueType::Void && !isAuto)
                {
                    continue;
                }
                const int targetDepth = (parenDepth > 0 || pendingHeaderScope) ? (braceDepth + 1) : braceDepth;
                EditorSymbolInfo varInfo{};
                varInfo.Name = nameTok.Text;
                varInfo.Type = resolved;
                varInfo.IsFunction = false;
                varInfo.Signature = std::string(GetValueTypeName(resolved)) + " " + nameTok.Text;
                outActive.push_back({std::move(varInfo), targetDepth});
                ++i;
            }
        }
    }

    const char* GetContactCallbackName(ContactCallback callback)
    {
        switch (callback)
        {
            case ContactCallback::CollisionEnter:
                return "OnCollisionEnter";
            case ContactCallback::CollisionStay:
                return "OnCollisionStay";
            case ContactCallback::CollisionExit:
                return "OnCollisionExit";
            case ContactCallback::TriggerEnter:
                return "OnTriggerEnter";
            case ContactCallback::TriggerStay:
                return "OnTriggerStay";
            case ContactCallback::TriggerExit:
                return "OnTriggerExit";
            default:
                return "";
        }
    }

    bool Compiler::Compile(const std::string& source, CompiledProgram& outProgram,
                           std::vector<Diagnostic>& outDiagnostics)
    {
        outProgram = CompiledProgram{};
        outDiagnostics.clear();

        std::vector<Token> tokens;
        if (!Lexer::Tokenize(source, tokens, outDiagnostics, false))
        {
            return false;
        }

        // Ensure string pool index 0 is always the empty string ""
        outProgram.StringLiterals.push_back("");

        try
        {
            std::vector<ParsedGlobalDecl> globals;
            std::vector<ParsedFunctionDecl> functions;
            Parser parser(tokens, outDiagnostics);
            std::vector<ParsedEnumDecl> enums;
            parser.ParseProgram(globals, functions, enums);

            if (!outDiagnostics.empty())
            {
                return false;
            }

            BytecodeEmitter emitter(outProgram, outDiagnostics, enums);
            const bool compiled = emitter.CompileParsed(globals, functions);
            if (compiled) // After an error, code that was skipped would look unused.
            {
                emitter.AppendWarnings();
            }
            return compiled;
        }
        catch (const CompilationDepthError& error)
        {
            outProgram = CompiledProgram{};
            outDiagnostics.push_back({error.Line, error.Column, false, "式または文の入れ子が深すぎます。処理を分けてください。"});
            return false;
        }
    }

    void Compiler::CollectVisibleSymbols(const std::string& source, size_t cursorByteOffset,
                                         std::vector<EditorSymbolInfo>& outSymbols)
    {
        outSymbols.clear();
        std::vector<ScopedEditorSymbol> scoped;
        ScanActiveScopedSymbols(TokenizeEditorPrefix(source, cursorByteOffset), scoped);
        // Keep first-declaration order (completion tie-breaker), but prefer the innermost binding.
        // Views point into the finished, unchanged scoped array, never the growing output vector.
        std::unordered_map<std::string_view, size_t> variables, functions;
        outSymbols.reserve(scoped.size());
        for (const auto& entry : scoped)
        {
            auto& index = entry.Info.IsFunction ? functions : variables;
            const auto [position, inserted] = index.try_emplace(entry.Info.Name, outSymbols.size());
            if (inserted)
            {
                outSymbols.push_back(entry.Info);
            }
            else
            {
                outSymbols[position->second] = entry.Info;
            }
        }
    }

    bool Compiler::InferReceiverTypeBeforeDot(const std::string& source, size_t dotByteOffset,
                                              ValueType& outReceiverType)
    {
        outReceiverType = ValueType::Void;
        if (dotByteOffset == 0 || dotByteOffset > source.size())
        {
            return false;
        }

        // Scope and receiver must use the same prefix, including partially typed tokens.
        auto tokens = TokenizeEditorPrefix(source, dotByteOffset);
        if (tokens.size() < 2)
        {
            return false;
        }
        std::vector<ScopedEditorSymbol> scoped;
        ScanActiveScopedSymbols(tokens, scoped);

        // Remove trailing EOF token
        tokens.pop_back();
        if (tokens.empty())
        {
            return false;
        }

        // Walk backward across balanced parentheses/angle brackets and dots to find the start of the postfix chain
        int index = static_cast<int>(tokens.size()) - 1;
        while (index >= 0)
        {
            if (tokens[index].Kind == TokenKind::RBracket)
            {
                int depth = 0;
                do
                {
                    depth += tokens[index].Kind == TokenKind::RBracket   ? 1
                             : tokens[index].Kind == TokenKind::LBracket ? -1
                                                                         : 0;
                    --index;
                } while (index >= 0 && depth > 0);
                const bool indexed = index >= 0 && (tokens[index].Kind == TokenKind::Identifier ||
                                                    tokens[index].Kind == TokenKind::RParen ||
                                                    tokens[index].Kind == TokenKind::RBracket);
                if (!indexed)
                {
                    ++index; // An array literal is the receiver itself.
                    break;
                }
                continue;
            }
            if (tokens[index].Kind == TokenKind::RParen)
            {
                int depth = 1;
                --index;
                while (index >= 0 && depth > 0)
                {
                    if (tokens[index].Kind == TokenKind::RParen)
                    {
                        ++depth;
                    }
                    else if (tokens[index].Kind == TokenKind::LParen)
                    {
                        --depth;
                    }
                    --index;
                }
                if (index >= 0 && tokens[index].Kind == TokenKind::Greater)
                {
                    while (index >= 0 && tokens[index].Kind != TokenKind::Less)
                    {
                        --index;
                    }
                    --index;
                }
            }

            if (index >= 0 && tokens[index].Kind == TokenKind::Identifier)
            {
                if (index >= 2 && tokens[index - 1].Kind == TokenKind::ColonColon &&
                    tokens[index - 2].Kind == TokenKind::Identifier)
                {
                    index -= 2;
                    break;
                }
                if (index >= 1 && tokens[index - 1].Kind == TokenKind::Dot)
                {
                    index -= 2;
                    continue;
                }
                break;
            }
            break;
        }

        if (index < 0 || index >= static_cast<int>(tokens.size()))
        {
            return false;
        }

        outReceiverType = GuessInitializerTokensType(tokens, static_cast<size_t>(index), scoped);
        return outReceiverType != ValueType::Void;
    }
}
