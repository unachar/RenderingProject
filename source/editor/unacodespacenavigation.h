#pragma once

#include "scripting/unalexer.h"

namespace Una::CodeSpace
{
    struct DefinitionSpan
    {
        size_t StartOffset = 0;
        size_t Length = 0;
    };

    // On-demand F12 analysis. Use lexer byte offsets, not display columns or decoded string lengths.
    // Missing closing delimiters extend to EOF so an incomplete function remains navigable.
    inline bool FindDefinition(const std::string& source, size_t cursorByteOffset, DefinitionSpan& out)
    {
        out = {};
        if (cursorByteOffset > source.size())
            return false;

        std::vector<Token> tokens;
        std::vector<Diagnostic> ignored;
        Lexer::Tokenize(source, tokens, ignored, false);
        const size_t eof = tokens.size() - 1; // Lexer always appends EndOfFile, even on errors.
        size_t use = 0;
        while (use < eof && tokens[use].StartOffset + tokens[use].Length < cursorByteOffset)
            ++use;
        // At a boundary such as "(name", prefer the identifier. Also accept "name|" at its end.
        if (use < eof && tokens[use].Kind != TokenKind::Identifier &&
            tokens[use].StartOffset + tokens[use].Length == cursorByteOffset)
            ++use;
        if (use == eof || tokens[use].StartOffset > cursorByteOffset || tokens[use].Kind != TokenKind::Identifier)
            return false;
        const auto& name = tokens[use].Text;
        const auto previous = use ? tokens[use - 1].Kind : TokenKind::EndOfFile;
        if (previous == TokenKind::Dot || previous == TokenKind::ColonColon || previous == TokenKind::At ||
            tokens[use + 1].Kind == TokenKind::ColonColon || Lexer::IsKeyword(name) || Lexer::IsTypeKeyword(name))
            return false;

        // Index nested blocks, parameter lists and switch clauses without compiling or emitting bytecode.
        struct Scope
        {
            size_t Parent;
            size_t End;
            bool Global;
        };
        std::vector<Scope> scopes(tokens.size(), {eof, eof, false});
        scopes[eof].Global = true;
        size_t parent = eof;
        bool wrapper = false;
        const auto isCase = [&](size_t i) {
            return tokens[i].Kind == TokenKind::Identifier && (tokens[i].Text == "case" || tokens[i].Text == "default");
        };
        auto close = [&](size_t end) {
            scopes[parent].End = end;
            parent = scopes[parent].Parent;
        };
        for (size_t i = 0; i < eof; ++i)
        {
            const auto& t = tokens[i];
            if ((isCase(i) || t.Kind == TokenKind::RBrace) && isCase(parent))
                close(i);
            scopes[i].Parent = parent;
            if (scopes[parent].Global && t.Kind == TokenKind::Identifier && (t.Text == "class" || t.Text == "struct"))
                wrapper = true;
            if (t.Kind == TokenKind::LBrace || t.Kind == TokenKind::LParen || isCase(i))
            {
                // UNA class/struct wrappers are optional; members have script-wide visibility.
                scopes[i].Global = wrapper && t.Kind == TokenKind::LBrace;
                wrapper = false;
                parent = i;
            }
            else if ((t.Kind == TokenKind::RBrace && tokens[parent].Kind == TokenKind::LBrace) ||
                     (t.Kind == TokenKind::RParen && tokens[parent].Kind == TokenKind::LParen))
                close(i);
        }

        // A for/if binding includes its whole statement, even unbraced bodies and dangling else clauses.
        const auto afterStatement = [&](size_t i) {
            size_t pendingIfs = 0;
            while (i < eof)
            {
                const auto& t = tokens[i];
                if (t.Kind == TokenKind::RBrace)
                    return i;
                if (t.Kind == TokenKind::Identifier && t.Text == "if")
                    ++pendingIfs;
                if (t.Kind == TokenKind::LParen || t.Kind == TokenKind::LBrace)
                    i = scopes[i].End;
                ++i;
                if (t.Kind == TokenKind::LBrace || t.Kind == TokenKind::Semicolon)
                {
                    if (!pendingIfs || i >= eof || tokens[i].Kind != TokenKind::Identifier || tokens[i].Text != "else")
                        break;
                    --pendingIfs;
                    ++i;
                }
            }
            return i;
        };

        const bool call = tokens[use + 1].Kind == TokenKind::LParen;
        const Token* global = nullptr;
        for (size_t i = eof; i-- > 1;)
        {
            if (tokens[i].Kind != TokenKind::Identifier || tokens[i].Text != name ||
                tokens[i - 1].Kind != TokenKind::Identifier)
                continue;
            const auto& type = tokens[i - 1].Text;
            const size_t scope = scopes[i].Parent;
            const bool function = tokens[i + 1].Kind == TokenKind::LParen;
            if (function != call || (function && (!scopes[scope].Global || type == "auto")) ||
                (!function && (type == "void" || type == "coroutine")))
                continue;
            if (type != "auto" && type != "coroutine" && !Lexer::IsTypeKeyword(type))
                continue;
            if (scopes[scope].Global)
            {
                global = &tokens[i]; // Functions and globals are registered before compiling bodies.
                continue;
            }
            if (i > use)
                continue;
            size_t end = scopes[scope].End;
            if (tokens[scope].Kind == TokenKind::LParen && scope > 0)
            {
                const auto& header = tokens[scope - 1].Text;
                if (header == "if" || header == "for")
                    end = afterStatement(scope - 1);
                else if (end < eof && tokens[end + 1].Kind == TokenKind::LBrace)
                    end = scopes[end + 1].End;
            }
            if (use >= end)
                continue;
            if (i < use && tokens[i + 1].Kind == TokenKind::Equal)
            {
                // The emitter evaluates the RHS before declaring the new local: int x = x + 1.
                size_t j = i + 2;
                while (j < use && tokens[j].Kind != TokenKind::Semicolon && tokens[j].Kind != TokenKind::RParen)
                    j = tokens[j].Kind == TokenKind::LParen ? scopes[j].End + 1 : j + 1;
                if (j >= use)
                    continue;
            }
            out = {tokens[i].StartOffset, tokens[i].Length};
            return true;
        }
        if (!global)
            return false;
        out = {global->StartOffset, global->Length};
        return true;
    }
}
