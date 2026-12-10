#include "una2.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <set>
#include <sstream>

namespace Una2
{
    // ================================================================ Lexer

    namespace
    {
        bool IsIdentStart(unsigned char c) { return std::isalpha(c) || c == '_' || c >= 0x80; }
        bool IsIdentChar(unsigned char c) { return std::isalnum(c) || c == '_' || c >= 0x80; }

    }

    std::vector<Token> Lex(const std::string& src, std::vector<Diagnostic>& diags)
    {
        std::vector<Token> out;
        std::vector<std::pair<int, int>> opened; // 開いているブロック { の位置 (行, 列)
        int paren = 0;
        int line = 0;
        size_t pos = 0;

        auto err = [&](int ln, int col, const std::string& m) { diags.push_back({ ln, col, m }); };
        auto push = [&](Tok t, int ln, int col, bool sp, std::string text = {}) -> Token&
        {
            Token tk;
            tk.Type = t; tk.Line = ln; tk.Col = col; tk.SpaceBefore = sp; tk.Text = std::move(text);
            out.push_back(std::move(tk));
            return out.back();
        };
        // 直前が行区切り(改行・ブロック開始・ブロック終了)か
        auto atBreak = [&]()
        {
            return out.empty() || out.back().Type == Tok::Newline ||
                   out.back().Type == Tok::Indent || out.back().Type == Tok::Dedent;
        };
        // 文の終わり。区切りの直後には入れない ({ / } の前後で空行を作らない)
        auto endLine = [&](int ln, int col)
        {
            if (!atBreak()) push(Tok::Newline, ln, col, false);
        };

        while (pos < src.size())
        {
            size_t eol = src.find('\n', pos);
            if (eol == std::string::npos) eol = src.size();
            std::string L = src.substr(pos, eol - pos);
            pos = eol + 1;
            ++line;
            if (!L.empty() && L.back() == '\r') L.pop_back();

            // インデントは見た目だけ (ブロックは { ... } で作る)
            size_t i = 0;

            // 行頭が . / ?. なら前の行の続き (メソッドチェーンの改行)
            {
                size_t f = L.find_first_not_of(" \t");
                if (f != std::string::npos && paren == 0 &&
                    (L[f] == '.' || (L[f] == '?' && f + 1 < L.size() && L[f + 1] == '.')))
                {
                    if (!out.empty() && out.back().Type == Tok::Newline) out.pop_back();
                    else err(line, (int)f + 1, "行頭の . の前につなぐ式がありません");
                }
            }

            bool sp = true;
            while (i < L.size())
            {
                char c = L[i];
                if (c == ' ' || c == '\t') { ++i; sp = true; continue; }
                if (c == '#' || (c == '/' && i + 1 < L.size() && L[i + 1] == '/')) break;
                int col = (int)i + 1;

                if (std::isdigit((unsigned char)c))
                {
                    size_t s = i;
                    while (i < L.size() && std::isdigit((unsigned char)L[i])) ++i;
                    if (i + 1 < L.size() && L[i] == '.' && std::isdigit((unsigned char)L[i + 1]))
                    {
                        ++i;
                        while (i < L.size() && std::isdigit((unsigned char)L[i])) ++i;
                    }
                    Token& t = push(Tok::Number, line, col, sp);
                    t.Number = std::strtod(L.substr(s, i - s).c_str(), nullptr);
                    size_t u = i;
                    while (i < L.size() && IsIdentChar((unsigned char)L[i])) ++i;
                    t.Unit = L.substr(u, i - u);
                    sp = false;
                    continue;
                }
                if (IsIdentStart((unsigned char)c))
                {
                    size_t s = i;
                    while (i < L.size() && IsIdentChar((unsigned char)L[i])) ++i;
                    push(Tok::Ident, line, col, sp, L.substr(s, i - s));
                    sp = false;
                    continue;
                }
                if (c == '"')
                {
                    std::string v;
                    ++i;
                    bool closed = false;
                    while (i < L.size())
                    {
                        if (L[i] == '"') { closed = true; ++i; break; }
                        if (L[i] == '\\' && i + 1 < L.size())
                        {
                            char e = L[i + 1];
                            v += (e == 'n') ? '\n' : (e == 't') ? '\t' : e;
                            i += 2;
                            continue;
                        }
                        v += L[i++];
                    }
                    if (!closed) err(line, col, "文字列が閉じられていません");
                    push(Tok::String, line, col, sp, v);
                    sp = false;
                    continue;
                }

                // ブロック: { で開始、} で終了 (C++ と同じ)
                if (c == '{' || c == '}')
                {
                    if (paren > 0)
                    {
                        err(line, col, "括弧 ( ) [ ] の中にブロック { } は書けません");
                    }
                    else if (c == '{')
                    {
                        endLine(line, col);             // ヘッダ行を閉じる
                        push(Tok::Indent, line, col, sp, "{");
                        opened.push_back({ line, col });
                    }
                    else if (opened.empty())
                    {
                        err(line, col, "対応する { のない } です");
                    }
                    else
                    {
                        endLine(line, col);             // 同じ行の直前の文を閉じる
                        push(Tok::Dedent, line, col, sp, "}");
                        opened.pop_back();
                    }
                    ++i;
                    sp = false;
                    continue;
                }

                std::string two = (i + 1 < L.size()) ? L.substr(i, 2) : std::string();
                if (two == "|>")
                {
                    err(line, col, "|> は使えません。. でつないでください (例: v.normalize)");
                    i += 2;
                    continue;
                }
                struct Op2 { const char* S; Tok T; };
                static const Op2 ops2[] = {
                    { "=>", Tok::Arrow }, { "+=", Tok::PlusAssign }, { "-=", Tok::MinusAssign },
                    { "*=", Tok::StarAssign }, { "/=", Tok::SlashAssign }, { "==", Tok::Eq },
                    { "!=", Tok::Neq }, { "<=", Tok::Le }, { ">=", Tok::Ge },
                    { "&&", Tok::AndAnd }, { "||", Tok::OrOr },
                    { "?.", Tok::QDot },
                };
                bool matched = false;
                for (const Op2& o : ops2)
                {
                    if (two == o.S) { push(o.T, line, col, sp, two); i += 2; matched = true; break; }
                }
                if (matched) { sp = false; continue; }

                Tok t1 = Tok::End;
                switch (c)
                {
                case '(': t1 = Tok::LParen; ++paren; break;
                case ')': t1 = Tok::RParen; if (paren > 0) --paren; break;
                case '[': t1 = Tok::LBracket; ++paren; break;
                case ']': t1 = Tok::RBracket; if (paren > 0) --paren; break;
                case ',': t1 = Tok::Comma; break;
                case '.': t1 = Tok::Dot; break;
                case '?': t1 = Tok::Question; break;
                case '=': t1 = Tok::Assign; break;
                case '<': t1 = Tok::Lt; break;
                case '>': t1 = Tok::Gt; break;
                case '+': t1 = Tok::Plus; break;
                case '-': t1 = Tok::Minus; break;
                case '*': t1 = Tok::Star; break;
                case '/': t1 = Tok::Slash; break;
                case '%': t1 = Tok::Percent; break;
                case '!': t1 = Tok::Bang; break;
                default: break;
                }
                if (t1 == Tok::End)
                {
                    err(line, col, std::string("使えない文字です: '") + c + "'");
                    ++i;
                    continue;
                }
                push(t1, line, col, sp, std::string(1, c));
                ++i;
                sp = false;
            }

            if (paren == 0) endLine(line, (int)L.size() + 1);
        }

        if (paren > 0) err(line, 1, "括弧が閉じられていません");
        endLine(line, 1);
        while (!opened.empty())
        {
            err(opened.back().first, opened.back().second, "{ に対応する } がありません");
            opened.pop_back();
            push(Tok::Dedent, line + 1, 1, true);
        }
        push(Tok::End, line + 1, 1, true);
        return out;
    }

