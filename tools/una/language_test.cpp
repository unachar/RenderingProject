// UNA language behaviour: every check compiles a script and looks at what the VM returns.
#include "harness.h"
#include <fstream>
#include "scripting/unavalues.h"

using namespace UnaTest;

static void Operators()
{
    Expect("int", "return 2 + 3 * 4 - 10 / 3 % 2;", "13");
    Expect("int", "return 1 << 4 | 3;", "19");
    Expect("int", "return 7 & 3 ^ 1;", "2");
    Expect("int", "return ~0;", "-1");
    Expect("int", "return -16 >> 2;", "-4");
    Expect("int", "return 0xFF + 0b101;", "260");
    Expect("int", "return 0xFFFFFFFF;", "-1");
    Expect("int", "return -2147483648;", "-2147483648");
    ExpectError("int", "return 2147483648;", "範囲外");
    ExpectError("int", "return 99999999999;", "範囲外");
    ExpectError("int", "return 0xZZ;", "整数リテラル");
    Expect("int", "int a = 17; a %= 5; a <<= 3; a |= 1; a ^= 3; a &= 0x1F; a >>= 1; return a;", "9");
    Expect("float", "float a = 5.5f; a %= 2.0f; return a;", "1.5");
    ExpectError("float", "float a = 1.0; a |= 1; return a;", "ビット演算");
    ExpectError("int", "return 1.0 & 2;", "ビット演算");
    ExpectError("int", "int n = 40; return 1 << n;", "シフト量");
    Expect("bool", "return 1 < 2 && 2 < 3 || false;", "true");
    Expect("bool", "return 5 & 1 == 1;", "!3:10 ビット演算は int どうしにのみ使用できます（条件をつなぐなら '&&' か '||' です）");
    ExpectError("int", "return 1 / 0;", "除算");
    ExpectError("int", "return 2147483647 + 1;", "オーバーフロー");
    Expect("float", "return 1.0f / 0.0f;", "0");
}

static void Conditional()
{
    Expect("int", "int a = 3; return a > 2 ? 10 : 20;", "10");
    Expect("string", "int a = 0; return a > 0 ? \"plus\" : a < 0 ? \"minus\" : \"zero\";", "zero");
    Expect("float", "return true ? 1 : 2.5f;", "1");
    Expect("float", "return (false ? 1 : 2.5f) + 3;", "5.5");
    Expect("int", "int n = 0; false ? n++ : n--; return n;", "-1");
    ExpectError("int", "return true ? 1 : \"a\";", "型が違います");
    ExpectError("int", "return true ? 1;", "':'");
    // Constant folding must not join the last value of one branch with what follows.
    Expect("int", "bool b = true; return (b ? 1 : 2) + 3;", "4");
    Expect("int", "bool b = false; return 10 * (b ? 1 : 2) + 3;", "23");
    Expect("bool", "Transform t = true ? null : transform; return t == null;", "true");
}

static void Loops()
{
    Expect("int", "int n = 0; do { n++; } while (n < 5); return n;", "5");
    Expect("int", "int n = 0; do n++; while (false); return n;", "1");
    Expect("int", "int n = 0, s = 0; return s;", "!3:10 ローカル変数宣言の末尾に ';' が必要です");
    Expect("int", "int n = 0; int s = 0; do { n++; if (n == 2) continue; if (n > 4) break; s += n; } while (true); return s;", "8");
    Expect("int", "int[] a = [3, 4, 5]; int s = 0; for (int v : a) s += v; return s;", "12");
    Expect("int", "int[] a = [3, 4, 5]; int s = 0; foreach (auto v in a) { if (v == 4) continue; s += v; } return s;", "8");
    Expect("int", "int[] a = [1, 2]; int n = 0; foreach (int v in a) { n += v; if (a.Length < 5) a.Add(v + 10); } return n;", "47");
    Expect("float", "int[] a = [1, 2]; float s = 0.5; for (float v : a) s += v; return s;", "3.5");
    ExpectError("int", "for (int v : 5) {} return 0;", "配列を指定");
    ExpectError("int", "foreach (int i = 0; i < 3; i++) {} return 0;", "foreach");
    Expect("int", "int s = 0; for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) { if (j == 1) break; s += i; } return s;", "3");
}

