// UNA2 パーサのテスト。使い方:
//   test_una2              ... 内蔵テストを実行
//   test_una2 <file.una2>  ... ファイルを解析してダンプ (エラーがあれば表示して終了コード1)

#include "../../source/scripting/una2/una2.h"

#include <fstream>
#include <iostream>
#include <sstream>

static int g_fail = 0;

#define CHECK(cond) do { if (!(cond)) { ++g_fail; std::cerr << "FAIL line " << __LINE__ << ": " #cond "\n"; } } while (0)

struct Result
{
    Una2::Module Mod;
    std::vector<Una2::Diagnostic> Diags;
};

static Result RunRaw(const std::string& src, bool validate = true)
{
    Result r;
    r.Mod = Una2::Parse(src, r.Diags);
    if (validate) Una2::Validate(r.Mod, r.Diags);
    return r;
}

// テストを読みやすく保つため、インデントで書いたテスト用ソースを { ... } 形式に変換する。
// (インデントが深くなる直前の行末に " {"、浅くなるところに "}" を入れる)
static std::string Blockify(const std::string& src)
{
    std::vector<std::string> lines;
    std::stringstream ss(src);
    for (std::string l; std::getline(ss, l);) lines.push_back(l);

    auto indentOf = [](const std::string& l) { size_t n = l.find_first_not_of(' '); return n == std::string::npos ? -1 : (int)n; };
    std::string out;
    std::vector<int> stack{ 0 };
    for (size_t i = 0; i < lines.size(); ++i)
    {
        int ind = indentOf(lines[i]);
        if (ind < 0) continue;
        while (ind < stack.back())
        {
            stack.pop_back();
            out += std::string(stack.back(), ' ') + "}\n";
        }
        int next = -1;
        for (size_t j = i + 1; j < lines.size() && next < 0; ++j) next = indentOf(lines[j]);
        out += lines[i];
        if (next > ind) { out += " {"; stack.push_back(next); }
        out += "\n";
    }
    while (stack.size() > 1) { stack.pop_back(); out += std::string(stack.back(), ' ') + "}\n"; }
    return out;
}

static Result Run(const std::string& src, bool validate = true) { return RunRaw(Blockify(src), validate); }

static bool HasError(const Result& r, const std::string& needle)
{
    for (auto& d : r.Diags)
        if (d.Message.find(needle) != std::string::npos) return true;
    return false;
}

static void PrintDiags(const Result& r)
{
    for (auto& d : r.Diags) std::cerr << "  " << d.Line << ":" << d.Col << " " << d.Message << "\n";
}

static void TestUserExample()
{
    Result r = Run(
        "scene main\n"
        "  on Create\n"
        "    object camera\n"
        "  on Update\n"
        "    System.UpdateObjects camera\n"
        "  on Draw\n"
        "    System.DrawObjects camera\n"
        "  on Destroy\n"
        "    System.DestroyObjects camera\n");
    PrintDiags(r);
    CHECK(r.Diags.empty());
    CHECK(r.Mod.Types.size() == 1);
    CHECK(r.Mod.Types[0].Members.size() == 4);
    CHECK(r.Mod.Types[0].Members[1].Body[0]->Kind == Una2::StmtKind::Command);
    CHECK(r.Mod.Types[0].Members[1].Body[0]->Args.size() == 1);
}

static void TestClassMembers()
{
    Result r = Run(
        "class Boss\n"
        "  use Health 500\n"
        "  use Weapon \"laser\"\n"
        "  float speed = 2.5\n"
        "  fn hit n\n"
        "    Health.hp -= n\n"
        "  on Update dt\n"
        "    pos += dir * speed * dt\n");
    PrintDiags(r);
    CHECK(r.Diags.empty());
    const auto& m = r.Mod.Types[0].Members;
    CHECK(m.size() == 5);
    CHECK(m[0].Kind == Una2::MemberKind::Use && m[0].Name == "Health" && m[0].Decl_.Args.size() == 1);
    CHECK(m[2].Kind == Una2::MemberKind::Prop && m[2].Default && m[2].Default->Number == 2.5);
    CHECK(m[3].Kind == Una2::MemberKind::Fn && m[3].Params.size() == 1);
    CHECK(m[4].Kind == Una2::MemberKind::On && m[4].Params.size() == 1);
    CHECK(m[3].Body[0]->Kind == Una2::StmtKind::Assign && m[3].Body[0]->Op == "-=");
}

static void TestGuardsChainUnits()
{
    Result r = Run(
        "class A\n"
        "  on Update dt\n"
        "    hero.alive? else return\n"
        "    input.jump? => hero.vel.y = 5\n"
        "    hp <= 0 => destroy self\n"
        "    let d = (t.pos - pos).normalize\n"
        "    cam.fov = 60deg\n"
        "    wait 0.5s\n");
    PrintDiags(r);
    CHECK(r.Diags.empty());
    const auto& b = r.Mod.Types[0].Members[0].Body;
    CHECK(b.size() == 6);
    CHECK(b[0]->Kind == Una2::StmtKind::GuardElse);
    CHECK(b[1]->Kind == Una2::StmtKind::Guard && b[1]->Action->Kind == Una2::StmtKind::Assign);
    CHECK(b[2]->Kind == Una2::StmtKind::Guard && b[2]->Action->Kind == Una2::StmtKind::Command);
    CHECK(b[3]->Kind == Una2::StmtKind::Let && b[3]->B->Kind == Una2::ExprKind::Member && b[3]->B->Text == "normalize");
    CHECK(b[4]->B->Kind == Una2::ExprKind::Number && b[4]->B->Unit == "deg");
    CHECK(b[5]->Kind == Una2::StmtKind::Wait && b[5]->A->Unit == "s");
}