    // =============================================================== Parser

    namespace
    {
        struct ParseError { Diagnostic D; };

        const std::set<std::string>& BlockKeywords()
        {
            static const std::set<std::string> k = { "if", "for", "while", "match" };
            return k;
        }

        const std::set<std::string>& TypeNames()
        {
            static const std::set<std::string> k = { "int", "float", "bool", "string", "vec2", "vec3", "vec4", "color", "entity" };
            return k;
        }

        class Parser
        {
        public:
            Parser(std::vector<Token> toks, std::vector<Diagnostic>& d) : T(std::move(toks)), Diags(d)
            {
                if (T.empty()) T.push_back(Token{});
            }

            Module ParseModule()
            {
                Module m;
                while (!At(Tok::End))
                {
                    if (At(Tok::Newline)) { Advance(); continue; }
                    if (At(Tok::Dedent)) { Advance(); continue; }
                    size_t before = P;
                    try
                    {
                        if (AtIdent("class") || AtIdent("scene")) m.Types.push_back(ParseType());
                        else if (AtIdent("enum")) m.Enums.push_back(ParseEnum());
                        else m.Decls.push_back(ParseDecl());
                    }
                    catch (ParseError& e)
                    {
                        Diags.push_back(e.D);
                        Sync();
                        if (P == before && !At(Tok::End)) Advance();
                    }
                }
                return m;
            }

        private:
            std::vector<Token> T;
            size_t P = 0;
            std::vector<Diagnostic>& Diags;

            // ---- token helpers
            const Token& Cur() const { return T[P]; }
            const Token& PeekAt(size_t n) const { return T[std::min(P + n, T.size() - 1)]; }
            bool At(Tok t) const { return Cur().Type == t; }
            bool AtIdent(const char* s) const { return At(Tok::Ident) && Cur().Text == s; }
            const Token& Advance() { const Token& t = T[P]; if (P + 1 < T.size()) ++P; return t; }

            [[noreturn]] void Fail(const std::string& msg) const { throw ParseError{ { Cur().Line, Cur().Col, msg } }; }

            void EndLine()
            {
                if (!At(Tok::Newline)) Fail("行末が必要です(引数が多すぎるか、式が途中かもしれません)");
                Advance();
            }

            std::string ExpectIdent(const char* what)
            {
                if (!At(Tok::Ident)) Fail(std::string(what) + "(識別子)が必要です");
                return Advance().Text;
            }

            // エラー位置から次の行(とそれに続く { ... } ブロック)まで読み飛ばす
            void Sync()
            {
                while (!At(Tok::End) && !At(Tok::Newline) && !At(Tok::Dedent) && !At(Tok::Indent)) Advance();
                if (At(Tok::Newline)) Advance();
                if (At(Tok::Indent))
                {
                    int depth = 0;
                    do
                    {
                        if (At(Tok::Indent)) ++depth;
                        else if (At(Tok::Dedent)) --depth;
                        Advance();
                    } while (depth > 0 && !At(Tok::End));
                }
            }

            // ---- expressions
            ExprPtr Make(ExprKind k, const Token& t)
            {
                auto e = std::make_unique<Expr>();
                e->Kind = k; e->Line = t.Line; e->Col = t.Col;
                return e;
            }

            ExprPtr ParseExpr() { return ParseBin(0); }

            static int BinLevel(Tok t)
            {
                switch (t)
                {
                case Tok::OrOr: return 0;
                case Tok::AndAnd: return 1;
                case Tok::Eq: case Tok::Neq: return 2;
                case Tok::Lt: case Tok::Le: case Tok::Gt: case Tok::Ge: return 3;
                case Tok::Plus: case Tok::Minus: return 4;
                case Tok::Star: case Tok::Slash: case Tok::Percent: return 5;
                default: return -1;
                }
            }

            ExprPtr ParseBin(int minLevel)
            {
                ExprPtr lhs = ParseUnary();
                for (;;)
                {
                    int lv = BinLevel(Cur().Type);
                    if (lv < minLevel || lv < 0) break;
                    const Token& t = Advance();
                    auto e = Make(ExprKind::Binary, t);
                    e->Text = t.Text;
                    e->Kids.push_back(std::move(lhs));
                    e->Kids.push_back(ParseBin(lv + 1));
                    lhs = std::move(e);
                }
                return lhs;
            }

            ExprPtr ParseUnary()
            {
                if (At(Tok::Minus) || At(Tok::Bang))
                {
                    const Token& t = Advance();
                    auto e = Make(ExprKind::Unary, t);
                    e->Text = t.Text;
                    e->Kids.push_back(ParseUnary());
                    return e;
                }
                return ParsePostfix();
            }