static void Arrays()
{
    Expect("int[]", "int[] a = [1, 2, 3]; a[1] = 20; return a;", "[1, 20, 3]");
    Expect("int[]", "int[] a = {1, 2, 3,}; return a;", "[1, 2, 3]");
    Expect("float[]", "auto a = [1, 2.5f]; return a;", "[1, 2.5]");
    Expect("float[]", "float[] a = [1, 2]; return a;", "[1, 2]");
    Expect("int", "int[] a; return a.Length;", "0");
    Expect("int[]", "return new int[3];", "[0, 0, 0]");
    Expect("string[]", "string[] a = string[](2); a[0] = \"x\"; return a;", "[x, ]");
    Expect("int[]", "return new int[] {4, 5};", "[4, 5]");
    Expect("int", "int[] a = [1, 2, 3]; int i = 0; a[i++] += 10; return a[0] * 100 + i;", "1101");
    Expect("int", "int[] a = [5]; int old = a[0]++; return old * 10 + a[0];", "56");
    Expect("int", "int[] a = [5]; return ++a[0];", "6");
    Expect("int", "int[] a = [1, 2]; int b = a[1] = 7; return b + a[1];", "14");
    Expect("float3[]", "float3[] a = [float3(1.0)]; a[0].y += 2.0; a[0].z = 9; return a;", "[(1.000, 3.000, 9.000)]");
    Expect("float", "float2[] a = [float2(1.0, 2.0)]; return a[0].x = 4.0;", "4");
    Expect("float", "float2[] a = [float2(1.0, 2.0)]; float old = a[0].y++; return old * 10 + a[0].y;", "23");
    Expect("int[]", "int[] a = [3, 1, 2]; a.Sort(); a.Reverse(); a.Add(9); a.Insert(0, 7); a.RemoveAt(1); return a;", "[7, 2, 1, 9]");
    Expect("string", "string[] a = [\"b\", \"a\"]; a.Sort(); return a.Join(\"-\");", "a-b");
    Expect("bool", "string[] a = [\"b\", \"a\"]; string part = \"a\"; return a.Contains(part + \"\") && a.IndexOf(\"b\") == 0 && !a.Remove(\"z\");", "true");
    Expect("int", "int[] a = [1, 2]; int[] b = a; b.Add(3); int[] c = a.Copy(); c.Add(4); return a.Length * 10 + c.Length;", "34");
    Expect("int", "int[] a = [1, 2]; return a.Pop() * 10 + a.Length;", "21");
    ExpectError("int", "int[] a = [1]; return a[1];", "添字: 1, 要素数: 1");
    ExpectError("int", "int[] a = [1]; return a[-1];", "範囲外");
    ExpectError("int", "int[] a; return a.Pop();", "空の配列");
    ExpectError("int", "int[] a = [1]; a.Resize(2000000); return 0;", "大きすぎ");
    ExpectError("int", "return (new int[-1]).Length;", "0 以上");
    ExpectError("int", "int[] a = [\"x\"]; return 0;", "配列の要素");
    ExpectError("int", "auto a = []; return 0;", "空の配列");
    ExpectError("int", "auto a = [1, \"x\"]; return 0;", "そろえて");
    ExpectError("int", "Transform[] a; return 0;", "Entity[]");
    ExpectError("int", "int[][] a; return 0;", "配列の配列");
    ExpectError("int", "int[] a; return a.Lenght;", "もしかして 'Length'");
    ExpectError("int", "int[] a = [1]; return a[0.5];", "添字には int");
    ExpectError("int", "string s = \"abc\"; return s[0];", "Substring");
    ExpectError("int", "int a = 1; return a[0];", "配列ではない");
    Expect("int", "return Sum([1, 2, 3]) + Sum([]);", "6", "int Sum(int[] values) { int s = 0; foreach (int v in values) s += v; return s; }");
    Expect("float[]", "return Make(true);", "[]", "float[] Make(bool empty) { return empty ? [] : [1.0]; }");
    Expect("int", "g.Add(4); return g.Length;", "3", "int[] g = [1, 2];");
    Expect("int", "g.Add(4); return g.Length;", "1", "int[] g;");
    ExpectError("int", "return 0;", "公開できません", "@editable int[] g;");
}

