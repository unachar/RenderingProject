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
        std::vector<int> indents{ 0 };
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

        while (pos < src.size())
        {
            size_t eol = src.find('\n', pos);
            if (eol == std::string::npos) eol = src.size();
            std::string L = src.substr(pos, eol - pos);
            pos = eol + 1;
            ++line;
            if (!L.empty() && L.back() == '\r') L.pop_back();

            size_t i = 0;
            int indent = 0;
            while (i < L.size() && (L[i] == ' ' || L[i] == '\t'))
            {
                if (L[i] == '\t') err(line, (int)i + 1, "タブは使えません。スペースでインデントしてください");
                ++indent;
                ++i;
            }
            if (i >= L.size() || L[i] == '#' || (L[i] == '/' && i + 1 < L.size() && L[i + 1] == '/'))
                continue; // 空行・コメント行

            if (paren == 0)
            {
                if (indent > indents.back())
                {
                    indents.push_back(indent);
                    push(Tok::Indent, line, 1, true);
                }
                else
                {
                    while (indent < indents.back())
                    {
                        indents.pop_back();
                        push(Tok::Dedent, line, 1, true);
                    }
                    if (indent != indents.back())
                        err(line, 1, "インデントが外側のどのレベルとも一致しません"); // 直近のレベルとして続行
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

                std::string two = (i + 1 < L.size()) ? L.substr(i, 2) : std::string();
                struct Op2 { const char* S; Tok T; };
                static const Op2 ops2[] = {
                    { "=>", Tok::Arrow }, { "+=", Tok::PlusAssign }, { "-=", Tok::MinusAssign },
                    { "*=", Tok::StarAssign }, { "/=", Tok::SlashAssign }, { "==", Tok::Eq },
                    { "!=", Tok::Neq }, { "<=", Tok::Le }, { ">=", Tok::Ge },
                    { "&&", Tok::AndAnd }, { "||", Tok::OrOr }, { "|>", Tok::Pipe },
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

            if (paren == 0) push(Tok::Newline, line, (int)L.size() + 1, false);
        }

        if (paren > 0) err(line, 1, "括弧が閉じられていません");
        if (!out.empty() && out.back().Type != Tok::Newline)
            push(Tok::Newline, line, 1, false);
        while (indents.size() > 1) { indents.pop_back(); push(Tok::Dedent, line + 1, 1, true); }
        push(Tok::End, line + 1, 1, true);
        return out;
    }

    // =============================================================== Parser

    namespace
    {
        struct ParseError { Diagnostic D; };

        const std::set<std::string>& BlockKeywords()
        {
            static const std::set<std::string> k = { "if", "for", "while" };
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

            // エラー位置から次の行(とそれに続くインデントブロック)まで読み飛ばす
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

            ExprPtr ParseExpr() { return ParsePipe(); }

            ExprPtr ParsePipe()
            {
                ExprPtr lhs = ParseBin(0);
                while (At(Tok::Pipe))
                {
                    const Token& t = Advance();
                    auto e = Make(ExprKind::Pipe, t);
                    e->Kids.push_back(std::move(lhs));
                    e->Kids.push_back(ParseBin(0));
                    lhs = std::move(e);
                }
                return lhs;
            }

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
                    if (At(Tok::Dot))
                    {
                        const Token& t = Advance();
                        auto m = Make(ExprKind::Member, t);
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
                if (!At(Tok::Indent)) return td; // 空の型
                Advance();
                while (!At(Tok::Dedent) && !At(Tok::End))
                {
                    try { td.Members.push_back(ParseMember()); }
                    catch (ParseError& e) { Diags.push_back(e.D); Sync(); }
                }
                if (At(Tok::Dedent)) Advance();
                return td;
            }

            Member ParseMember()
            {
                Member m;
                m.Line = Cur().Line;
                if (AtIdent("use"))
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
                if (!At(Tok::Indent)) Fail("インデントされたブロックが必要です");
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
                if (AtIdent("else")) Fail("対応する if のない else です");

                StmtPtr s = ParseSimple();
                EndLine();
                if (At(Tok::Indent))
                {
                    if (s->Kind == StmtKind::Spawn || s->Kind == StmtKind::Object) s->Props = ParseDeclBlock();
                    else Fail("予期しないインデントです");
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
            case ExprKind::Member: o << ExprStr(*e.Kids[0]) << '.' << e.Text; break;
            case ExprKind::Index: o << ExprStr(*e.Kids[0]) << '[' << ExprStr(*e.Kids[1]) << ']'; break;
            case ExprKind::Call:
                o << ExprStr(*e.Kids[0]) << '(';
                for (size_t i = 1; i < e.Kids.size(); ++i) o << (i > 1 ? ", " : "") << ExprStr(*e.Kids[i]);
                o << ')';
                break;
            case ExprKind::Unary: o << '(' << e.Text << ExprStr(*e.Kids[0]) << ')'; break;
            case ExprKind::Binary: o << '(' << ExprStr(*e.Kids[0]) << ' ' << e.Text << ' ' << ExprStr(*e.Kids[1]) << ')'; break;
            case ExprKind::Pipe: o << '(' << ExprStr(*e.Kids[0]) << " |> " << ExprStr(*e.Kids[1]) << ')'; break;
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
            case StmtKind::Expr: o << pad << "expr " << ExprStr(*s.A) << '\n'; break;
            case StmtKind::Command:
                o << pad << "cmd " << ExprStr(*s.A);
                for (auto& a : s.Args) o << ' ' << ExprStr(*a);
                o << '\n';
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
            }
        }

        void DumpStmts(std::ostringstream& o, const std::vector<StmtPtr>& v, int ind)
        {
            for (auto& s : v) DumpStmt(o, *s, ind);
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
        for (auto& t : m.Types)
        {
            o << t.Kind << ' ' << t.Name << '\n';
            for (auto& mem : t.Members)
            {
                switch (mem.Kind)
                {
                case MemberKind::Use:
                    o << "  use " << mem.Name;
                    for (auto& a : mem.Decl_.Args) o << ' ' << ExprStr(*a);
                    o << '\n';
                    for (auto& c : mem.Decl_.Children) DumpDecl(o, c, 4);
                    break;
                case MemberKind::Prop:
                    o << "  prop " << mem.Name;
                    if (mem.Default) o << " = " << ExprStr(*mem.Default);
                    o << '\n';
                    break;
                case MemberKind::Fn:
                case MemberKind::On:
                    o << (mem.Kind == MemberKind::Fn ? "  fn " : "  on ") << mem.Name;
                    for (auto& p : mem.Params) o << ' ' << p;
                    o << '\n';
                    DumpStmts(o, mem.Body, 4);
                    break;
                case MemberKind::Decl:
                    DumpDecl(o, mem.Decl_, 2);
                    break;
                }
            }
        }
        for (auto& d : m.Decls) DumpDecl(o, d, 0);
        return o.str();
    }

    // ============================================================= Validate

    namespace
    {
        struct Validator
        {
            std::vector<Diagnostic>& D;
            explicit Validator(std::vector<Diagnostic>& d) : D(d) {}

            void Err(int line, const std::string& m) { D.push_back({ line, 0, m }); }

            static const Expr* Root(const Expr* e)
            {
                while (e && (e->Kind == ExprKind::Member || e->Kind == ExprKind::Index)) e = e->Kids[0].get();
                return e;
            }

            void Walk(const std::vector<StmtPtr>& v, const std::string& event, std::set<std::string>& locals)
            {
                for (auto& sp : v)
                {
                    const Stmt& s = *sp;
                    switch (s.Kind)
                    {
                    case StmtKind::Spawn:
                    case StmtKind::Object:
                        if (event != "Create")
                            Err(s.Line, "spawn / object は on Create の中でだけ書けます");
                        break;
                    case StmtKind::Let: locals.insert(s.Name); break;
                    case StmtKind::For: locals.insert(s.Name); break;
                    case StmtKind::Assign:
                        if (event == "Draw")
                        {
                            const Expr* r = Root(s.A.get());
                            if (!r || r->Kind != ExprKind::Ident || !locals.count(r->Text))
                                Err(s.Line, "on Draw の中では状態を変更できません(ローカル変数への代入のみ可)");
                        }
                        break;
                    case StmtKind::Guard:
                    case StmtKind::GuardElse:
                        if (s.Action)
                        {
                            // 1文だけなので浅く検査
                            const Stmt& a = *s.Action;
                            if (a.Kind == StmtKind::Spawn || a.Kind == StmtKind::Object)
                            {
                                if (event != "Create") Err(a.Line, "spawn / object は on Create の中でだけ書けます");
                            }
                            else if (a.Kind == StmtKind::Assign && event == "Draw")
                            {
                                const Expr* r = Root(a.A.get());
                                if (!r || r->Kind != ExprKind::Ident || !locals.count(r->Text))
                                    Err(a.Line, "on Draw の中では状態を変更できません(ローカル変数への代入のみ可)");
                            }
                        }
                        break;
                    default: break;
                    }
                    Walk(s.Body, event, locals);
                    Walk(s.Else, event, locals);
                }
            }

            void Run(const Module& m)
            {
                static const std::set<std::string> events = { "Create", "Update", "Draw", "Destroy" };
                std::set<std::string> typeNames;
                for (auto& t : m.Types)
                {
                    if (!typeNames.insert(t.Name).second) Err(t.Line, "型 '" + t.Name + "' が重複しています");
                    std::set<std::string> props, fns, evs;
                    for (auto& mem : t.Members)
                    {
                        if (mem.Kind == MemberKind::Prop && !props.insert(mem.Name).second)
                            Err(mem.Line, "prop '" + mem.Name + "' が重複しています");
                        if (mem.Kind == MemberKind::Fn && !fns.insert(mem.Name).second)
                            Err(mem.Line, "fn '" + mem.Name + "' が重複しています");
                        if (mem.Kind == MemberKind::On)
                        {
                            if (!events.count(mem.Name))
                                Err(mem.Line, "未知のイベント '" + mem.Name + "' (Create / Update / Draw / Destroy)");
                            else if (!evs.insert(mem.Name).second)
                                Err(mem.Line, "on " + mem.Name + " が重複しています");
                        }
                        if (mem.Kind == MemberKind::On || mem.Kind == MemberKind::Fn)
                        {
                            std::set<std::string> locals(mem.Params.begin(), mem.Params.end());
                            Walk(mem.Body, mem.Kind == MemberKind::On ? mem.Name : std::string(), locals);
                        }
                    }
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
