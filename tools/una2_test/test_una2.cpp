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
    CHECK(b[5]->Kind == Una2::StmtKind::Command && b[5]->Args[0]->Unit == "s");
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
    CHECK(HasError(Run("class A\n  on Foo\n    x = 1\n"), "未知のイベント"));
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
    TestRecovery();

    if (g_fail == 0) std::cout << "OK: すべてのテストに成功\n";
    else std::cout << g_fail << " 件失敗\n";
    return g_fail == 0 ? 0 : 1;
}
