#include "pch.h"
#include "unalexer.h"
#include "unaapi.h"
#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdlib>
#include <system_error>

namespace Una
{
    namespace
    {
        bool IsIdentifierStart(unsigned char ch)
        {
            return std::isalpha(ch) != 0 || ch == '_';
        }

        bool IsIdentifierContinue(unsigned char ch)
        {
            return std::isalnum(ch) != 0 || ch == '_';
        }
    }

    bool Lexer::IsKeyword(const std::string& identifier)
    {
        static const char* const keywords[] = {
            "coroutine", "wait",
            "if",   "else",  "for",  "while",   "switch", "case",  "default", "break",   "continue", "return",
            "true", "false", "null", "nullptr", "auto",   "const", "public",  "private", "class",    "struct",
        };
        for (const char* keyword : keywords)
        {
            if (identifier == keyword)
            {
                return true;
            }
        }
        return false;
    }

    bool Lexer::IsTypeKeyword(const std::string& identifier)
    {
        ValueType parsedType = ValueType::Void;
        return TryParseValueType(identifier, parsedType);
    }

    static bool TokenizeFrom(const std::string& source, std::vector<Token>& outTokens,
                             std::vector<Diagnostic>& outDiagnostics, bool includeComments,
                             size_t cursor, int line, int column)
    {
        const size_t totalLength = source.size();

        auto advanceChar = [&]() -> char {
            const char ch = source[cursor];
            ++cursor;
            if (ch == '\n')
            {
                ++line;
                column = 1;
            }
            else
            {
                ++column;
            }
            return ch;
        };

        auto peekChar = [&](size_t lookahead = 0) -> char {
            if (cursor + lookahead >= totalLength)
            {
                return '\0';
            }
            return source[cursor + lookahead];
        };

        auto emitSimple = [&](TokenKind kind, size_t count) {
            Token token{};
            token.Kind = kind;
            token.Line = line;
            token.Column = column;
            token.StartOffset = cursor;
            token.Length = count;
            token.Text = source.substr(cursor, count);
            for (size_t i = 0; i < count; ++i)
            {
                advanceChar();
            }
            outTokens.push_back(std::move(token));
        };

        while (cursor < totalLength)
        {
            const unsigned char current = static_cast<unsigned char>(peekChar(0));

            if (current == ' ' || current == '\t' || current == '\r' || current == '\n')
            {
                advanceChar();
                continue;
            }

            // Single-line comment //
            if (current == '/' && peekChar(1) == '/')
            {
                const int startLine = line;
                const int startColumn = column;
                const size_t startOffset = cursor;
                while (cursor < totalLength && peekChar(0) != '\n')
                {
                    advanceChar();
                }
                if (includeComments)
                {
                    Token commentToken{};
                    commentToken.Kind = TokenKind::Comment;
                    commentToken.Line = startLine;
                    commentToken.Column = startColumn;
                    commentToken.StartOffset = startOffset;
                    commentToken.Length = cursor - startOffset;
                    commentToken.Text = source.substr(startOffset, cursor - startOffset);
                    outTokens.push_back(std::move(commentToken));
                }
                continue;
            }

            // Multi-line block comment /* ... */
            if (current == '/' && peekChar(1) == '*')
            {
                const int startLine = line;
                const int startColumn = column;
                const size_t startOffset = cursor;
                advanceChar();
                advanceChar();
                bool closed = false;
                while (cursor < totalLength)
                {
                    if (peekChar(0) == '*' && peekChar(1) == '/')
                    {
                        advanceChar();
                        advanceChar();
                        closed = true;
                        break;
                    }
                    advanceChar();
                }
                if (!closed)
                {
                    outDiagnostics.push_back(
                        {startLine, startColumn, false, "ブロックコメント '/*' が閉じられていません"});
                }
                if (includeComments)
                {
                    Token commentToken{};
                    commentToken.Kind = TokenKind::Comment;
                    commentToken.Line = startLine;
                    commentToken.Column = startColumn;
                    commentToken.StartOffset = startOffset;
                    commentToken.Length = cursor - startOffset;
                    commentToken.Text = source.substr(startOffset, cursor - startOffset);
                    outTokens.push_back(std::move(commentToken));
                }
                continue;
            }

            // String literal "..."
            if (current == '"')
            {
                const int startLine = line;
                const int startColumn = column;
                const size_t startOffset = cursor;
                advanceChar();
                std::string unescaped;
                bool closed = false;
                while (cursor < totalLength)
                {
                    const char ch = peekChar(0);
                    if (ch == '\n' || ch == '\r')
                    {
                        break;
                    }
                    advanceChar();
                    if (ch == '"')
                    {
                        closed = true;
                        break;
                    }
                    if (ch == '\\' && cursor < totalLength)
                    {
                        const char escaped = advanceChar();
                        switch (escaped)
                        {
                            case 'n':
                                unescaped.push_back('\n');
                                break;

                            case 'r':
                                unescaped.push_back('\r');
                                break;

                            case 't':
                                unescaped.push_back('\t');
                                break;

                            case '\\':
                                unescaped.push_back('\\');
                                break;

                            case '"':
                                unescaped.push_back('"');
                                break;

                            default:
                                unescaped.push_back(escaped);
                                break;
                        }
                    }
                    else
                    {
                        unescaped.push_back(ch);
                    }
                }
                if (!closed)
                {
                    outDiagnostics.push_back(
                        {startLine, startColumn, false, "文字列リテラル '\"' が閉じられていません"});
                }
                Token stringToken{};
                stringToken.Kind = TokenKind::StringLiteral;
                stringToken.Line = startLine;
                stringToken.Column = startColumn;
                stringToken.StartOffset = startOffset;
                stringToken.Length = cursor - startOffset;
                stringToken.Text = std::move(unescaped);
                outTokens.push_back(std::move(stringToken));
                continue;
            }

            // Number literal (integer or float)
            if (std::isdigit(current) != 0 ||
                (current == '.' && std::isdigit(static_cast<unsigned char>(peekChar(1))) != 0))
            {
                const int startLine = line;
                const int startColumn = column;
                const size_t startOffset = cursor;
                bool isFloat = false;

                while (std::isdigit(static_cast<unsigned char>(peekChar(0))) != 0)
                {
                    advanceChar();
                }
                if (peekChar(0) == '.' && peekChar(1) != '.')
                {
                    isFloat = true;
                    advanceChar();
                    while (std::isdigit(static_cast<unsigned char>(peekChar(0))) != 0)
                    {
                        advanceChar();
                    }
                }
                if (peekChar(0) == 'e' || peekChar(0) == 'E')
                {
                    isFloat = true;
                    advanceChar();
                    if (peekChar(0) == '+' || peekChar(0) == '-')
                    {
                        advanceChar();
                    }
                    while (std::isdigit(static_cast<unsigned char>(peekChar(0))) != 0)
                    {
                        advanceChar();
                    }
                }
                const size_t numberEnd = cursor; // Keep the optional suffix in the token, not the numeric conversion.
                if (peekChar(0) == 'f' || peekChar(0) == 'F')
                {
                    isFloat = true;
                    advanceChar();
                }

                Token numberToken{};
                numberToken.Line = startLine;
                numberToken.Column = startColumn;
                numberToken.StartOffset = startOffset;
                numberToken.Length = cursor - startOffset;
                numberToken.Text = source.substr(startOffset, numberToken.Length);

                if (isFloat)
                {
                    numberToken.Kind = TokenKind::FloatLiteral;
                    const char* end = source.data() + numberEnd;
                    const auto parsed = std::from_chars(source.data() + startOffset, end, numberToken.FloatValue);
                    if (parsed.ptr != end || parsed.ec != std::errc{})
                    {
                        const char* message = parsed.ec == std::errc::result_out_of_range
                                                  ? "浮動小数点リテラルが float の範囲外です"
                                                  : "浮動小数点リテラルの指数には数字が必要です";
                        outDiagnostics.push_back({startLine, startColumn, false, message});
                    }
                }
                else
                {
                    numberToken.Kind = TokenKind::IntLiteral;
                    numberToken.IntValue = static_cast<int32_t>(std::strtol(numberToken.Text.c_str(), nullptr, 10));
                }
                outTokens.push_back(std::move(numberToken));
                continue;
            }

            // Identifier or keyword
            if (IsIdentifierStart(current))
            {
                const int startLine = line;
                const int startColumn = column;
                const size_t startOffset = cursor;
                while (IsIdentifierContinue(static_cast<unsigned char>(peekChar(0))))
                {
                    advanceChar();
                }
                Token identToken{};
                identToken.Kind = TokenKind::Identifier;
                identToken.Line = startLine;
                identToken.Column = startColumn;
                identToken.StartOffset = startOffset;
                identToken.Length = cursor - startOffset;
                identToken.Text = source.substr(startOffset, cursor - startOffset);
                outTokens.push_back(std::move(identToken));
                continue;
            }

            // Two-character operators
            const char next = peekChar(1);
            if (current == ':' && next == ':')
            {
                emitSimple(TokenKind::ColonColon, 2);
                continue;
            }
            if (current == '+' && next == '+')
            {
                emitSimple(TokenKind::PlusPlus, 2);
                continue;
            }
            if (current == '-' && next == '-')
            {
                emitSimple(TokenKind::MinusMinus, 2);
                continue;
            }
            if (current == '+' && next == '=')
            {
                emitSimple(TokenKind::PlusEqual, 2);
                continue;
            }
            if (current == '-' && next == '=')
            {
                emitSimple(TokenKind::MinusEqual, 2);
                continue;
            }
            if (current == '*' && next == '=')
            {
                emitSimple(TokenKind::StarEqual, 2);
                continue;
            }
            if (current == '/' && next == '=')
            {
                emitSimple(TokenKind::SlashEqual, 2);
                continue;
            }
            if (current == '=' && next == '=')
            {
                emitSimple(TokenKind::EqualEqual, 2);
                continue;
            }
            if (current == '!' && next == '=')
            {
                emitSimple(TokenKind::BangEqual, 2);
                continue;
            }
            if (current == '<' && next == '=')
            {
                emitSimple(TokenKind::LessEqual, 2);
                continue;
            }
            if (current == '>' && next == '=')
            {
                emitSimple(TokenKind::GreaterEqual, 2);
                continue;
            }
            if (current == '&' && next == '&')
            {
                emitSimple(TokenKind::AmpAmp, 2);
                continue;
            }
            if (current == '|' && next == '|')
            {
                emitSimple(TokenKind::PipePipe, 2);
                continue;
            }

            // Single-character punctuation & operators
            switch (current)
            {
                case '@':
                    emitSimple(TokenKind::At, 1);
                    break;

                case '(':
                    emitSimple(TokenKind::LParen, 1);
                    break;

                case ')':
                    emitSimple(TokenKind::RParen, 1);
                    break;

                case '{':
                    emitSimple(TokenKind::LBrace, 1);
                    break;

                case '}':
                    emitSimple(TokenKind::RBrace, 1);
                    break;

                case '[':
                    emitSimple(TokenKind::LBracket, 1);
                    break;

                case ']':
                    emitSimple(TokenKind::RBracket, 1);
                    break;

                case ',':
                    emitSimple(TokenKind::Comma, 1);
                    break;

                case ';':
                    emitSimple(TokenKind::Semicolon, 1);
                    break;

                case ':':
                    emitSimple(TokenKind::Colon, 1);
                    break;

                case '.':
                    emitSimple(TokenKind::Dot, 1);
                    break;

                case '+':
                    emitSimple(TokenKind::Plus, 1);
                    break;

                case '-':
                    emitSimple(TokenKind::Minus, 1);
                    break;

                case '*':
                    emitSimple(TokenKind::Star, 1);
                    break;

                case '/':
                    emitSimple(TokenKind::Slash, 1);
                    break;

                case '%':
                    emitSimple(TokenKind::Percent, 1);
                    break;

                case '=':
                    emitSimple(TokenKind::Equal, 1);
                    break;

                case '!':
                    emitSimple(TokenKind::Bang, 1);
                    break;

                case '<':
                    emitSimple(TokenKind::Less, 1);
                    break;

                case '>':
                    emitSimple(TokenKind::Greater, 1);
                    break;

                default: {
                    const int errLine = line;
                    const int errColumn = column;
                    const char unknownChar = advanceChar();
                    std::string message = "認識できない文字 '";
                    message.push_back(unknownChar);
                    message += "' があります";
                    outDiagnostics.push_back({errLine, errColumn, false, std::move(message)});
                    break;
                }
            }
        }

        Token eofToken{};
        eofToken.Kind = TokenKind::EndOfFile;
        eofToken.Line = line;
        eofToken.Column = column;
        eofToken.StartOffset = totalLength;
        eofToken.Length = 0;
        outTokens.push_back(std::move(eofToken));

        return outDiagnostics.empty();
    }