static void TestPrecedenceAndCalls()
{
    Result r = Run(
        "class A\n"
        "  fn f\n"
        "    let x = 1 + 2 * 3\n"
        "    let y = sin(x) + a.b[2]\n"
        "    let v = (1, 2, -3)\n"
        "    draw (1, 2)\n");
    PrintDiags(r);
    CHECK(r.Diags.empty());
    const auto& b = r.Mod.Types[0].Members[0].Body;
    CHECK(b[0]->B->Kind == Una2::ExprKind::Binary && b[0]->B->Text == "+");
    CHECK(b[0]->B->Kids[1]->Text == "*");
    CHECK(b[1]->B->Kids[0]->Kind == Una2::ExprKind::Call);
    CHECK(b[2]->B->Kind == Una2::ExprKind::Vec && b[2]->B->Kids.size() == 3);
    CHECK(b[3]->Kind == Una2::StmtKind::Command && b[3]->Args[0]->Kind == Una2::ExprKind::Vec);
}

static void TestIfForWhile()
{
    Result r = Run(
        "class A\n"
        "  on Update\n"
        "    if a > 1\n"
        "      x = 1\n"
        "    else if a > 0\n"
        "      x = 2\n"
        "    else\n"
        "      x = 3\n"
        "    for e in enemies\n"
        "      e.update\n"
        "    while x < 10\n"
        "      x += 1\n");
    PrintDiags(r);
    CHECK(r.Diags.empty());
    const auto& b = r.Mod.Types[0].Members[0].Body;
    CHECK(b.size() == 3);
    CHECK(b[0]->Kind == Una2::StmtKind::If && b[0]->Else.size() == 1 && b[0]->Else[0]->Kind == Una2::StmtKind::If);
    CHECK(b[0]->Else[0]->Else.size() == 1);
    CHECK(b[1]->Kind == Una2::StmtKind::For && b[1]->Name == "e");
    CHECK(b[2]->Kind == Una2::StmtKind::While);
}

static void TestSpawnAndObjectProps()
{
    Result r = Run(
        "scene s\n"
        "  on Create\n"
        "    object camera\n"
        "      position (0, 2, -5)\n"
        "      fov 60deg\n"
        "    spawn Enemy as e1 position (3, 0, 0)\n"
        "      hp 50\n");
    PrintDiags(r);
    CHECK(r.Diags.empty());
    const auto& b = r.Mod.Types[0].Members[0].Body;
    CHECK(b.size() == 2);
    CHECK(b[0]->Kind == Una2::StmtKind::Object && b[0]->Props.size() == 2);
    CHECK(b[1]->Kind == Una2::StmtKind::Spawn && b[1]->Alias == "e1" && b[1]->A && b[1]->Props.size() == 1);
}

static void TestTopLevelDecl()
{
    Result r = Run("pipeline default\n  shadow sun\n  bloom 0.8\n  present\n");
    PrintDiags(r);
    CHECK(r.Diags.empty());
    CHECK(r.Mod.Decls.size() == 1 && r.Mod.Decls[0].Children.size() == 3);
}

static void TestErrors()
{
    CHECK(HasError(Run("class A\n  on create\n    x = 1\n"), "'Create' のことですか"));
    CHECK(HasError(Run("class A\n  on damage n\n    x = 1\n"), "大文字"));
    CHECK(HasError(Run("class A\n  on Update\n    spawn E\n"), "on Create"));
    CHECK(HasError(Run("class A\n  on Draw\n    pos = 1\n"), "Draw"));
    CHECK(Run("class A\n  on Draw\n    let t = 1\n    t = 2\n").Diags.empty());
    CHECK(HasError(Run("class A\n  on Create\n    x = 1\n  on Create\n    x = 2\n"), "重複"));
    CHECK(HasError(Run("class A\n  int x = 1\n  int x = 2\n"), "重複"));
    CHECK(HasError(Run("class A\n  on Update\n    x = (1 + \n"), ""));
    CHECK(HasError(Run("class A\n  on Update\n    else\n      x = 1\n"), "else"));
    CHECK(HasError(Run("class A\n  fn f\n    1 = 2\n"), "代入先"));
}