            ExprPtr ParsePostfix()
            {
                ExprPtr e = ParsePrimary();
                for (;;)
                {
                    if (At(Tok::Dot) || At(Tok::QDot))
                    {
                        const Token& t = Advance();
                        auto m = Make(ExprKind::Member, t);
                        m->Optional = (t.Type == Tok::QDot);
                        m->Text = ExpectIdent("メンバ名");
                        m->Kids.push_back(std::move(e));
                        e = std::move(m);
                    }
                    else if (At(Tok::LParen) && !Cur().SpaceBefore)
                    {
                        const Token& t = Advance();
                        auto c = Make(ExprKind::Call, t);
                        c->Kids.push_back(std::move(e));
                        if (!At(Tok::RParen))
                        {
                            do { c->Kids.push_back(ParseExpr()); } while (At(Tok::Comma) && (Advance(), true));
                        }
                        if (!At(Tok::RParen)) Fail("')' が必要です");
                        Advance();
                        e = std::move(c);
                    }
                    else if (At(Tok::LBracket) && !Cur().SpaceBefore)
                    {
                        const Token& t = Advance();
                        auto ix = Make(ExprKind::Index, t);
                        ix->Kids.push_back(std::move(e));
                        ix->Kids.push_back(ParseExpr());
                        if (!At(Tok::RBracket)) Fail("']' が必要です");
                        Advance();
                        e = std::move(ix);
                    }
                    else if (At(Tok::Question))
                    {
                        const Token& t = Advance();
                        auto q = Make(ExprKind::Test, t);
                        q->Kids.push_back(std::move(e));
                        return q;
                    }
                    else break;
                }
                return e;
            }

            ExprPtr ParsePrimary()
            {
                const Token& t = Cur();
                switch (t.Type)
                {
                case Tok::Number:
                {
                    auto e = Make(ExprKind::Number, t);
                    e->Number = t.Number; e->Unit = t.Unit;
                    Advance();
                    return e;
                }
                case Tok::String:
                {
                    auto e = Make(ExprKind::String, t);
                    e->Text = t.Text;
                    Advance();
                    return e;
                }
                case Tok::Ident:
                {
                    bool isBool = (t.Text == "true" || t.Text == "false");
                    auto e = Make(isBool ? ExprKind::Bool : ExprKind::Ident, t);
                    e->Text = t.Text;
                    Advance();
                    return e;
                }
                case Tok::LParen:
                {
                    Advance();
                    if (At(Tok::RParen)) Fail("空の () は書けません");
                    ExprPtr first = ParseExpr();
                    if (At(Tok::Comma))
                    {
                        auto v = Make(ExprKind::Vec, t);
                        v->Kids.push_back(std::move(first));
                        while (At(Tok::Comma)) { Advance(); v->Kids.push_back(ParseExpr()); }
                        if (!At(Tok::RParen)) Fail("')' が必要です");
                        Advance();
                        return v;
                    }
                    if (!At(Tok::RParen)) Fail("')' が必要です");
                    Advance();
                    return first;
                }
                case Tok::LBracket:
                {
                    Advance();
                    auto l = Make(ExprKind::List, t);
                    if (!At(Tok::RBracket))
                    {
                        do { l->Kids.push_back(ParseExpr()); } while (At(Tok::Comma) && (Advance(), true));
                    }
                    if (!At(Tok::RBracket)) Fail("']' が必要です");
                    Advance();
                    return l;
                }
                default:
                    Fail("式が必要です");
                }
            }

            // 宣言・コマンドの引数: 二項演算子なしの値(単項マイナスは可)
            ExprPtr ParseArg()
            {
                if (At(Tok::Minus) || At(Tok::Bang)) return ParseUnary();
                return ParsePostfix();
            }

            bool AtValueStart() const
            {
                switch (Cur().Type)
                {
                case Tok::Number: case Tok::String: case Tok::LParen: return true;
                case Tok::LBracket: return Cur().SpaceBefore;
                case Tok::Ident: return Cur().Text != "else";
                default: return false;
                }
            }

            // ---- declarations
            Decl ParseDecl()
            {
                Decl d;
                d.Line = Cur().Line;
                d.Keyword = ExpectIdent("宣言のキーワード");
                while (!At(Tok::Newline)) d.Args.push_back(ParseArg());
                EndLine();
                if (At(Tok::Indent)) d.Children = ParseDeclBlock();
                return d;
            }

            std::vector<Decl> ParseDeclBlock()
            {
                std::vector<Decl> v;
                Advance(); // Indent
                while (!At(Tok::Dedent) && !At(Tok::End))
                {
                    try { v.push_back(ParseDecl()); }
                    catch (ParseError& e) { Diags.push_back(e.D); Sync(); }
                }
                if (At(Tok::Dedent)) Advance();
                return v;
            }

            // ---- class / scene
            TypeDecl ParseType()
            {
                TypeDecl td;
                td.Line = Cur().Line;
                td.Kind = Advance().Text;
                td.Name = ExpectIdent("名前");
                EndLine();
                if (At(Tok::Indent)) td.Members = ParseMemberBlock(); // 無ければ空の型
                return td;
            }

            std::vector<Member> ParseMemberBlock()
            {
                std::vector<Member> v;
                Advance(); // Indent
                while (!At(Tok::Dedent) && !At(Tok::End))
                {
                    try { v.push_back(ParseMember()); }
                    catch (ParseError& e) { Diags.push_back(e.D); Sync(); }
                }
                if (At(Tok::Dedent)) Advance();
                return v;
            }

            // enum Mode Idle Run Jump  /  enum Mode { 値の行... }
            EnumDecl ParseEnum()
            {
                EnumDecl e;
                e.Line = Cur().Line;
                Advance();
                e.Name = ExpectIdent("列挙型の名前");
                while (!At(Tok::Newline)) e.Values.push_back(ExpectIdent("列挙値"));
                EndLine();
                if (At(Tok::Indent))
                {
                    Advance();
                    while (!At(Tok::Dedent) && !At(Tok::End))
                    {
                        try
                        {
                            while (!At(Tok::Newline)) e.Values.push_back(ExpectIdent("列挙値"));
                            EndLine();
                        }
                        catch (ParseError& err) { Diags.push_back(err.D); Sync(); }
                    }
                    if (At(Tok::Dedent)) Advance();
                }
                if (e.Values.empty()) Diags.push_back({ e.Line, 0, "列挙型 '" + e.Name + "' に値がありません" });
                return e;
            }