    bool Lexer::Tokenize(const std::string& source, std::vector<Token>& outTokens,
                         std::vector<Diagnostic>& outDiagnostics, bool includeComments)
    {
        outTokens.clear();
        outDiagnostics.clear();
        outTokens.reserve(source.size() / 4 + 16);
        return TokenizeFrom(source, outTokens, outDiagnostics, includeComments, 0, 1, 1);
    }

    void Lexer::UpdateHighlightTokens(const std::string& source, std::vector<Token>& tokens, size_t unchangedBytes)
    {
        std::vector<Diagnostic> ignored;
        if (unchangedBytes >= 2 && unchangedBytes <= source.size() && !tokens.empty() &&
            tokens.back().Kind == TokenKind::EndOfFile && unchangedBytes <= tokens.back().StartOffset)
        {
            // A token can inspect two bytes beyond its end (e.g. "1.." vs "1.2").
            // Restart at least two bytes back so all earlier lookahead remains valid.
            // Use a token boundary, not the line: comments and escaped strings can span lines.
            auto restart = std::upper_bound(tokens.begin(), tokens.end(), unchangedBytes - 2,
                [](size_t offset, const Token& token) { return offset < token.StartOffset; });
            if (restart != tokens.begin())
            {
                --restart;
                const size_t offset = restart->StartOffset;
                const int line = restart->Line;
                const int column = restart->Column;
                tokens.erase(restart, tokens.end());
                TokenizeFrom(source, tokens, ignored, true, offset, line, column);
                return;
            }
        }
        Tokenize(source, tokens, ignored, true);
    }
}