// . でつなぐメソッドチェーン
static void TestChain()
{
    Result r = RunRaw(
        "class A {\n"
        "  on Update dt {\n"
        "    let weak = Enemy.all.where(it.hp < 10).first\n"
        "    let near = Enemy.all\n"
        "      .within(5m)\n"
        "      // コメントを挟んでもよい\n"
        "      .sortBy(it.distance)\n"
        "      ?.first\n"
        "    Enemy.all.each(it.flee)\n"
        "    Enemy.all.where(it.hp <= 0).each {\n"
        "      it.explode\n"
        "      score += 10\n"
        "    }\n"
        "    after(1s).do(spawnWave)\n"
        "    position += (target.position - position).normalize * speed * dt\n"
        "  }\n"
        "}\n");
    PrintDiags(r);
    CHECK(r.Diags.empty());
    const auto& b = r.Mod.Types[0].Members[0].Body;
    CHECK(b.size() == 6);
    // weak = first( where( all(Enemy), it.hp < 10 ) )
    CHECK(b[0]->B->Kind == Una2::ExprKind::Member && b[0]->B->Text == "first");
    CHECK(b[0]->B->Kids[0]->Kind == Una2::ExprKind::Call);
    // 改行チェーンは1つの式になる
    CHECK(b[1]->Kind == Una2::StmtKind::Let && b[1]->B->Kind == Una2::ExprKind::Member && b[1]->B->Optional && b[1]->B->Text == "first");
    CHECK(b[2]->Kind == Una2::StmtKind::Expr && b[2]->A->Kind == Una2::ExprKind::Call);
    // 末尾ブロック
    CHECK(b[3]->Kind == Una2::StmtKind::Expr && b[3]->Body.size() == 2);
    CHECK(b[5]->Kind == Una2::StmtKind::Assign);

    // |> は廃止
    CHECK(HasError(Run("class A\n  on Update\n    let d = v |> normalize\n"), "|>"));
    // it は引数・末尾ブロックの外では使えない
    CHECK(HasError(Run("class A\n  on Update\n    it.hp = 1\n"), "it は"));
    CHECK(HasError(Run("class A\n  on Update\n    let x = it\n"), "it は"));
    CHECK(HasError(Run("class A\n  on Update\n    let it = 1\n"), "予約語"));
    CHECK(HasError(Run("class A\n  fn f it\n    x = 1\n"), "予約語"));
    // 行頭の . の前に式がない
    CHECK(HasError(RunRaw("class A {\n  on Update {\n    .first\n  }\n}\n"), "行頭の ."));
    // 普通の文の後に { } は書けない
    CHECK(HasError(RunRaw("class A {\n  on Update {\n    x = 1 {\n    }\n  }\n}\n"), "{ } ブロックは書けません"));
}

// { ... } を直接書くテスト
static void TestBraces()
{
    // ヘッダ行の末尾に {
    Result a = RunRaw(
        "class Enemy {\n"
        "  int hp = 100\n"
        "  on Update dt {\n"
        "    hp -= 1\n"
        "  }\n"
        "}\n");
    PrintDiags(a);
    CHECK(a.Diags.empty());
    CHECK(a.Mod.Types.size() == 1 && a.Mod.Types[0].Members.size() == 2);
    CHECK(a.Mod.Types[0].Members[1].Body.size() == 1);

    // { を次の行に置く (Allman スタイル)
    Result b = RunRaw(
        "class Enemy\n"
        "{\n"
        "  on Update dt\n"
        "  {\n"
        "    hp -= 1\n"
        "  }\n"
        "}\n");
    PrintDiags(b);
    CHECK(b.Diags.empty());
    CHECK(b.Mod.Types[0].Members.size() == 1 && b.Mod.Types[0].Members[0].Body.size() == 1);

    // インデントは自由 (意味を持たない)
    Result c = RunRaw(
        "class Enemy {\n"
        "on Update dt {\n"
        "hp -= 1\n"
        "        x = 2\n"
        "}\n"
        "}\n");
    PrintDiags(c);
    CHECK(c.Diags.empty());
    CHECK(c.Mod.Types[0].Members[0].Body.size() == 2);

    // 1行で書く
    Result d = RunRaw("class A { on Draw { draw body } }\n");
    PrintDiags(d);
    CHECK(d.Diags.empty());
    CHECK(d.Mod.Types[0].Members[0].Body.size() == 1);

    // } else { / else if
    Result e = RunRaw(
        "class A {\n"
        "  on Update {\n"
        "    if a > 1 {\n"
        "      x = 1\n"
        "    } else if a > 0 {\n"
        "      x = 2\n"
        "    }\n"
        "    else {\n"
        "      x = 3\n"
        "    }\n"
        "  }\n"
        "}\n");
    PrintDiags(e);
    CHECK(e.Diags.empty());
    const auto& ib = e.Mod.Types[0].Members[0].Body;
    CHECK(ib.size() == 1 && ib[0]->Else.size() == 1 && ib[0]->Else[0]->Else.size() == 1);

    // 空のブロック
    CHECK(RunRaw("class A {\n  on Create {\n  }\n}\n").Diags.empty());
    CHECK(RunRaw("class A { on Create {} }\n").Diags.empty());

    // リスト・添字の [ ] と共存
    Result g = RunRaw(
        "class A {\n"
        "  on Update {\n"
        "    let a = [1, 2,\n"
        "             3]\n"
        "    a[0] = 5\n"
        "    draw [1, 2]\n"
        "  }\n"
        "}\n");
    PrintDiags(g);
    CHECK(g.Diags.empty());
    CHECK(g.Mod.Types[0].Members[0].Body.size() == 3);

    // spawn のプロパティ、match、enum
    Result f = RunRaw(
        "enum Mode {\n  Idle Run\n}\n"
        "scene s {\n"
        "  on Create {\n"
        "    spawn Enemy as e1 position (1, 0, 0) {\n"
        "      hp 50\n"
        "    }\n"
        "    match mode {\n"
        "      Mode.Idle => x = 0\n"
        "      _ {\n"
        "        x = 1\n"
        "      }\n"
        "    }\n"
        "  }\n"
        "}\n");
    PrintDiags(f);
    CHECK(f.Diags.empty());
    CHECK(f.Mod.Enums.size() == 1 && f.Mod.Enums[0].Values.size() == 2);
    const auto& fb = f.Mod.Types[0].Members[0].Body;
    CHECK(fb[0]->Props.size() == 1 && fb[1]->Body.size() == 2);

    // タブも使える
    CHECK(RunRaw("class A {\n\ton Create {\n\t\tx = 1\n\t}\n}\n").Diags.empty());

    // エラー
    CHECK(HasError(RunRaw("class A {\n  on Create {\n    x = 1\n  }\n"), "} がありません"));
    CHECK(HasError(RunRaw("class A {\n}\n}\n"), "{ のない }"));
    CHECK(HasError(RunRaw("class A {\n  on Create\n    x = 1\n}\n"), "{ ... } のブロックが必要"));
    CHECK(HasError(RunRaw("class A {\n  on Create {\n    x = 1 {\n    }\n  }\n}\n"), "{ } ブロックは書けません"));
    CHECK(HasError(RunRaw("class A {\n  on Create {\n    f({ x })\n  }\n}\n"), "括弧"));
}