            // <open>(0, 10)
            Attribute ParseAttribute()
            {
                Attribute a;
                a.Line = Cur().Line;
                Advance(); // <
                a.Name = ExpectIdent("属性名");
                if (!At(Tok::Gt)) Fail("属性は '>' で閉じてください (例: <open>(0, 10))");
                Advance();
                if (At(Tok::LParen))
                {
                    Advance();
                    if (!At(Tok::RParen))
                    {
                        do { a.Args.push_back(ParseExpr()); } while (At(Tok::Comma) && (Advance(), true));
                    }
                    if (!At(Tok::RParen)) Fail("')' が必要です");
                    Advance();
                }
                return a;
            }

            Member ParseMember()
            {
                // 直前の行(または同じ行の先頭)の <属性> を次のメンバに付ける
                if (At(Tok::Lt))
                {
                    std::vector<Attribute> attrs;
                    while (At(Tok::Lt))
                    {
                        attrs.push_back(ParseAttribute());
                        if (At(Tok::Newline)) Advance();
                    }
                    if (At(Tok::Dedent) || At(Tok::End)) Fail("属性の後にメンバがありません");
                    Member m = ParseMember();
                    m.Attrs = std::move(attrs);
                    return m;
                }

                Member m;
                m.Line = Cur().Line;
                if (AtIdent("state"))
                {
                    Advance();
                    m.Kind = MemberKind::State;
                    m.Name = ExpectIdent("状態名");
                    EndLine();
                    if (!At(Tok::Indent)) Fail("state には { ... } で囲んだ on / fn が必要です");
                    m.Members = ParseMemberBlock();
                }
                else if (AtIdent("use"))
                {
                    Advance();
                    m.Kind = MemberKind::Use;
                    m.Name = ExpectIdent("部品名");
                    m.Decl_.Line = m.Line;
                    m.Decl_.Keyword = m.Name;
                    while (!At(Tok::Newline)) m.Decl_.Args.push_back(ParseArg());
                    EndLine();
                    if (At(Tok::Indent)) m.Decl_.Children = ParseDeclBlock();
                }
                else if (AtIdent("prop"))
                {
                    Advance();
                    m.Kind = MemberKind::Prop;
                    m.Name = ExpectIdent("プロパティ名");
                    if (At(Tok::Ident) && TypeNames().count(Cur().Text)) m.TypeName = Advance().Text;
                    if (!At(Tok::Newline)) m.Default = ParseExpr();
                    EndLine();
                }
                else if (AtIdent("fn") || AtIdent("on"))
                {
                    m.Kind = AtIdent("fn") ? MemberKind::Fn : MemberKind::On;
                    Advance();
                    m.Name = ExpectIdent(m.Kind == MemberKind::Fn ? "関数名" : "イベント名");
                    while (!At(Tok::Newline)) m.Params.push_back(ExpectIdent("引数名"));
                    EndLine();
                    m.Body = ParseStmtBlock();
                }
                else
                {
                    m.Kind = MemberKind::Decl;
                    m.Decl_ = ParseDecl();
                }
                return m;
            }

            // ---- statements
            StmtPtr MakeStmt(StmtKind k)
            {
                auto s = std::make_unique<Stmt>();
                s->Kind = k; s->Line = Cur().Line;
                return s;
            }

            std::vector<StmtPtr> ParseStmtBlock()
            {
                std::vector<StmtPtr> v;
                if (!At(Tok::Indent)) Fail("{ ... } のブロックが必要です");
                Advance();
                while (!At(Tok::Dedent) && !At(Tok::End))
                {
                    try { v.push_back(ParseStmt()); }
                    catch (ParseError& e) { Diags.push_back(e.D); Sync(); }
                }
                if (At(Tok::Dedent)) Advance();
                return v;
            }

            StmtPtr ParseStmt()
            {
                if (AtIdent("if")) return ParseIf();
                if (AtIdent("for")) return ParseFor();
                if (AtIdent("while")) return ParseWhile();
                if (AtIdent("match")) return ParseMatch();
                if (AtIdent("else")) Fail("対応する if のない else です");

                StmtPtr s = ParseSimple();
                EndLine();
                if (At(Tok::Indent))
                {
                    bool isMethod = (s->Kind == StmtKind::Expr || s->Kind == StmtKind::Command) &&
                                    (s->A->Kind == ExprKind::Member || s->A->Kind == ExprKind::Call);
                    if (s->Kind == StmtKind::Spawn || s->Kind == StmtKind::Object) s->Props = ParseDeclBlock();
                    else if (isMethod) s->Body = ParseStmtBlock(); // 例: enemies.each { it.flee }
                    else Fail("この文の後に { } ブロックは書けません");
                }
                return s;
            }

            StmtPtr ParseIf()
            {
                StmtPtr s = MakeStmt(StmtKind::If);
                Advance();
                s->A = ParseExpr();
                EndLine();
                s->Body = ParseStmtBlock();
                if (AtIdent("else"))
                {
                    Advance();
                    if (AtIdent("if")) s->Else.push_back(ParseIf());
                    else { EndLine(); s->Else = ParseStmtBlock(); }
                }
                return s;
            }

            StmtPtr ParseFor()
            {
                StmtPtr s = MakeStmt(StmtKind::For);
                Advance();
                s->Name = ExpectIdent("ループ変数");
                if (!AtIdent("in")) Fail("'in' が必要です");
                Advance();
                s->A = ParseExpr();
                EndLine();
                s->Body = ParseStmtBlock();
                return s;
            }

            StmtPtr ParseWhile()
            {
                StmtPtr s = MakeStmt(StmtKind::While);
                Advance();
                s->A = ParseExpr();
                EndLine();
                s->Body = ParseStmtBlock();
                return s;
            }

            // match 式
            //   Idle => go Chase          (1行)
            //   Run, Jump                 (複数パターン + ブロック)
            //     ...
            //   _ => return               (既定)
            StmtPtr ParseMatch()
            {
                StmtPtr s = MakeStmt(StmtKind::Match);
                Advance();
                s->A = ParseExpr();
                EndLine();
                if (!At(Tok::Indent)) Fail("match には { ... } で囲んだ分岐が必要です");
                Advance();
                while (!At(Tok::Dedent) && !At(Tok::End))
                {
                    try
                    {
                        StmtPtr arm = MakeStmt(StmtKind::Arm);
                        do { arm->Args.push_back(ParseUnary()); } while (At(Tok::Comma) && (Advance(), true));
                        if (At(Tok::Arrow))
                        {
                            Advance();
                            arm->Body.push_back(ParseAction());
                            EndLine();
                        }
                        else
                        {
                            EndLine();
                            arm->Body = ParseStmtBlock();
                        }
                        s->Body.push_back(std::move(arm));
                    }
                    catch (ParseError& e) { Diags.push_back(e.D); Sync(); }
                }
                if (At(Tok::Dedent)) Advance();
                return s;
            }