static void ArrayLifetime()
{
    // Arrays and strings that globals or sleeping coroutines hold survive collection; the rest are dropped.
    Script script(R"(
        int[] kept = [1, 2, 3];
        string[] names = [];
        string log = "";
        coroutine Hold() { int[] mine = [7, 8]; string text = "t" + 5; wait(1000); log = text + mine[1]; }
        void OnStart() { Hold(); names.Add("n" + 1); }
        void OnUpdate(float dt) { for (int i = 0; i < 40; i++) { int[] t = new int[4]; t[0] = i; string s = "tmp" + i; log = s; } }
        int Check() { return kept[2] * 100 + names.Length; }
        string Name() { return names[0]; }
    )");
    Una::VirtualMachine::InvokeOnStart(script.Runtime, script.Self);
    for (int i = 0; i < 50; ++i)
    {
        Una::VirtualMachine::InvokeOnUpdate(script.Runtime, script.Self, 0.01f);
    }
    Check(script.Call("Check") == "301" && script.Call("Name") == "n1", "arrays referenced by globals survive");
    Check(script.Runtime.Arrays.size() < 200 && script.Runtime.ArrayElements < 1000, "unused arrays are collected");
    Una::VirtualMachine::InvokeOnUpdate(script.Runtime, script.Self, 2000.0f);
    Check(Una::VirtualMachine::FormatValueToString(script.Runtime, script.Runtime.Globals[2]) == "t58",
          "a sleeping coroutine keeps its arrays and strings");
    Check(!script.Runtime.HasRuntimeError, script.Runtime.RuntimeErrorMessage);
}

static void Enums()
{
    const std::string state = "enum State { Idle, Run = 5, Jump }\nState current = State::Run;";
    Expect("int", "return State::Jump;", "6", state);
    Expect("string", "switch (current) { case State::Idle: return \"idle\"; case State::Run: return \"run\"; } return \"?\";", "run", state);
    Expect("bool", "State next = State::Idle; next = State::Jump; return next == State::Jump && next != current;", "true", state);
    Expect("int", "State[] all = [State::Idle, State::Jump]; return all[1];", "6", state);
    ExpectError("int", "return State::Rnu;", "もしかして 'Run'", state);
    ExpectError("int", "return 0;", "重複", "enum A { X, X }");
    ExpectError("int", "return 0;", "組み込みの名前", "enum Math { X }");
    ExpectError("int", "return 0;", "項目がありません", "enum A { }");
    ExpectError("int", "switch (1) { case State::Run: return 1; case 5: return 2; } return 0;", "重複", state);
    Expect("int", "switch (3) { case kA: return 1; case kB: return 2; } return 0;", "2", "const int kA = 1; const int kB = 3;");
    Expect("int", "return Next(State::Idle);", "5", state + "State Next(State s) { return s == State::Idle ? State::Run : State::Idle; }");
    Script editable("enum Mode { Off, On }\n@editable Mode mode = Mode::On;");
    Check(editable.Compiled && editable.Program->EditableProperties.size() == 1 &&
              editable.Program->EditableProperties[0].EnumMembers.size() == 2 &&
              editable.Program->EditableProperties[0].DefaultValue.IntValue == 1,
          "an @editable enum exposes its members and default");
}

