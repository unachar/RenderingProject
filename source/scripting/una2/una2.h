#pragma once

// UNA2: { ... } でブロックを作る、宣言的・合成(use)中心の新構文。パーサのみ(既存の Una:: コンパイラとは独立)。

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
        End, Newline, Indent, Dedent,                                  // Indent=ブロック開始 {, Dedent=ブロック終了 }
        Ident, Number, String,
        LParen, RParen, LBracket, RBracket, Comma, Dot, Question,
        Arrow,                                           // =>
        Assign, PlusAssign, MinusAssign, StarAssign, SlashAssign,
        Eq, Neq, Lt, Le, Gt, Ge,
        Plus, Minus, Star, Slash, Percent,
        AndAnd, OrOr, Bang,
        QDot,                                            // ?.
        DotDot,                                          // ..  (範囲)
        Colon,                                           // :   (名前付き引数)
    };

    // 文字列の部品: "HP: {hp}" → [文字 "HP: "] [式 "hp"]
    struct StrPart
    {
        bool IsExpr = false;
        std::string Text;
        int Col = 0;            // 式の開始列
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
        std::vector<StrPart> Parts; // String: 補間 {式} を含むときの部品
    };

    std::vector<Token> Lex(const std::string& source, std::vector<Diagnostic>& diags);

    // ------------------------------------------------------------------ AST

    enum class ExprKind { Number, String, Bool, Ident, Member, Index, Call, Unary, Binary, Vec, List, Test, Range, Interp, NamedArg };

    struct Expr
    {
        ExprKind Kind = ExprKind::Ident;
        int Line = 0;
        int Col = 0;
        std::string Text;       // 名前 / 演算子 / 文字列値 / "true"|"false"
        double Number = 0.0;
        std::string Unit;
        bool Optional = false;  // Member: `?.` (null 安全アクセス)
        std::vector<std::unique_ptr<Expr>> Kids;
        // Member: Kids[0]=対象 Text=メンバ名 / Index: Kids[0],Kids[1]
        // Call: Kids[0]=呼び先 Kids[1..]=引数 / Unary: Kids[0] / Binary: Kids[0],Kids[1]
        // Vec,List: Kids=要素 / Test: Kids[0]  (`x?` 真偽テスト)
        // Range: Kids[0]..Kids[1] / Interp: Kids=String と式の並び ("HP: {hp}")
        // NamedArg: Text=名前 Kids[0]=値 (shoot(power: 20))
    };
    using ExprPtr = std::unique_ptr<Expr>;

    // メソッドチェーン
    //   x.f(a) は f(x, a) と同じ意味 (UFCS)。引数なしなら x.f でよい (例: v.normalize)
    //   引数の中の it は各要素      : Enemy.all.where(it.hp < 10).first
    //   行頭の . は前の行の続き     : Enemy.all
    //                                   .where(it.hp < 10)
    //   呼び出しの後の { } は無名ブロック (中で it が使える) : enemies.each { it.flee }
    //   送信とトゥイーンもメソッド: other.send(Damage, 5) / position.tween((0, 5, 0), 1s).ease(out)
    //   時間: after(1s) { ... } / every(2s) { ... }

    // 汎用宣言: `キーワード 値... { 子宣言... }`  (例: `mesh body "enemy.obj"`)
    struct Decl
    {
        int Line = 0;
        std::string Keyword;
        std::vector<ExprPtr> Args;
        std::vector<Decl> Children;
    };

    enum class StmtKind
    {
        Expr, Command, Assign, Let, Return, Guard, GuardElse, If, For, While, Spawn, Object,
        Wait,       // wait 0.5s / wait until cond   (Name="until" のとき A=条件、それ以外 A=時間)
        Go,         // go Name   (状態遷移)
        Match,      // match A  / Body = Arm の並び
        Arm,        // Args=パターン(`_` は既定) / Body=本体
        Assert,     // assert A [, B=メッセージ]
    };

    struct Stmt;
    using StmtPtr = std::unique_ptr<Stmt>;

    struct Stmt
    {
        StmtKind Kind = StmtKind::Expr;
        int Line = 0;
        std::string Name;               // Let/For 変数名, Spawn 型名, Object 名, Go 状態, Wait "until"
        std::string Alias;              // Spawn ... as <Alias>
        std::string Op;                 // Assign の演算子 (= += -= *= /=)
        ExprPtr A;                      // 式 / 条件 / 代入先 / 呼び先 / spawn の position
        ExprPtr B;                      // 代入値 / let 値 / return 値
        std::vector<ExprPtr> Args;      // Command の引数, Arm のパターン
        std::vector<StmtPtr> Body;      // If/For/While/Arm 本体, Match の Arm 群, Expr/Command の末尾ブロック
        std::vector<StmtPtr> Else;      // If の else
        StmtPtr Action;                 // Guard / GuardElse の動作
        std::vector<Decl> Props;        // Spawn/Object のプロパティブロック
    };

    // `<open>(0, 10)` のようなエディタ属性
    struct Attribute
    {
        int Line = 0;
        std::string Name;
        std::vector<ExprPtr> Args;
    };

    enum class MemberKind
    {
        Use, Prop, Fn, On, Decl, State,
        Tag,        // tag pickup coin      (Params=タグ名)
        Watch,      // watch hp speed       (Params=変数名。デバッグ表示)
        Const,      // const Max = 20       (Name, Default=値)
    };

    struct Member
    {
        MemberKind Kind = MemberKind::Decl;
        int Line = 0;
        std::string Name;               // Use: 部品名 / Prop,Fn: 名前 / On: イベント名 / State: 状態名
        std::string TypeName;           // Prop の型 (int float bool string vec2 vec3 vec4 color entity)。int hp = 100 のように書く
        std::vector<std::string> Params;
        std::vector<ExprPtr> ParamDefaults; // Fn: 引数の既定値 (fn shoot power = 10)。無い引数は nullptr
        ExprPtr Default;                // Prop の初期値 (省略可) / Const の値
        Decl Decl_;                     // Use(引数と子)・Decl
        std::vector<StmtPtr> Body;      // Fn / On
        std::vector<Attribute> Attrs;   // 直前の行の <属性>
        std::vector<Member> Members;    // State の中身 (on / fn)
    };

    struct EnumDecl
    {
        int Line = 0;
        std::string Name;
        std::vector<std::string> Values;
    };

    // data Item { string name, int price = 0 }
    struct Field
    {
        int Line = 0;
        std::string Name;
        std::string TypeName;
        ExprPtr Default;
    };

    struct DataDecl
    {
        int Line = 0;
        std::string Name;
        std::vector<Field> Fields;
    };

    struct ConstDecl
    {
        int Line = 0;
        std::string Name;
        ExprPtr Value;
    };

    struct ImportDecl
    {
        int Line = 0;
        std::string Path;
    };

    // test "名前" { ... }
    struct TestDecl
    {
        int Line = 0;
        std::string Name;
        std::vector<StmtPtr> Body;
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
        std::vector<ImportDecl> Imports;
        std::vector<TypeDecl> Types;
        std::vector<EnumDecl> Enums;
        std::vector<DataDecl> Datas;
        std::vector<ConstDecl> Consts;
        std::vector<TestDecl> Tests;
        std::vector<Decl> Decls;        // トップレベルの汎用宣言 (pipeline など)
    };

    // ---------------------------------------------------------------- API

    // 構文解析 (エラーがあっても可能な限り継続し、diags に集める)
    Module Parse(const std::string& source, std::vector<Diagnostic>& diags);

    // 意味検査: イベント名、フェーズ制限(Create のみ spawn/object、Draw は状態変更・wait・.tween・.send・go 不可、
    // Destroy は wait 不可)、<open> 属性、prop の型、state/go、match の `_`、重複定義、
    // 引数の既定値・名前付き引数、const への代入、data の型、on Change / watch の対象、import の位置
    void Validate(const Module& module, std::vector<Diagnostic>& diags);

    // デバッグ用ダンプ
    std::string Dump(const Module& module);
}