static void TestOpenAttribute()
{
    Result r = Run(
        "class A\n"
        "  <open>(0, 10)\n"
        "  float speed = 2.5\n"
        "  <open>(-1, 1) float tilt = 0\n"
        "  <open>\n"
        "  string label = \"hi\"\n"
        "  int plain = 1\n");
    PrintDiags(r);
    CHECK(r.Diags.empty());
    const auto& m = r.Mod.Types[0].Members;
    CHECK(m.size() == 4);
    CHECK(m[0].Attrs.size() == 1 && m[0].Attrs[0].Name == "open" && m[0].Attrs[0].Args.size() == 2);
    CHECK(m[1].Attrs.size() == 1 && m[1].TypeName == "float");
    CHECK(m[2].Attrs.size() == 1 && m[2].Attrs[0].Args.empty());
    CHECK(m[3].Attrs.empty());

    CHECK(HasError(Run("class A\n  <open>(10, 0)\n  int x = 5\n"), "最小 < 最大"));
    CHECK(HasError(Run("class A\n  <open>(0, 10)\n  int x = 50\n"), "範囲外"));
    CHECK(HasError(Run("class A\n  <open>(0, 10)\n  string x = \"a\"\n"), "int / float"));
    CHECK(HasError(Run("class A\n  <open>(0, 10)\n  bool x = true\n"), "int / float"));
    CHECK(HasError(Run("class A\n  <open>(0)\n  int x = 1\n"), "数値2つ"));
    CHECK(HasError(Run("class A\n  <slider>(0, 1)\n  int x = 1\n"), "未知の属性"));
    CHECK(HasError(Run("class A\n  <open>(0, 1)\n  fn f\n    x = 1\n"), "にだけ付けられます"));
    CHECK(HasError(Run("class A\n  <open>(0, 1\n  int x = 1\n"), ""));
}

static void TestTypes()
{
    CHECK(Run("class A\n  int hp = 100\n  string name = \"a\"\n  vec3 v = (1, 2, 3)\n  color c = (1, 0, 0)\n").Diags.empty());
    CHECK(HasError(Run("class A\n  int hp = 1.5\n"), "型 int"));
    // 型名で宣言する
    Result r = Run("class A\n  int hp\n  float speed = 2.5\n  entity target = self\n");
    PrintDiags(r);
    CHECK(r.Diags.empty());
    CHECK(r.Mod.Types[0].Members.size() == 3 && r.Mod.Types[0].Members[0].TypeName == "int" && !r.Mod.Types[0].Members[0].Default);
    CHECK(r.Mod.Types[0].Members[1].Name == "speed" && r.Mod.Types[0].Members[1].Default->Number == 2.5);
    CHECK(HasError(Run("class A\n  int hp 100\n"), "'=' が必要"));
    CHECK(HasError(Run("class A\n  prop hp 100\n"), "prop は使えません"));
    CHECK(HasError(Run("class A\n  vec2 v = (1, 2, 3)\n"), "型 vec2"));
    CHECK(HasError(Run("class A\n  bool ok = 1\n"), "型 bool"));
}