static void Functions()
{
    const std::string add = "float Add(float a, float b = 2.0f, int c = 3) { return a + b + c; }";
    Expect("float", "return Add(1);", "6", add);
    Expect("float", "return Add(1, 10);", "14", add);
    Expect("float", "return Add(1, 10, 100);", "111", add);
    ExpectError("float", "return Add();", "期待: 1〜3", add);
    ExpectError("float", "return Add(1, 2, 3, 4);", "期待: 1〜3", add);
    ExpectError("int", "return 0;", "既定値が必要", "void G(int a = 1, int b) {}");
    // A default value sees globals, never the caller's locals.
    Expect("int", "int g = 50; return Get() + g;", "57", "int g = 7; int Get(int v = g) { return v; }");
    // Overloads look at argument types through nested calls.
    Expect("float", "return Math::Length(Math::Lerp(float3(0.0), float3(2.0, 0.0, 0.0), 0.5));", "1");
    Expect("float", "return Math::Lerp(0, 10, 0.5) + Math::Length(Math::Normalize(Math::Lerp(float3(0.0), float3(2.0), 0.5)));", "6");
    std::string nested = "float3(1.0)";
    for (int i = 0; i < 24; ++i)
    {
        nested = "Math::Lerp(" + nested + ", float3(1.0), 0.5)";
    }
    Expect("float3", "return " + nested + ";", "(1.000, 1.000, 1.000)");
    ExpectError("float", "return Math::Sin(\"a\");", "渡した型: string");
    ExpectError("float", "return Math::Sinn(1.0);", "もしかして 'Sin'");
    ExpectError("float", "return Ad(1.0);", "もしかして 'Add'", add);
    ExpectError("float", "float speed = 1; return sped;", "もしかして 'speed'");
    ExpectError("float", "return 0;", "もしかして 'float'", "flaot x;");
    ExpectError("float", "return float3(1.0).Length;", "Length()");
}

static void Text()
{
    Expect("string", "int hp = 3; float t = 1.23456; return $\"HP {hp}/{hp * 2} t={t:2} {{x}}\";", "HP 3/6 t=1.23 {x}");
    Expect("string", "return $\"\";", "");
    Expect("string", "return $\"{1}{2}\";", "12");
    Expect("string", "return $\"{(true ? \"a\" : \"b\")} {Math::MaxInt(2, 5)}\\n\";", "a 5\n");
    Expect("string", "float3 p = float3(1.0, 2.0, 3.0); return $\"{p.x:0}, {p}\";", "1, (1.000, 2.000, 3.000)");
    ExpectError("string", "return $\"{nope}\";", "3:11 未定義の識別子 'nope'");
    ExpectError("string", "return $\"{1\";", "閉じられていません");
    ExpectError("string", "return $\"{}\";", "式がありません");
    ExpectError("string", "return $\"{1 2}\";", "余分な");
    ExpectError("string", "return $\"{1.0:x}\";", "桁数");
    Expect("int", "return \"あいう\".Length;", "3");
    Expect("string", "return \"あいうえお\".Substring(1, 2);", "いう");
    Expect("string", "return \"abc\".Substring(5);", "");
    Expect("int", "return \"あいう\".IndexOf(\"う\");", "2");
    Expect("string", "return \" a b \".Trim().ToUpper().Replace(\" \", \"_\");", "A_B");
    Expect("string[]", "return \"a,b,,c\".Split(\",\");", "[a, b, , c]");
    Expect("float", "return \"12\".ToInt() + \" 0.5x\".ToFloat() + \"abc\".ToInt();", "12.5");
    Expect("bool", "string s = \"player_01\"; return s.StartsWith(\"player\") && s.EndsWith(\"01\") && s.Contains(\"_\");", "true");
    ExpectError("string", "return \"abc\".Substring(-1);", "0 以上");
    Expect("string", "return \"score \" + 12345.6f;", "score 12345.6");
    Expect("string", "string s = \"a\"; s += 1; s += \"b\"; return s;", "a1b");
}

