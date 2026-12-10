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

static Result Run(const std::string& src, bool validate = true)
{
    Result r;
    r.Mod = Una2::Parse(src, r.Diags);
    if (validate) Una2::Validate(r.Mod, r.Diags);
    return r;
}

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
        "  prop speed 2.5\n"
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

static void TestGuardsPipeUnits()
{
    Result r = Run(
        "class A\n"
        "  on Update dt\n"
        "    hero.alive? else return\n"
        "    input.jump? => hero.vel.y = 5\n"
        "    hp <= 0 => destroy self\n"
        "    let d = (t.pos - pos) |> normalize\n"
        "    cam.fov = 60deg\n"
        "    wait 0.5s\n");
    PrintDiags(r);
    CHECK(r.Diags.empty());
    const auto& b = r.Mod.Types[0].Members[0].Body;
    CHECK(b.size() == 6);
    CHECK(b[0]->Kind == Una2::StmtKind::GuardElse);
    CHECK(b[1]->Kind == Una2::StmtKind::Guard && b[1]->Action->Kind == Una2::StmtKind::Assign);
    CHECK(b[2]->Kind == Una2::StmtKind::Guard && b[2]->Action->Kind == Una2::StmtKind::Command);
    CHECK(b[3]->Kind == Una2::StmtKind::Let && b[3]->B->Kind == Una2::ExprKind::Pipe);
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
    CHECK(HasError(Run("class A\n\ton Create\n"), "タブ"));
    CHECK(HasError(Run("class A\n  on create\n    x = 1\n"), "'Create' のことですか"));
    CHECK(HasError(Run("class A\n  on damage n\n    x = 1\n"), "大文字"));
    CHECK(HasError(Run("class A\n  on Update\n    spawn E\n"), "on Create"));
    CHECK(HasError(Run("class A\n  on Draw\n    pos = 1\n"), "Draw"));
    CHECK(Run("class A\n  on Draw\n    let t = 1\n    t = 2\n").Diags.empty());
    CHECK(HasError(Run("class A\n  on Create\n    x = 1\n  on Create\n    x = 2\n"), "重複"));
    CHECK(HasError(Run("class A\n  prop x 1\n  prop x 2\n"), "重複"));
    CHECK(HasError(Run("class A\n      on Create\n    x = 1\n"), "インデント"));
    CHECK(HasError(Run("class A\n  on Update\n    x = (1 + \n"), ""));
    CHECK(HasError(Run("class A\n  on Update\n    else\n      x = 1\n"), "else"));
    CHECK(HasError(Run("class A\n  fn f\n    1 = 2\n"), "代入先"));
}

static void TestOpenAttribute()
{
    Result r = Run(
        "class A\n"
        "  <open>(0, 10)\n"
        "  prop speed 2.5\n"
        "  <open>(-1, 1) prop tilt float 0\n"
        "  <open>\n"
        "  prop label \"hi\"\n"
        "  prop plain 1\n");
    PrintDiags(r);
    CHECK(r.Diags.empty());
    const auto& m = r.Mod.Types[0].Members;
    CHECK(m.size() == 4);
    CHECK(m[0].Attrs.size() == 1 && m[0].Attrs[0].Name == "open" && m[0].Attrs[0].Args.size() == 2);
    CHECK(m[1].Attrs.size() == 1 && m[1].TypeName == "float");
    CHECK(m[2].Attrs.size() == 1 && m[2].Attrs[0].Args.empty());
    CHECK(m[3].Attrs.empty());

    CHECK(HasError(Run("class A\n  <open>(10, 0)\n  prop x 5\n"), "最小 < 最大"));
    CHECK(HasError(Run("class A\n  <open>(0, 10)\n  prop x 50\n"), "範囲外"));
    CHECK(HasError(Run("class A\n  <open>(0, 10)\n  prop x \"a\"\n"), "数値の prop"));
    CHECK(HasError(Run("class A\n  <open>(0, 10)\n  prop x bool true\n"), "int / float"));
    CHECK(HasError(Run("class A\n  <open>(0)\n  prop x 1\n"), "数値2つ"));
    CHECK(HasError(Run("class A\n  <slider>(0, 1)\n  prop x 1\n"), "未知の属性"));
    CHECK(HasError(Run("class A\n  <open>(0, 1)\n  fn f\n    x = 1\n"), "prop にだけ"));
    CHECK(HasError(Run("class A\n  <open>(0, 1\n  prop x 1\n"), ""));
}

