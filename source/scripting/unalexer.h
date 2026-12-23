#pragma once

#include "unatypes.h"
#include <cstdint>
#include <string>
#include <vector>

namespace Una
{
    enum class TokenKind : uint8_t
    {
        EndOfFile = 0,
        Identifier,
        IntLiteral,
        FloatLiteral,
        StringLiteral,
        Comment,

        At,         // @
        LParen,     // (
        RParen,     // )
        LBrace,     // {
        RBrace,     // }
        LBracket,   // [
        RBracket,   // ]
        Comma,      // ,
        Semicolon,  // ;
        Colon,      // :
        ColonColon, // ::
        Dot,        // .

        Plus,       // +
        Minus,      // -
        Star,       // *
        Slash,      // /
        Percent,    // %
        PlusPlus,   // ++
        MinusMinus, // --
        PlusEqual,  // +=
        MinusEqual, // -=
        StarEqual,  // *=
        SlashEqual, // /=

        Equal,        // =
        EqualEqual,   // ==
        Bang,         // !
        BangEqual,    // !=
        Less,         // <
        LessEqual,    // <=
        Greater,      // >
        GreaterEqual, // >=
        AmpAmp,       // &&
        PipePipe,     // ||

        Question,            // ?
        PercentEqual,        // %=
        Amp,                 // &
        Pipe,                // |
        Caret,               // ^
        Tilde,               // ~
        LessLess,            // <<
        GreaterGreater,      // >>
        AmpEqual,            // &=
        PipeEqual,           // |=
        CaretEqual,          // ^=
        LessLessEqual,       // <<=
        GreaterGreaterEqual, // >>=
        // $"HP {hp}": Text holds the source between the quotes, with escapes and {expressions} untouched.
        InterpolatedString,
    };

    struct Token
    {
        TokenKind Kind = TokenKind::EndOfFile;
        int Line = 1;
        int Column = 1;
        size_t StartOffset = 0;
        size_t Length = 0;
        std::string Text;
        int32_t IntValue = 0;
        float FloatValue = 0.0f;
    };

    // One {expression:digits} of an interpolated string. Offsets are inside Token::Text, which starts two bytes
    // after the token ($").
    struct Interpolation
    {
        size_t Open = 0;          // the brace
        size_t ExpressionEnd = 0; // the ':' or the closing brace
        size_t Close = 0;         // the closing brace, or the end of the text if it is missing
        bool Closed = false;
        bool HasFormat = false;
    };

    class Lexer
    {
      public:
        static std::vector<Interpolation> FindInterpolations(const std::string& rawText);
        static bool Tokenize(const std::string& source, std::vector<Token>& outTokens,
                             std::vector<Diagnostic>& outDiagnostics, bool includeComments = false);

        // The previous highlights include comments. Only pass a byte prefix verified against the old text.
        // Highlighting discards lexer errors; compilation still tokenizes the entire document for diagnostics.
        static void UpdateHighlightTokens(const std::string& source, std::vector<Token>& tokens, size_t unchangedBytes);

        static bool IsKeyword(const std::string& identifier);
        static bool IsTypeKeyword(const std::string& identifier);
    };
}