static void Vectors()
{
    Expect("float2", "float3 v = float3(1.0, 2.0, 3.0); return v.xz;", "(1.000, 3.000)");
    Expect("float3", "return float4(1.0, 2.0, 3.0, 4.0).bgr;", "(3.000, 2.000, 1.000)");
    Expect("float4", "return float2(1.0, 2.0).xyxy * 2;", "(2.000, 4.000, 2.000, 4.000)");
    ExpectError("float2", "return float2(1.0, 2.0).xz;", "存在しません");
    ExpectError("float2", "float3 v = float3(1.0); v.xy = float2(0.0, 0.0); return v.xy;", "読み取り専用");
    Expect("float3", "transform.Position = float3(1.0, 2.0, 3.0); transform.Position.y += 5; return transform.Position;", "(1.000, 7.000, 3.000)");
    Expect("float3", "return -float3(1.0, 2.0, 3.0) / 2;", "(-0.500, -1.000, -1.500)");
}

static void MathLibrary()
{
    Expect("int", "return Math::MinInt(3, -2) + Math::MaxInt(3, 9) + Math::ClampInt(50, 0, 10) + Math::AbsInt(-4);", "21");
    Expect("float", "return Math::Remap(5, 0, 10, 100, 200);", "150");
    Expect("float", "return Math::Remap(50, 0, 10, 100, 200);", "200");
    // Two half steps equal one full step.
    Expect("bool", "float a = Math::Damp(0, 1, 3, 0.1); float b = Math::Damp(Math::Damp(0, 1, 3, 0.05), 1, 3, 0.05); return Math::Abs(a - b) < 0.0001;", "true");
    Expect("bool", R"(
        float low = 0; float high = 0; float step = 0; float before = Math::PerlinNoise(0.0, 0.37);
        for (int i = 1; i < 2000; i++) {
            float n = Math::PerlinNoise(i * 0.01f, 0.37f);
            low = Math::Min(low, n); high = Math::Max(high, n); step = Math::Max(step, Math::Abs(n - before)); before = n;
        }
        return low < -0.3 && high > 0.3 && low >= -1 && high <= 1 && step < 0.05 && Math::PerlinNoise(3, 4) == 0;)", "true");
}

static void Warnings()
{
    const auto warns = [](const std::string& source, const std::string& part) {
        Script script(source);
        Check(script.Compiled && script.HasWarning(part), "expected warning '" + part + "' in: " + source + " " + script.FirstError());
    };
    const auto quiet = [](const std::string& source) {
        Script script(source);
        std::string text;
        for (const auto& d : script.Diagnostics) text += d.Message + " ";
        Check(script.Compiled && script.Diagnostics.empty(), "expected no warnings in: " + source + "\n   " + text);
    };
    warns("void OnStart() { int unused = 3; }", "'unused' の値は使われていません");
    warns("void OnStart() { int x = 0; x += 1; }", "使われていません");
    quiet("void OnStart() { int x = 0; x += 1; Debug::Log(x); }");
    quiet("void OnStart() { if (auto t = GetComponent<Transform>()) { Debug::Log(1); } int _ignored = 1; }");
    warns("int F() { return 1; Debug::Log(2); return 3; } void OnStart() { F(); }", "到達しません");
    warns("void OnStart() { bool a = false; if (a = true) { Debug::Log(a); } }", "'=='");
    warns("float x = 1 / 2;", "切り捨て");
    quiet("float x = 1.0f / 2; int y = 7 / 2;");
    warns("void OnStart() { while (true) { Debug::Log(1); } }", "終わりません");
    warns("void OnStart() { for (;;) {} }", "終わりません");
    quiet("coroutine Blink() { while (true) { wait(1); } } void OnStart() { Blink(); }");
    quiet("void OnStart() { while (true) { if (self == null) break; return; } }");
    warns("void Update() {}", "'OnUpdate'");
    warns("void OnUpdat(float dt) { }", "'OnUpdate'");
    warns("void onStart() { }", "'OnStart'");
    quiet("void Start() {} void OnStart() { Start(); }");
    quiet("void OnTriggerEnter(Entity e) {} void OnTriggerExit(Entity e) {} void OnTriggerStay(Entity e) {}");
    warns("int a = b + 1; int b = 3;", "まだ初期化されていない");
    Script order("int a = Get(); int b = 3; int Get() { return b; }");
    Check(order.Call("Get") == "3", "a later global is typed before its initializer runs");
}

