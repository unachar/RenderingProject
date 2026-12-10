#pragma once

// UNA2: インデント式・宣言的・合成(use)中心の新構文。パーサのみ(既存の Una:: コンパイラとは独立)。

#include <memory>
#include <string>
#include <vector>

namespace Una2
{
    struct Diagnostic
    {
        int Line = 0;
        int Col = 0;
        std::string Message;
    };

    // ---------------------------------------------------------------- Lexer

    enum class Tok
    {
        End, Newline, Indent, Dedent,
        Ident, Number, String,
        LParen, RParen, LBracket, RBracket, Comma, Dot, Question,
        Arrow,                                           // =>
        Assign, PlusAssign, MinusAssign, StarAssign, SlashAssign,
        Eq, Neq, Lt, Le, Gt, Ge,
        Plus, Minus, Star, Slash, Percent,
        AndAnd, OrOr, Bang,
        Pipe,                                            // |>
    };

    struct Token
    {
        Tok Type = Tok::End;
        std::string Text;       // Ident / String(エスケープ解決済み)
        double Number = 0.0;    // Number
        std::string Unit;       // Number の単位 (例: "deg", "s")
        int Line = 0;
        int Col = 0;
        bool SpaceBefore = false;
    };

    std::vector<Token> Lex(const std::string& source, std::vector<Diagnostic>& diags);

    // ------------------------------------------------------------------ AST

    enum class ExprKind { Number, String, Bool, Ident, Member, Index, Call, Unary, Binary, Pipe, Vec, List, Test };

    struct Expr
    {
        ExprKind Kind = ExprKind::Ident;
        int Line = 0;
        int Col = 0;
        std::string Text;       // 名前 / 演算子 / 文字列値 / "true"|"false"
        double Number = 0.0;
        std::string Unit;
        std::vector<std::unique_ptr<Expr>> Kids;
        // Member: Kids[0]=対象 Text=メンバ名 / Index: Kids[0],Kids[1]
        // Call: Kids[0]=呼び先 Kids[1..]=引数 / Unary: Kids[0] / Binary,Pipe: Kids[0],Kids[1]
        // Vec,List: Kids=要素 / Test: Kids[0]  (`x?` 真偽テスト)
    };
    using ExprPtr = std::unique_ptr<Expr>;

    // 汎用宣言: `キーワード 値... [インデントされた子宣言]`  (例: `mesh body "enemy.obj"`)
    struct Decl
    {
        int Line = 0;
        std::string Keyword;
        std::vector<ExprPtr> Args;
        std::vector<Decl> Children;
    };

    enum class StmtKind { Expr, Command, Assign, Let, Return, Guard, GuardElse, If, For, While, Spawn, Object };

    struct Stmt;
    using StmtPtr = std::unique_ptr<Stmt>;

    struct Stmt
    {
        StmtKind Kind = StmtKind::Expr;
        int Line = 0;
        std::string Name;               // Let/For 変数名, Spawn の型名, Object 名
        std::string Alias;              // Spawn ... as <Alias>
        std::string Op;                 // Assign の演算子 (= += -= *= /=)
        ExprPtr A;                      // 式 / 条件 / 代入先 / 呼び先 / spawn の position
        ExprPtr B;                      // 代入値 / let 値 / return 値
        std::vector<ExprPtr> Args;      // Command の引数
        std::vector<StmtPtr> Body;      // If/For/While 本体
        std::vector<StmtPtr> Else;      // If の else
        StmtPtr Action;                 // Guard / GuardElse の動作
        std::vector<Decl> Props;        // Spawn/Object のプロパティブロック
    };

    enum class MemberKind { Use, Prop, Fn, On, Decl };

    struct Member
    {
        MemberKind Kind = MemberKind::Decl;
        int Line = 0;
        std::string Name;               // Use: 部品名 / Prop,Fn: 名前 / On: イベント名
        std::vector<std::string> Params;
        ExprPtr Default;                // Prop の初期値 (省略可)
        Decl Decl_;                     // Use(引数と子)・Decl
        std::vector<StmtPtr> Body;      // Fn / On
    };

    struct TypeDecl
    {
        std::string Kind;               // "class" | "scene"
        std::string Name;
        int Line = 0;
        std::vector<Member> Members;
    };

    struct Module
    {
        std::vector<TypeDecl> Types;
        std::vector<Decl> Decls;        // トップレベルの汎用宣言 (pipeline など)
    };

    // ---------------------------------------------------------------- API

    // 構文解析 (エラーがあっても可能な限り継続し、diags に集める)
    Module Parse(const std::string& source, std::vector<Diagnostic>& diags);

    // 意味検査: イベント名、フェーズ制限(Create のみ spawn/object、Draw は状態変更不可)、重複定義
    void Validate(const Module& module, std::vector<Diagnostic>& diags);

    // デバッグ用ダンプ
    std::string Dump(const Module& module);
}