            static bool IsAssignTok(Tok t)
            {
                return t == Tok::Assign || t == Tok::PlusAssign || t == Tok::MinusAssign ||
                       t == Tok::StarAssign || t == Tok::SlashAssign;
            }

            static bool IsRef(const Expr& e)
            {
                return e.Kind == ExprKind::Ident || e.Kind == ExprKind::Member || e.Kind == ExprKind::Index;
            }

            // 改行を消費しない単文
            StmtPtr ParseSimple()
            {
                if (AtIdent("return"))
                {
                    StmtPtr s = MakeStmt(StmtKind::Return);
                    Advance();
                    if (!At(Tok::Newline)) s->B = ParseExpr();
                    return s;
                }
                if (AtIdent("let"))
                {
                    StmtPtr s = MakeStmt(StmtKind::Let);
                    Advance();
                    s->Name = ExpectIdent("変数名");
                    if (!At(Tok::Assign)) Fail("'=' が必要です");
                    Advance();
                    s->B = ParseExpr();
                    return s;
                }
                if (AtIdent("wait"))
                {
                    StmtPtr s = MakeStmt(StmtKind::Wait);
                    Advance();
                    if (AtIdent("until")) { Advance(); s->Name = "until"; }
                    s->A = ParseExpr();
                    return s;
                }
                if (AtIdent("go"))
                {
                    StmtPtr s = MakeStmt(StmtKind::Go);
                    Advance();
                    s->Name = ExpectIdent("遷移先の状態名");
                    return s;
                }
                if (AtIdent("spawn"))
                {
                    StmtPtr s = MakeStmt(StmtKind::Spawn);
                    Advance();
                    s->Name = ExpectIdent("型名");
                    for (;;)
                    {
                        if (AtIdent("as")) { Advance(); s->Alias = ExpectIdent("別名"); }
                        else if (AtIdent("position")) { Advance(); s->A = ParseExpr(); }
                        else break;
                    }
                    return s;
                }
                if (AtIdent("object"))
                {
                    StmtPtr s = MakeStmt(StmtKind::Object);
                    Advance();
                    s->Name = ExpectIdent("オブジェクト名");
                    return s;
                }

                int line = Cur().Line;
                ExprPtr e = ParseExpr();

                if (IsAssignTok(Cur().Type))
                {
                    if (!IsRef(*e)) Fail("代入先には変数・メンバ・添字しか書けません");
                    StmtPtr s = MakeStmt(StmtKind::Assign);
                    s->Line = line;
                    s->Op = Advance().Text;
                    s->A = std::move(e);
                    s->B = ParseExpr();
                    return s;
                }
                if (At(Tok::Arrow))
                {
                    StmtPtr s = MakeStmt(StmtKind::Guard);
                    s->Line = line;
                    Advance();
                    s->A = std::move(e);
                    s->Action = ParseAction();
                    return s;
                }
                if (AtIdent("else") && e->Kind == ExprKind::Test)
                {
                    StmtPtr s = MakeStmt(StmtKind::GuardElse);
                    s->Line = line;
                    Advance();
                    s->A = std::move(e);
                    s->Action = ParseAction();
                    return s;
                }
                if ((e->Kind == ExprKind::Ident || e->Kind == ExprKind::Member) && AtValueStart())
                {
                    StmtPtr s = MakeStmt(StmtKind::Command);
                    s->Line = line;
                    s->A = std::move(e);
                    while (!At(Tok::Newline)) s->Args.push_back(ParseArg());
                    return s;
                }
                StmtPtr s = MakeStmt(StmtKind::Expr);
                s->Line = line;
                s->A = std::move(e);
                return s;
            }

            StmtPtr ParseAction()
            {
                if (At(Tok::Ident) && BlockKeywords().count(Cur().Text))
                    Fail("1行ガードの動作に if/for/while は書けません。ブロックを使ってください");
                return ParseSimple();
            }
        };

        // ============================================================ Dump

        std::string ExprStr(const Expr& e)
        {
            std::ostringstream o;
            switch (e.Kind)
            {
            case ExprKind::Number: o << e.Number << e.Unit; break;
            case ExprKind::String: o << '"' << e.Text << '"'; break;
            case ExprKind::Bool: case ExprKind::Ident: o << e.Text; break;
            case ExprKind::Member: o << ExprStr(*e.Kids[0]) << (e.Optional ? "?." : ".") << e.Text; break;
            case ExprKind::Index: o << ExprStr(*e.Kids[0]) << '[' << ExprStr(*e.Kids[1]) << ']'; break;
            case ExprKind::Call:
                o << ExprStr(*e.Kids[0]) << '(';
                for (size_t i = 1; i < e.Kids.size(); ++i) o << (i > 1 ? ", " : "") << ExprStr(*e.Kids[i]);
                o << ')';
                break;
            case ExprKind::Unary: o << '(' << e.Text << ExprStr(*e.Kids[0]) << ')'; break;
            case ExprKind::Binary: o << '(' << ExprStr(*e.Kids[0]) << ' ' << e.Text << ' ' << ExprStr(*e.Kids[1]) << ')'; break;
            case ExprKind::Vec:
                o << "vec(";
                for (size_t i = 0; i < e.Kids.size(); ++i) o << (i ? ", " : "") << ExprStr(*e.Kids[i]);
                o << ')';
                break;
            case ExprKind::List:
                o << '[';
                for (size_t i = 0; i < e.Kids.size(); ++i) o << (i ? ", " : "") << ExprStr(*e.Kids[i]);
                o << ']';
                break;
            case ExprKind::Test: o << ExprStr(*e.Kids[0]) << '?'; break;
            }
            return o.str();
        }

        void DumpDecl(std::ostringstream& o, const Decl& d, int ind)
        {
            o << std::string(ind, ' ') << "decl " << d.Keyword;
            for (auto& a : d.Args) o << ' ' << ExprStr(*a);
            o << '\n';
            for (auto& c : d.Children) DumpDecl(o, c, ind + 2);
        }

        void DumpStmts(std::ostringstream& o, const std::vector<StmtPtr>& v, int ind);