static void ConstantFolding()
{
    const auto count = [](const std::string& body, Una::OpCode op) {
        Script script("float F(float x) { return " + body + "; }");
        Check(script.Compiled, script.FirstError());
        return std::count_if(script.Program->Instructions.begin(), script.Program->Instructions.end(),
                             [op](const Una::Instruction& i) { return i.Op == op; });
    };
    Check(count("x * (2 * 3.0f + 1)", Una::OpCode::MulFloat) == 1, "constants are folded");
    Check(count("x * 2", Una::OpCode::IntToFloat) == 0, "int constants convert at compile time");
    Check(count("x + 1 + 2", Una::OpCode::AddFloat) == 2, "float addition is not reassociated");
    Expect("float3", "return float3(1, 2 + 3, -4);", "(1.000, 5.000, -4.000)");
    Expect("string", "return \"a\" + \"b\" + \"c\";", "abc");
    Expect("int", "int i = 0; while (i < 3) { i = i + 1; } return 1 + 2 + i;", "6");
}

// The same random expression with literals (folded by the compiler) and with globals (run by the VM).
static void FoldingMatchesVm()
{
    uint32_t seed = 12345;
    const auto random = [&](uint32_t limit) {
        seed = seed * 1664525u + 1013904223u;
        return (seed >> 12) % limit;
    };
    const char* const values[] = {"7", "3", "0", "1", "12", "31"};
    const char* const operators[] = {"+", "-", "*", "/", "%", "&", "|", "^", "<<", ">>"};
    const std::string globals = "int g0 = 7; int g1 = 3; int g2 = 0; int g3 = 1; int g4 = 12; int g5 = 31;";
    int compared = 0;
    for (int round = 0; round < 3000; ++round)
    {
        std::string literal = "7", variable = "g0";
        const bool real = random(2) == 0;
        for (int i = 0; i < 4; ++i)
        {
            const uint32_t v = random(6);
            const std::string op = operators[random(real ? 4 : 10)];
            const bool left = random(2) == 0;
            const std::string suffix = real && random(2) ? "f" : "";
            const std::string l = std::string(values[v]) + suffix;
            const std::string g = suffix.empty() ? "g" + std::to_string(v) : "float(g" + std::to_string(v) + ")";
            literal = left ? "(" + literal + " " + op + " " + l + ")" : "(" + l + " " + op + " " + literal + ")";
            variable = left ? "(" + variable + " " + op + " " + g + ")" : "(" + g + " " + op + " " + variable + ")";
        }
        const std::string type = "string";
        const auto folded = Eval(type, "return \"\" + " + literal + ";", globals);
        const auto executed = Eval(type, "return \"\" + " + variable + ";", globals);
        ++compared;
        if (folded != executed)
        {
            Check(false, literal + " folded to " + folded + ", the VM gives " + executed);
            return;
        }
    }
    Check(compared == 3000, "folding matches the VM");
}