static void TestTypes()
{
    CHECK(Run("class A\n  prop hp int 100\n  prop name string \"a\"\n  prop v vec3 (1, 2, 3)\n  prop c color (1, 0, 0)\n").Diags.empty());
    CHECK(HasError(Run("class A\n  prop hp int 1.5\n"), "型 int"));
    CHECK(HasError(Run("class A\n  prop v vec2 (1, 2, 3)\n"), "型 vec2"));
    CHECK(HasError(Run("class A\n  prop ok bool 1\n"), "型 bool"));
}

static void TestWaitTween()
{
    Result r = Run(
        "class A\n"
        "  on Create\n"
        "    wait 0.5s\n"
        "    wait until hp <= 0\n"
        "    tween position to (0, 5, 0) in 1s ease out\n"
        "    tween light.intensity to 0 in 2s\n");
    PrintDiags(r);
    CHECK(r.Diags.empty());
    const auto& b = r.Mod.Types[0].Members[0].Body;
    CHECK(b[0]->Kind == Una2::StmtKind::Wait && b[0]->Name.empty());
    CHECK(b[1]->Kind == Una2::StmtKind::Wait && b[1]->Name == "until" && b[1]->A->Kind == Una2::ExprKind::Binary);
    CHECK(b[2]->Kind == Una2::StmtKind::Tween && b[2]->B->Kind == Una2::ExprKind::Vec && b[2]->Ease == "out");
    CHECK(b[3]->Kind == Una2::StmtKind::Tween && b[3]->Ease.empty());

    CHECK(HasError(Run("class A\n  on Draw\n    wait 1s\n"), "wait"));
    CHECK(HasError(Run("class A\n  on Draw\n    tween x to 1 in 1s\n"), "tween"));
    CHECK(HasError(Run("class A\n  on Update\n    tween x to 1\n"), "'in'"));
    CHECK(HasError(Run("class A\n  on Update\n    tween x to 1 in 1s ease fast\n"), "ease"));
}

static void TestEventsAndSend()
{
    Result r = Run(
        "class Player\n"
        "  on Hit other\n"
        "    send other Damage 10\n"
        "  on Click\n"
        "    jump\n"
        "  on Key Space\n"
        "    jump\n"
        "  on Damage n\n"
        "    hp -= n\n");
    PrintDiags(r);
    CHECK(r.Diags.empty());
    const auto& m = r.Mod.Types[0].Members;
    CHECK(m.size() == 4);
    CHECK(m[0].Body[0]->Kind == Una2::StmtKind::Send && m[0].Body[0]->Name == "Damage" && m[0].Body[0]->Args.size() == 1);
    CHECK(m[2].Params.size() == 1 && m[2].Params[0] == "Space");
    CHECK(HasError(Run("class A\n  on Draw\n    send x Hi\n"), "send"));
}

static void TestStateAndGo()
{
    Result r = Run(
        "class Enemy\n"
        "  prop hp 100\n"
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
    CHECK(HasError(Run("class A\n  state S\n    prop x 1\n"), "on と fn だけ"));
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
        Result r = Run(ss.str());
        std::cout << Una2::Dump(r.Mod);
        for (auto& d : r.Diags) std::cerr << argv[1] << ":" << d.Line << ":" << d.Col << ": error: " << d.Message << "\n";
        return r.Diags.empty() ? 0 : 1;
    }

    TestUserExample();
    TestClassMembers();
    TestGuardsPipeUnits();
    TestPrecedenceAndCalls();
    TestIfForWhile();
    TestSpawnAndObjectProps();
    TestTopLevelDecl();
    TestErrors();
    TestOpenAttribute();
    TestTypes();
    TestWaitTween();
    TestEventsAndSend();
    TestStateAndGo();
    TestEnumMatch();
    TestOptionalChain();
    TestRecovery();

    if (g_fail == 0) std::cout << "OK: すべてのテストに成功\n";
    else std::cout << g_fail << " 件失敗\n";
    return g_fail == 0 ? 0 : 1;
}