        void DumpStmt(std::ostringstream& o, const Stmt& s, int ind)
        {
            std::string pad(ind, ' ');
            switch (s.Kind)
            {
            case StmtKind::Expr:
                o << pad << "expr " << ExprStr(*s.A) << (s.Body.empty() ? "" : " { it =>") << '\n';
                DumpStmts(o, s.Body, ind + 2);
                break;
            case StmtKind::Command:
                o << pad << "cmd " << ExprStr(*s.A);
                for (auto& a : s.Args) o << ' ' << ExprStr(*a);
                o << (s.Body.empty() ? "" : " { it =>") << '\n';
                DumpStmts(o, s.Body, ind + 2);
                break;
            case StmtKind::Assign: o << pad << "assign " << ExprStr(*s.A) << ' ' << s.Op << ' ' << ExprStr(*s.B) << '\n'; break;
            case StmtKind::Let: o << pad << "let " << s.Name << " = " << ExprStr(*s.B) << '\n'; break;
            case StmtKind::Return: o << pad << "return" << (s.B ? " " + ExprStr(*s.B) : "") << '\n'; break;
            case StmtKind::Guard:
                o << pad << "guard " << ExprStr(*s.A) << " =>\n";
                DumpStmt(o, *s.Action, ind + 2);
                break;
            case StmtKind::GuardElse:
                o << pad << "guard-else " << ExprStr(*s.A) << '\n';
                DumpStmt(o, *s.Action, ind + 2);
                break;
            case StmtKind::If:
                o << pad << "if " << ExprStr(*s.A) << '\n';
                DumpStmts(o, s.Body, ind + 2);
                if (!s.Else.empty()) { o << pad << "else\n"; DumpStmts(o, s.Else, ind + 2); }
                break;
            case StmtKind::For:
                o << pad << "for " << s.Name << " in " << ExprStr(*s.A) << '\n';
                DumpStmts(o, s.Body, ind + 2);
                break;
            case StmtKind::While:
                o << pad << "while " << ExprStr(*s.A) << '\n';
                DumpStmts(o, s.Body, ind + 2);
                break;
            case StmtKind::Spawn:
                o << pad << "spawn " << s.Name;
                if (!s.Alias.empty()) o << " as " << s.Alias;
                if (s.A) o << " position " << ExprStr(*s.A);
                o << '\n';
                for (auto& d : s.Props) DumpDecl(o, d, ind + 2);
                break;
            case StmtKind::Object:
                o << pad << "object " << s.Name << '\n';
                for (auto& d : s.Props) DumpDecl(o, d, ind + 2);
                break;
            case StmtKind::Wait:
                o << pad << "wait " << (s.Name == "until" ? "until " : "") << ExprStr(*s.A) << '\n';
                break;
            case StmtKind::Go: o << pad << "go " << s.Name << '\n'; break;
            case StmtKind::Match:
                o << pad << "match " << ExprStr(*s.A) << '\n';
                DumpStmts(o, s.Body, ind + 2);
                break;
            case StmtKind::Arm:
                o << pad << "arm";
                for (size_t i = 0; i < s.Args.size(); ++i) o << (i ? ", " : " ") << ExprStr(*s.Args[i]);
                o << '\n';
                DumpStmts(o, s.Body, ind + 2);
                break;
            }
        }

        void DumpStmts(std::ostringstream& o, const std::vector<StmtPtr>& v, int ind)
        {
            for (auto& s : v) DumpStmt(o, *s, ind);
        }

        void DumpMember(std::ostringstream& o, const Member& mem, int ind)
        {
            std::string pad(ind, ' ');
            for (auto& a : mem.Attrs)
            {
                o << pad << '<' << a.Name << '>';
                if (!a.Args.empty())
                {
                    o << '(';
                    for (size_t i = 0; i < a.Args.size(); ++i) o << (i ? ", " : "") << ExprStr(*a.Args[i]);
                    o << ')';
                }
                o << '\n';
            }
            switch (mem.Kind)
            {
            case MemberKind::Use:
                o << pad << "use " << mem.Name;
                for (auto& a : mem.Decl_.Args) o << ' ' << ExprStr(*a);
                o << '\n';
                for (auto& c : mem.Decl_.Children) DumpDecl(o, c, ind + 2);
                break;
            case MemberKind::Prop:
                o << pad << "prop " << mem.Name;
                if (!mem.TypeName.empty()) o << " : " << mem.TypeName;
                if (mem.Default) o << " = " << ExprStr(*mem.Default);
                o << '\n';
                break;
            case MemberKind::Fn:
            case MemberKind::On:
                o << pad << (mem.Kind == MemberKind::Fn ? "fn " : "on ") << mem.Name;
                for (auto& p : mem.Params) o << ' ' << p;
                o << '\n';
                DumpStmts(o, mem.Body, ind + 2);
                break;
            case MemberKind::Decl:
                DumpDecl(o, mem.Decl_, ind);
                break;
            case MemberKind::State:
                o << pad << "state " << mem.Name << '\n';
                for (auto& m : mem.Members) DumpMember(o, m, ind + 2);
                break;
            }
        }
    }

    Module Parse(const std::string& source, std::vector<Diagnostic>& diags)
    {
        std::vector<Token> toks = Lex(source, diags);
        Parser p(std::move(toks), diags);
        return p.ParseModule();
    }

    std::string Dump(const Module& m)
    {
        std::ostringstream o;
        for (auto& e : m.Enums)
        {
            o << "enum " << e.Name;
            for (auto& v : e.Values) o << ' ' << v;
            o << '\n';
        }
        for (auto& t : m.Types)
        {
            o << t.Kind << ' ' << t.Name << '\n';
            for (auto& mem : t.Members) DumpMember(o, mem, 2);
        }
        for (auto& d : m.Decls) DumpDecl(o, d, 0);
        return o.str();
    }

    // ============================================================= Validate

    namespace
    {
        const std::set<std::string>& BuiltinEvents()
        {
            static const std::set<std::string> k = { "Create", "Update", "Draw", "Destroy", "Hit", "Click", "Key" };
            return k;
        }

        std::string Lower(std::string s)
        {
            for (char& c : s) c = (char)std::tolower((unsigned char)c);
            return s;
        }

        // 数値リテラル(単項マイナス可)なら値を返す
        bool NumberValue(const Expr* e, double& out)
        {
            if (!e) return false;
            if (e->Kind == ExprKind::Number) { out = e->Number; return true; }
            if (e->Kind == ExprKind::Unary && e->Text == "-" && NumberValue(e->Kids[0].get(), out)) { out = -out; return true; }
            return false;
        }