static void TestWaitTween()
{
    Result r = Run(
        "class A\n"
        "  on Create\n"
        "    wait 0.5s\n"
        "    wait until hp <= 0\n"
        "    position.tween((0, 5, 0), 1s).ease(out)\n"
        "    light.intensity.tween(0, 2s)\n");
    PrintDiags(r);
    CHECK(r.Diags.empty());
    const auto& b = r.Mod.Types[0].Members[0].Body;
    CHECK(b[0]->Kind == Una2::StmtKind::Wait && b[0]->Name.empty());
    CHECK(b[1]->Kind == Una2::StmtKind::Wait && b[1]->Name == "until" && b[1]->A->Kind == Una2::ExprKind::Binary);
    // ease(tween(position, (0,5,0), 1s), out)
    CHECK(b[2]->Kind == Una2::StmtKind::Expr && b[2]->A->Kind == Una2::ExprKind::Call);
    CHECK(b[2]->A->Kids[0]->Text == "ease" && b[2]->A->Kids[0]->Kids[0]->Kids[0]->Text == "tween");
    CHECK(b[3]->Kind == Una2::StmtKind::Expr && b[3]->A->Kids[0]->Text == "tween");

    CHECK(HasError(Run("class A\n  on Draw\n    wait 1s\n"), "wait"));
    CHECK(HasError(Run("class A\n  on Draw\n    x.tween(1, 1s)\n"), ".tween"));
    CHECK(HasError(Run("class A\n  on Update\n    x.tween(1)\n"), "2つの引数"));
    CHECK(HasError(Run("class A\n  on Update\n    x.tween(1, 1s).ease(fast)\n"), "in / out"));
    CHECK(HasError(Run("class A\n  on Update\n    x.ease(out)\n"), "直後"));
    // 旧書式は案内付きのエラー
    CHECK(HasError(Run("class A\n  on Update\n    tween x to 1 in 1s\n"), "tween は . の形"));
}

static void TestEventsAndSend()
{
    Result r = Run(
        "class Player\n"
        "  on Hit other\n"
        "    other.send(Damage, 10)\n"
        "  on Click\n"
        "    jump\n"
        "  on Key Space\n"
        "    jump\n"
        "  on Damage n\n"
        "    hp -= n\n"
        "  on Update\n"
        "    Enemy.all.within(5m).send(Alert, self)\n"
        "    let ok = target?.send(Ping)\n");
    PrintDiags(r);
    CHECK(r.Diags.empty());
    const auto& m = r.Mod.Types[0].Members;
    CHECK(m.size() == 5);
    const auto& sc = m[0].Body[0]->A;
    CHECK(m[0].Body[0]->Kind == Una2::StmtKind::Expr && sc->Kind == Una2::ExprKind::Call && sc->Kids[0]->Text == "send");
    CHECK(sc->Kids.size() == 3 && sc->Kids[1]->Text == "Damage");
    CHECK(m[2].Params.size() == 1 && m[2].Params[0] == "Space");

    CHECK(HasError(Run("class A\n  on Draw\n    x.send(Hi)\n"), ".send"));
    CHECK(HasError(Run("class A\n  on Update\n    x.send(hi)\n"), "メッセージ名"));
    CHECK(HasError(Run("class A\n  on Update\n    x.send()\n"), ""));
    // 旧書式は案内付きのエラー
    CHECK(HasError(Run("class A\n  on Update\n    send x Hi\n"), "send は . の形"));
}

static void TestStateAndGo()
{
    Result r = Run(
        "class Enemy\n"
        "  int hp = 100\n"
        "  state Idle\n"
        "    on Update dt\n"
        "      player.near? => go Chase\n"
        "  state Chase\n"
        "    on Update dt\n"
        "      player.far? => go Idle\n"
        "    fn speedUp\n"
        "      speed *= 2\n");
    PrintDiags(r);
    CHECK(r.Diags.empty());
    const auto& m = r.Mod.Types[0].Members;
    CHECK(m.size() == 3);
    CHECK(m[1].Kind == Una2::MemberKind::State && m[1].Name == "Idle" && m[1].Members.size() == 1);
    CHECK(m[2].Members.size() == 2);
    CHECK(m[1].Members[0].Body[0]->Action->Kind == Una2::StmtKind::Go);

    CHECK(HasError(Run("class A\n  state S\n    on Update\n      go Nope\n"), "'Nope' はありません"));
    CHECK(HasError(Run("class A\n  on Update\n    go S\n"), "state を持つ"));
    CHECK(HasError(Run("class A\n  state S\n    int x = 1\n"), "on と fn だけ"));
    CHECK(HasError(Run("class A\n  state S\n    on Update\n      x = 1\n  state S\n    on Update\n      x = 1\n"), "重複"));
}

static void TestEnumMatch()
{
    Result r = Run(
        "enum Mode Idle Run\n"
        "enum Weather\n"
        "  Sunny Rainy\n"
        "  Snowy\n"
        "class A\n"
        "  on Update\n"
        "    match mode\n"
        "      Mode.Idle => speed = 0\n"
        "      Mode.Run, Mode.Jump\n"
        "        speed = 5\n"
        "        wait 1s\n"
        "      _ => return\n");
    PrintDiags(r);
    CHECK(r.Diags.empty());
    CHECK(r.Mod.Enums.size() == 2 && r.Mod.Enums[0].Values.size() == 2 && r.Mod.Enums[1].Values.size() == 3);
    const auto& b = r.Mod.Types[0].Members[0].Body;
    CHECK(b[0]->Kind == Una2::StmtKind::Match && b[0]->Body.size() == 3);
    CHECK(b[0]->Body[1]->Args.size() == 2 && b[0]->Body[1]->Body.size() == 2);

    CHECK(HasError(Run("enum E A A\n"), "重複"));
    CHECK(HasError(Run("enum E\n"), "値がありません"));
    CHECK(HasError(Run("class A\n  on Update\n    match m\n      _ => return\n      1 => return\n"), "_"));
    CHECK(HasError(Run("class A\n  on Draw\n    match m\n      1 => x = 2\n"), "Draw"));
}