static void HotReload()
{
    Script before("int[] a = [1]; int[] b = []; string[] names = [\"x\"]; string s = \"\"; void OnStart() { b = a; a.Add(2); names.Add(\"n\" + 3); s = \"t\" + 4; }");
    before.Call("OnStart");
    Script after("string s; string[] names; int[] b; int[] a; int Push() { a.Add(9); return b.Length; }");
    Una::Values::Transfer transfer(before.Runtime.StringPool, before.Runtime.Arrays);
    for (const auto& target : after.Program->Globals)
    {
        for (const auto& source : before.Program->Globals)
        {
            if (source.Name == target.Name)
            {
                auto value = before.Runtime.Globals[source.Slot];
                Check(transfer.Move(value, after.Runtime), "value moves to the recompiled script");
                after.Runtime.Globals[target.Slot] = value;
            }
        }
    }
    const auto text = [&](size_t slot) {
        return Una::VirtualMachine::FormatValueToString(after.Runtime, after.Runtime.Globals[slot]);
    };
    Check(text(0) == "t4" && text(1) == "[x, n3]" && text(2) == "[1, 2]", "strings and arrays survive a hot reload");
    Check(after.Call("Push") == "3", "variables that shared an array still share it");
}

static void DebugNames()
{
    Script script("void OnUpdate(float dt) {\n int a = 1;\n { int b = 2;\n Debug::Log(b); }\n { int c = 3;\n Debug::Log(c); }\n Debug::Log(a);\n}");
    const auto names = [&](int line) {
        script.Runtime.BreakLine = line;
        script.Runtime.DebugFrame = {};
        Una::VirtualMachine::InvokeOnUpdate(script.Runtime, script.Self, 0.5f);
        std::string text;
        const auto& frame = script.Runtime.DebugFrame;
        if (frame.Function < 0) return std::string("not stopped");
        for (const auto& local : script.Program->Functions[frame.Function].Locals)
        {
            if (frame.Ip >= local.BeginIp && frame.Ip < local.EndIp)
            {
                text += local.Name + "=" + Una::VirtualMachine::FormatValueToString(script.Runtime, frame.Values[frame.Base + local.Slot]) + " ";
            }
        }
        return text;
    };
    Check(names(4) == "dt=0.5 a=1 b=2 ", "locals in the first block: " + names(4));
    Check(names(6) == "dt=0.5 a=1 c=3 ", "the second block reuses the slot: " + names(6));
    Check(names(7) == "dt=0.5 a=1 ", "after the blocks: " + names(7));
}

// Every example in the language reference compiles without errors or warnings.
static void Documentation()
{
    std::ifstream file(UNA_LANGUAGE_REFERENCE);
    std::string line, code;
    int examples = 0, number = 0, first = 0;
    bool inside = false;
    while (std::getline(file, line))
    {
        ++number;
        if (!inside && line == "```una")
        {
            inside = true;
            code.clear();
            first = number + 1;
        }
        else if (inside && line == "```")
        {
            inside = false;
            ++examples;
            Script script(code);
            std::string problems;
            for (const auto& d : script.Diagnostics)
            {
                problems += "\n   " + std::to_string(d.Line + first - 1) + ": " + d.Message;
            }
            Check(script.Compiled && problems.empty(), "the example at line " + std::to_string(first) + problems);
            if (script.Compiled)
            {
                Una::VirtualMachine::InvokeOnStart(script.Runtime, script.Self);
                Una::VirtualMachine::InvokeOnUpdate(script.Runtime, script.Self, 0.1f);
                Check(!script.Runtime.HasRuntimeError, "the example at line " + std::to_string(first) + " runs: " +
                                                           script.Runtime.RuntimeErrorMessage);
            }
        }
        else if (inside)
        {
            code += line + "\n";
        }
    }
    Check(examples >= 5, "the language reference has examples");
}

int main()
{
    Documentation();
    FoldingMatchesVm();
    DebugNames();
    HotReload();
    Operators();
    Conditional();
    Loops();
    Arrays();
    ArrayLifetime();
    Enums();
    Functions();
    Text();
    Vectors();
    MathLibrary();
    Warnings();
    ConstantFolding();
    std::printf("%d checks, %d failed\n", g_Checks, g_Failures);
    return g_Failures != 0;
}