        struct Validator
        {
            std::vector<Diagnostic>& D;
            explicit Validator(std::vector<Diagnostic>& d) : D(d) {}

            struct Ctx
            {
                std::string Event;              // on のイベント名 (fn なら空)
                std::set<std::string> Locals;
                const std::set<std::string>* States = nullptr;
                bool ItAllowed = false;         // 末尾ブロック { } の中
            };

            // it はメソッド引数 (.where(it.hp < 10)) か末尾ブロックの中でだけ使える
            void CheckIt(const Expr* e, bool allowed)
            {
                if (!e) return;
                if (e->Kind == ExprKind::Ident && e->Text == "it" && !allowed)
                {
                    D.push_back({ e->Line, e->Col, "it はメソッドの引数か、メソッド呼び出しの後の { } の中でだけ使えます" });
                    return;
                }
                if (e->Kind == ExprKind::Call)
                {
                    CheckIt(e->Kids[0].get(), allowed);
                    for (size_t i = 1; i < e->Kids.size(); ++i) CheckIt(e->Kids[i].get(), true);
                    return;
                }
                for (auto& k : e->Kids) CheckIt(k.get(), allowed);
            }

            static const Expr* MethodCall(const Expr* e, const char* name)
            {
                if (e && e->Kind == ExprKind::Call && e->Kids[0]->Kind == ExprKind::Member && e->Kids[0]->Text == name)
                    return e;
                return nullptr;
            }

            // x.send(Msg, args...) / x.tween(目標, 時間).ease(out)
            void CheckMethods(const Expr* e, const std::string& ev)
            {
                if (!e) return;
                if (const Expr* c = MethodCall(e, "send"))
                {
                    if (ev == "Draw") D.push_back({ c->Line, c->Col, "on Draw の中では .tween / .send / go は使えません" });
                    const Expr* msg = c->Kids.size() >= 2 ? c->Kids[1].get() : nullptr;
                    if (!msg || msg->Kind != ExprKind::Ident || !std::isupper((unsigned char)msg->Text[0]))
                        D.push_back({ c->Line, c->Col, ".send の最初の引数は大文字で始まるメッセージ名です (例: other.send(Damage, 5))" });
                }
                if (const Expr* c = MethodCall(e, "tween"))
                {
                    if (ev == "Draw") D.push_back({ c->Line, c->Col, "on Draw の中では .tween / .send / go は使えません" });
                    if (c->Kids.size() != 3)
                        D.push_back({ c->Line, c->Col, ".tween は (目標値, 時間) の2つの引数を取ります (例: position.tween((0, 5, 0), 1s))" });
                }
                if (const Expr* c = MethodCall(e, "ease"))
                {
                    static const std::set<std::string> eases = { "in", "out", "inout", "linear" };
                    const Expr* recv = c->Kids[0]->Kids[0].get();
                    if (!MethodCall(recv, "tween"))
                        D.push_back({ c->Line, c->Col, ".ease は .tween(...) の直後にだけ書けます" });
                    if (c->Kids.size() != 2 || c->Kids[1]->Kind != ExprKind::Ident || !eases.count(c->Kids[1]->Text))
                        D.push_back({ c->Line, c->Col, ".ease は in / out / inout / linear のどれかです" });
                }
                for (auto& k : e->Kids) CheckMethods(k.get(), ev);
            }

            void CheckReservedName(int line, const std::string& name)
            {
                if (name == "it") Err(line, "it は予約語なので名前に使えません");
            }

            void Err(int line, const std::string& m) { D.push_back({ line, 0, m }); }

            static const Expr* Root(const Expr* e)
            {
                while (e && (e->Kind == ExprKind::Member || e->Kind == ExprKind::Index)) e = e->Kids[0].get();
                return e;
            }

            void Check(const Stmt& s, Ctx& c)
            {
                const std::string& ev = c.Event;
                CheckIt(s.A.get(), c.ItAllowed);
                CheckIt(s.B.get(), c.ItAllowed);
                for (auto& a : s.Args) CheckIt(a.get(), c.ItAllowed);
                CheckMethods(s.A.get(), ev);
                CheckMethods(s.B.get(), ev);
                for (auto& a : s.Args) CheckMethods(a.get(), ev);
                if (s.Kind == StmtKind::Command && s.A->Kind == ExprKind::Ident &&
                    (s.A->Text == "send" || s.A->Text == "tween"))
                {
                    Err(s.Line, s.A->Text == "send"
                        ? "send は . の形で書いてください (例: other.send(Damage, 5))"
                        : "tween は . の形で書いてください (例: position.tween((0, 5, 0), 1s).ease(out))");
                }                if ((s.Kind == StmtKind::Expr || s.Kind == StmtKind::Command) && !s.Body.empty())
                {
                    bool saved = c.ItAllowed;
                    c.ItAllowed = true;
                    for (auto& b : s.Body) Check(*b, c);
                    c.ItAllowed = saved;
                    return;
                }
                switch (s.Kind)
                {
                case StmtKind::Spawn:
                case StmtKind::Object:
                    if (ev != "Create") Err(s.Line, "spawn / object は on Create の中でだけ書けます");
                    break;
                case StmtKind::Let:
                case StmtKind::For:
                    CheckReservedName(s.Line, s.Name);
                    c.Locals.insert(s.Name);
                    break;
                case StmtKind::Assign:
                    if (ev == "Draw")
                    {
                        const Expr* r = Root(s.A.get());
                        if (!r || r->Kind != ExprKind::Ident || !c.Locals.count(r->Text))
                            Err(s.Line, "on Draw の中では状態を変更できません(ローカル変数への代入のみ可)");
                    }
                    break;
                case StmtKind::Wait:
                    if (ev == "Draw" || ev == "Destroy") Err(s.Line, "wait は on Draw / on Destroy では使えません");
                    break;
                case StmtKind::Go:
                    if (ev == "Draw") Err(s.Line, "on Draw の中では .tween / .send / go は使えません");
                    if (!c.States || c.States->empty()) Err(s.Line, "go は state を持つ class の中でだけ使えます");
                    else if (!c.States->count(s.Name)) Err(s.Line, "状態 '" + s.Name + "' はありません");
                    break;
                case StmtKind::Match:
                    for (size_t i = 0; i < s.Body.size(); ++i)
                    {
                        const Stmt& arm = *s.Body[i];
                        for (auto& p : arm.Args)
                        {
                            if (p->Kind == ExprKind::Ident && p->Text == "_" && (i + 1 != s.Body.size() || arm.Args.size() != 1))
                                Err(arm.Line, "_ は最後の分岐に単独で書いてください");
                        }
                    }
                    break;
                case StmtKind::Guard:
                case StmtKind::GuardElse:
                    if (s.Action) Check(*s.Action, c);
                    break;
                default: break;
                }
                for (auto& b : s.Body) Check(*b, c);
                for (auto& e : s.Else) Check(*e, c);
            }