static void TestOptionalChain()
{
    Result r = Run("class A\n  on Update\n    let p = target?.position\n    target?.hp -= 1\n");
    PrintDiags(r);
    CHECK(r.Diags.empty());
    const auto& b = r.Mod.Types[0].Members[0].Body;
    CHECK(b[0]->B->Kind == Una2::ExprKind::Member && b[0]->B->Optional);
    CHECK(b[1]->Kind == Una2::StmtKind::Assign && b[1]->A->Optional);
    // `x? else` は引き続きガード
    CHECK(Run("class A\n  on Update\n    target? else return\n").Diags.empty());
}

// ---- 使いやすさのための機能

static void TestInterpolation()
{
    Result r = RunRaw(
        "class A {\n"
        "  on Update {\n"
        "    log(\"HP: {hp} / {maxHp}\")\n"
        "    log(\"pos {position.x + 1}m\")\n"
        "    log(\"no interp \\{x\\}\")\n"
        "    log(\"{name}\")\n"
        "  }\n"
        "}\n");
    PrintDiags(r);
    CHECK(r.Diags.empty());
    const auto& b = r.Mod.Types[0].Members[0].Body;
    const auto& i0 = b[0]->A->Kids[1];
    CHECK(i0->Kind == Una2::ExprKind::Interp && i0->Kids.size() == 4);
    CHECK(i0->Kids[0]->Kind == Una2::ExprKind::String && i0->Kids[0]->Text == "HP: ");
    CHECK(i0->Kids[1]->Kind == Una2::ExprKind::Ident && i0->Kids[1]->Text == "hp");
    CHECK(i0->Kids[3]->Text == "maxHp");
    const auto& i1 = b[1]->A->Kids[1];
    CHECK(i1->Kind == Una2::ExprKind::Interp && i1->Kids[1]->Kind == Una2::ExprKind::Binary);
    const auto& i2 = b[2]->A->Kids[1];
    CHECK(i2->Kind == Una2::ExprKind::String && i2->Text == "no interp {x}");
    CHECK(b[3]->A->Kids[1]->Kind == Una2::ExprKind::Interp && b[3]->A->Kids[1]->Kids.size() == 1);

    CHECK(HasError(RunRaw("class A {\n  on Update {\n    log(\"a {hp\")\n  }\n}\n"), "閉じられていません"));
    CHECK(HasError(RunRaw("class A {\n  on Update {\n    log(\"a {}\")\n  }\n}\n"), "式がありません"));
    CHECK(HasError(RunRaw("class A {\n  on Update {\n    log(\"a {x y}\")\n  }\n}\n"), "式を1つだけ"));
    // it の検査は補間の中にも効く
    CHECK(HasError(RunRaw("class A {\n  on Update {\n    let s = \"{it}\"\n  }\n}\n"), "it は"));
}

static void TestRange()
{
    Result r = Run(
        "class A\n"
        "  on Update\n"
        "    for i in 0..10\n"
        "      x += i\n"
        "    let n = random(1..5)\n"
        "    hp = hp.clamp(0..maxHp - 1)\n");
    PrintDiags(r);
    CHECK(r.Diags.empty());
    const auto& b = r.Mod.Types[0].Members[0].Body;
    CHECK(b[0]->Kind == Una2::StmtKind::For && b[0]->A->Kind == Una2::ExprKind::Range);
    CHECK(b[1]->B->Kids[1]->Kind == Una2::ExprKind::Range);
    // 0..maxHp - 1 は 0..(maxHp - 1)
    const auto& rg = b[2]->B->Kids[1];
    CHECK(rg->Kind == Una2::ExprKind::Range && rg->Kids[1]->Kind == Una2::ExprKind::Binary && rg->Kids[1]->Text == "-");
    CHECK(HasError(Run("class A\n  on Update\n    let x = 1..2..3\n"), "続けて"));
}

static void TestTimers()
{
    Result r = RunRaw(
        "class A {\n"
        "  on Create {\n"
        "    after(1s) {\n"
        "      spawnWave\n"
        "    }\n"
        "    every(0.5s) { hp += 1 }\n"
        "  }\n"
        "}\n");
    PrintDiags(r);
    CHECK(r.Diags.empty());
    const auto& b = r.Mod.Types[0].Members[0].Body;
    CHECK(b.size() == 2 && b[0]->Body.size() == 1 && b[1]->Body.size() == 1);
    CHECK(HasError(Run("class A\n  on Update\n    after(1s)\n"), "{ } で処理"));
    CHECK(HasError(RunRaw("class A {\n  on Update {\n    every() { x = 1 }\n  }\n}\n"), "時間を1つ"));
    CHECK(HasError(RunRaw("class A {\n  on Draw {\n    after(1s) { x = 1 }\n  }\n}\n"), "Draw"));
}