            void CheckEvent(const Member& m)
            {
                if (BuiltinEvents().count(m.Name)) return;
                for (auto& b : BuiltinEvents())
                {
                    if (Lower(b) == Lower(m.Name))
                    {
                        Err(m.Line, "イベント '" + m.Name + "' は '" + b + "' のことですか");
                        return;
                    }
                }
                if (!std::isupper((unsigned char)m.Name[0]))
                    Err(m.Line, "メッセージイベント名 '" + m.Name + "' は大文字で始めてください");
            }

            void CheckProp(const Member& m)
            {
                const Expr* def = m.Default.get();
                double v = 0;
                bool defNum = NumberValue(def, v);

                if (!m.TypeName.empty() && def)
                {
                    const std::string& t = m.TypeName;
                    bool bad = false;
                    if (t == "int") bad = (def->Kind != ExprKind::Ident && !defNum) || (defNum && v != (double)(long long)v);
                    else if (t == "float") bad = def->Kind != ExprKind::Ident && !defNum;
                    else if (t == "bool") bad = def->Kind != ExprKind::Ident && def->Kind != ExprKind::Bool;
                    else if (t == "string") bad = def->Kind != ExprKind::Ident && def->Kind != ExprKind::String;
                    else if (t == "vec2" || t == "vec3" || t == "vec4")
                        bad = def->Kind != ExprKind::Ident && !(def->Kind == ExprKind::Vec && def->Kids.size() == (size_t)(t[3] - '0'));
                    else if (t == "color")
                        bad = def->Kind != ExprKind::Ident && def->Kind != ExprKind::String &&
                              !(def->Kind == ExprKind::Vec && (def->Kids.size() == 3 || def->Kids.size() == 4));
                    if (bad) Err(m.Line, "prop '" + m.Name + "' の初期値が型 " + t + " と合いません");
                }

                for (auto& a : m.Attrs)
                {
                    if (a.Name != "open")
                    {
                        Err(a.Line, "未知の属性 <" + a.Name + "> (使えるのは <open>)");
                        continue;
                    }
                    if (a.Args.empty()) continue; // 範囲なし: 通常の入力欄
                    double lo = 0, hi = 0;
                    if (a.Args.size() != 2 || !NumberValue(a.Args[0].get(), lo) || !NumberValue(a.Args[1].get(), hi))
                    {
                        Err(a.Line, "<open> の範囲は数値2つで書いてください (例: <open>(0, 10))");
                        continue;
                    }
                    if (lo >= hi) Err(a.Line, "<open> の範囲は 最小 < 最大 にしてください");
                    if (!m.TypeName.empty() && m.TypeName != "int" && m.TypeName != "float")
                        Err(a.Line, "スライダー <open>(min, max) は int / float の prop にだけ付けられます");
                    else if (def && !defNum && def->Kind != ExprKind::Ident)
                        Err(a.Line, "スライダー <open>(min, max) は数値の prop にだけ付けられます");
                    else if (defNum && lo < hi && (v < lo || v > hi))
                        Err(m.Line, "prop '" + m.Name + "' の初期値が <open> の範囲外です");
                }
            }

            void CheckMembers(const std::vector<Member>& members, const std::set<std::string>& states, bool inState)
            {
                std::set<std::string> props, fns, evs, stateSeen;
                for (auto& mem : members)
                {
                    if (inState && mem.Kind != MemberKind::On && mem.Kind != MemberKind::Fn)
                        Err(mem.Line, "state の中には on と fn だけ書けます");
                    if (mem.Kind != MemberKind::Prop)
                        for (auto& a : mem.Attrs) Err(a.Line, "属性 <" + a.Name + "> は prop にだけ付けられます");

                    switch (mem.Kind)
                    {
                    case MemberKind::Prop:
                        CheckReservedName(mem.Line, mem.Name);
                        if (!props.insert(mem.Name).second) Err(mem.Line, "prop '" + mem.Name + "' が重複しています");
                        CheckProp(mem);
                        break;
                    case MemberKind::Fn:
                        if (!fns.insert(mem.Name).second) Err(mem.Line, "fn '" + mem.Name + "' が重複しています");
                        break;
                    case MemberKind::On:
                        CheckEvent(mem);
                        if (!evs.insert(mem.Name).second) Err(mem.Line, "on " + mem.Name + " が重複しています");
                        break;
                    case MemberKind::State:
                        if (!stateSeen.insert(mem.Name).second) Err(mem.Line, "state '" + mem.Name + "' が重複しています");
                        CheckMembers(mem.Members, states, true);
                        break;
                    default: break;
                    }

                    if (mem.Kind == MemberKind::On || mem.Kind == MemberKind::Fn)
                    {
                        for (auto& p : mem.Params) CheckReservedName(mem.Line, p);
                        Ctx c;
                        c.Event = mem.Kind == MemberKind::On ? mem.Name : std::string();
                        c.Locals.insert(mem.Params.begin(), mem.Params.end());
                        c.States = &states;
                        for (auto& s : mem.Body) Check(*s, c);
                    }
                }
            }

            void Run(const Module& m)
            {
                std::set<std::string> typeNames;
                for (auto& e : m.Enums)
                {
                    if (!typeNames.insert(e.Name).second) Err(e.Line, "型 '" + e.Name + "' が重複しています");
                    std::set<std::string> vals;
                    for (auto& v : e.Values)
                        if (!vals.insert(v).second) Err(e.Line, "列挙値 '" + v + "' が重複しています");
                }
                for (auto& t : m.Types)
                {
                    if (!typeNames.insert(t.Name).second) Err(t.Line, "型 '" + t.Name + "' が重複しています");
                    std::set<std::string> states;
                    for (auto& mem : t.Members)
                        if (mem.Kind == MemberKind::State) states.insert(mem.Name);
                    CheckMembers(t.Members, states, false);
                }
            }
        };
    }

    void Validate(const Module& module, std::vector<Diagnostic>& diags)
    {
        Validator v(diags);
        v.Run(module);
    }
}