static void TestOnChange()
{
    Result r = Run(
        "class A\n"
        "  int hp = 100\n"
        "  int speed = 2\n"
        "  on Change hp\n"
        "    ui.hpBar = hp\n"
        "  on Change speed\n"
        "    log(\"{speed}\")\n"
        "  on Key Space\n"
        "    jump\n"
        "  on Key Enter\n"
        "    open\n");
    PrintDiags(r);
    CHECK(r.Diags.empty());
    CHECK(HasError(Run("class A\n  on Change hp\n    x = 1\n"), "class の変数ではありません"));
    CHECK(HasError(Run("class A\n  int hp = 1\n  on Change\n    x = 1\n"), "対象を1つ"));
    CHECK(HasError(Run("class A\n  int hp = 1\n  on Change hp\n    x = 1\n  on Change hp\n    x = 2\n"), "重複"));
    CHECK(HasError(Run("class A\n  on Key Space\n    x = 1\n  on Key Space\n    x = 2\n"), "重複"));
}

static void TestDefaultAndNamedArgs()
{
    Result r = Run(
        "class A\n"
        "  fn shoot target power = 10 spread = 0.1\n"
        "    target.send(Hit, power)\n"
        "  on Update\n"
        "    shoot(enemy)\n"
        "    shoot(enemy, 20)\n"
        "    shoot(enemy, spread: 0.5)\n"
        "    shoot(target: enemy, power: 5)\n"
        "    shoot enemy 30\n");
    PrintDiags(r);
    CHECK(r.Diags.empty());
    const auto& fn = r.Mod.Types[0].Members[0];
    CHECK(fn.Params.size() == 3 && !fn.ParamDefaults[0] && fn.ParamDefaults[1] && fn.ParamDefaults[2]);
    const auto& b = r.Mod.Types[0].Members[1].Body;
    CHECK(b[2]->A->Kids[2]->Kind == Una2::ExprKind::NamedArg && b[2]->A->Kids[2]->Text == "spread");

    const char* head = "class A\n  fn shoot target power = 10\n    x = 1\n  on Update\n";
    CHECK(HasError(Run(std::string(head) + "    shoot()\n"), "'target' が渡されていません"));
    CHECK(HasError(Run(std::string(head) + "    shoot(e, 1, 2)\n"), "多すぎ"));
    CHECK(HasError(Run(std::string(head) + "    shoot(e, size: 2)\n"), "'size' はありません"));
    CHECK(HasError(Run(std::string(head) + "    shoot(power: 2, e)\n"), "後ろに順番の引数"));
    CHECK(HasError(Run(std::string(head) + "    shoot(e, target: e)\n"), "既に渡されて"));
    CHECK(HasError(Run(std::string(head) + "    shoot(target: e, target: e)\n"), "重複"));
    CHECK(HasError(Run("class A\n  fn f a = 1 b\n    x = 1\n"), "既定値が必要"));
    CHECK(HasError(Run("class A\n  on Hit other = 1\n    x = 1\n"), "既定値は書けません"));
}

static void TestImportTagDataConst()
{
    Result r = Run(
        "import \"common/health.una2\"\n"
        "import \"common/ui.una2\"\n"
        "const MaxEnemies = 20\n"
        "data Item\n"
        "  string name, int price = 0\n"
        "  string icon\n"
        "data Slot\n"
        "  Item item\n"
        "  int count = 1\n"
        "class Coin\n"
        "  tag pickup gold\n"
        "  const Value = 10\n"
        "  on Hit other\n"
        "    other.is(player) => collect\n"
        "    let n = Enemy.all.tagged(boss).count\n");
    PrintDiags(r);
    CHECK(r.Diags.empty());
    CHECK(r.Mod.Imports.size() == 2 && r.Mod.Imports[0].Path == "common/health.una2");
    CHECK(r.Mod.Consts.size() == 1 && r.Mod.Consts[0].Name == "MaxEnemies");
    CHECK(r.Mod.Datas.size() == 2 && r.Mod.Datas[0].Fields.size() == 3 && r.Mod.Datas[0].Fields[1].Default);
    CHECK(r.Mod.Datas[1].Fields[0].TypeName == "Item");
    const auto& m = r.Mod.Types[0].Members;
    CHECK(m[0].Kind == Una2::MemberKind::Tag && m[0].Params.size() == 2);
    CHECK(m[1].Kind == Una2::MemberKind::Const && m[1].Name == "Value");

    // data は1行でも書ける
    CHECK(RunRaw("data P { float x, float y }\n").Mod.Datas[0].Fields.size() == 2);

    CHECK(HasError(Run("class A\n  on Update\n    x = 1\nimport \"a.una2\"\n"), "先頭"));
    CHECK(HasError(Run("import \"a.una2\"\nimport \"a.una2\"\n"), "既に import"));
    CHECK(HasError(Run("import a\n"), "文字列"));
    CHECK(HasError(Run("const Max = 1\nclass A\n  on Update\n    Max = 2\n"), "定数 'Max' には代入できません"));
    CHECK(HasError(Run("class A\n  const Max = 1\n  on Update\n    Max += 2\n"), "代入できません"));
    CHECK(Run("const Max = 1\nclass A\n  on Update\n    let Max = 3\n    Max = 2\n").Diags.empty());
    CHECK(HasError(Run("const A = 1\nconst A = 2\n"), "重複"));
    CHECK(HasError(Run("const A\n"), "'='"));
    CHECK(HasError(Run("data D\n  float x\n  int x\n"), "フィールド 'x' が重複"));
    CHECK(HasError(Run("data D\n  Foo x\n"), "未知の型 'Foo'"));
    CHECK(HasError(Run("data D\n  Foo\n"), "フィールド名"));
    CHECK(HasError(Run("class A\n  tag a a\n"), "タグ 'a' が重複"));
    CHECK(HasError(Run("class A\n  int x = 1\n  const x = 2\n"), "同じ名前の変数"));
}

static void TestWatchAssertTest()
{
    Result r = Run(
        "class A\n"
        "  int hp = 100\n"
        "  int speed = 1\n"
        "  watch hp speed\n"
        "  on Update\n"
        "    assert hp >= 0\n"
        "    assert speed < 10, \"速すぎる\"\n"
        "    debug.line(position, target.position, red)\n"
        "test \"ダメージ計算\"\n"
        "  spawn A as a\n"
        "  a.takeDamage(30)\n"
        "  assert a.hp == 70, \"HP は {a.hp}\"\n");
    PrintDiags(r);
    CHECK(r.Diags.empty());
    const auto& m = r.Mod.Types[0].Members;
    CHECK(m[2].Kind == Una2::MemberKind::Watch && m[2].Params.size() == 2);
    const auto& b = m[3].Body;
    CHECK(b[0]->Kind == Una2::StmtKind::Assert && !b[0]->B);
    CHECK(b[1]->Kind == Una2::StmtKind::Assert && b[1]->B && b[1]->B->Text == "速すぎる");
    CHECK(r.Mod.Tests.size() == 1 && r.Mod.Tests[0].Name == "ダメージ計算" && r.Mod.Tests[0].Body.size() == 3);
    CHECK(r.Mod.Tests[0].Body[2]->B->Kind == Una2::ExprKind::Interp);

    CHECK(HasError(Run("class A\n  watch hp\n"), "class の変数ではありません"));
    CHECK(HasError(Run("class A\n  int hp = 1\n  watch hp hp\n"), "重複"));
    CHECK(HasError(Run("class A\n  watch\n"), "変数名が必要"));
    CHECK(HasError(Run("test \"a\"\n  x = 1\ntest \"a\"\n  x = 2\n"), "重複"));
    CHECK(HasError(Run("test a\n  x = 1\n"), "テスト名"));
    CHECK(HasError(Run("class A\n  on Update\n    assert\n"), "式が必要"));
}

static void TestRecovery()
{
    // 壊れた行があっても後続の宣言は解析される
    Result r = Run(
        "class A\n"
        "  on Update\n"
        "    x = = 1\n"
        "    y = 2\n"
        "  on Draw\n"
        "    draw body\n",
        false);
    CHECK(!r.Diags.empty());
    const auto& m = r.Mod.Types[0].Members;
    CHECK(m.size() == 2);
    CHECK(m[0].Body.size() == 1 && m[0].Body[0]->Kind == Una2::StmtKind::Assign);
    CHECK(m[1].Name == "Draw" && m[1].Body.size() == 1);
}

int main(int argc, char** argv)
{
    if (argc >= 2)
    {
        std::ifstream f(argv[1], std::ios::binary);
        if (!f) { std::cerr << "ファイルを開けません: " << argv[1] << "\n"; return 2; }
        std::stringstream ss;
        ss << f.rdbuf();
        Result r = RunRaw(ss.str());
        std::cout << Una2::Dump(r.Mod);
        for (auto& d : r.Diags) std::cerr << argv[1] << ":" << d.Line << ":" << d.Col << ": error: " << d.Message << "\n";
        return r.Diags.empty() ? 0 : 1;
    }

    TestUserExample();
    TestClassMembers();
    TestGuardsChainUnits();
    TestChain();
    TestPrecedenceAndCalls();
    TestIfForWhile();
    TestSpawnAndObjectProps();
    TestTopLevelDecl();
    TestErrors();
    TestBraces();
    TestOpenAttribute();
    TestTypes();
    TestWaitTween();
    TestEventsAndSend();
    TestStateAndGo();
    TestEnumMatch();
    TestOptionalChain();
    TestInterpolation();
    TestRange();
    TestTimers();
    TestOnChange();
    TestDefaultAndNamedArgs();
    TestImportTagDataConst();
    TestWatchAssertTest();
    TestRecovery();

    if (g_fail == 0) std::cout << "OK: すべてのテストに成功\n";
    else std::cout << g_fail << " 件失敗\n";
    return g_fail == 0 ? 0 : 1;
}
