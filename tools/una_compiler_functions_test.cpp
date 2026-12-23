// From the repo root in an x64 Native Tools Command Prompt:
// cl /nologo /std:c++20 /O2 /EHsc /utf-8 /Itools\UnaLanguage\Server /Isource ^
//    tools\una_compiler_functions_test.cpp source\scripting\unaapi.cpp ^
//    source\scripting\unalexer.cpp source\scripting\unacompiler.cpp /Fe:una_compiler_functions_test.exe
// Pass --bench for compile times. The forward/backward call ring is compiled, never executed.
#include "scripting/unacompiler.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string_view>

using namespace Una;

static void Check(bool ok, const char* message)
{
    if (!ok)
    {
        std::fprintf(stderr, "FAIL: %s\n", message);
        std::exit(1);
    }
}

static std::string Helpers(int count)
{
    std::string script;
    for (int i = 0; i < count; ++i)
    {
        script += "void __bpx_" + std::to_string(i) + "_0() { __bpx_" + std::to_string((i + 1) % count) + "_0(); }\n";
    }
    return script;
}

static void CheckCalls(int count)
{
    const auto script = Helpers(count) + R"(
auto seed = ReadInitialValueForPlayer();
void OnStart() { Flash(); __init_globals(); }
void OnUpdate(float dt) {}
void OnFixedUpdate() {}
void OnDestroy() {}
void OnCollisionEnter(Entity other, float3 point, float3 normal) {}
void OnTriggerStay(Entity other) {}
coroutine Flash() { wait(0.25f); }
int ReadInitialValueForPlayer() { return 42; }
)";
    CompiledProgram program;
    std::vector<Diagnostic> diagnostics;
    Check(Compiler::Compile(script, program, diagnostics) && diagnostics.empty(), "valid script");
    Check(program.OnStartFunctionIndex == count && program.OnUpdateFunctionIndex == count + 1 &&
          program.OnUpdateTakesDeltaTime && program.OnFixedUpdateFunctionIndex == count + 2 &&
          !program.OnFixedUpdateTakesDeltaTime && program.OnDestroyFunctionIndex == count + 3, "lifecycle");
    const auto collision = program.GetContactCallback(ContactCallback::CollisionEnter);
    const auto trigger = program.GetContactCallback(ContactCallback::TriggerStay);
    Check(collision.FunctionIndex == count + 4 && collision.ArgumentCount == 3 &&
          trigger.FunctionIndex == count + 5 && trigger.ArgumentCount == 1 &&
          program.GetContactCallback(ContactCallback::TriggerExit).FunctionIndex == -1, "contact callbacks");
    Check(program.Globals.at(0).Type == ValueType::Int && program.InitGlobalsFunctionIndex == count + 8,
          "inferred global and synthetic function");
    auto checkCall = [&](int caller, OpCode op, int target) {
        const auto& inst = program.Instructions.at(program.Functions.at(caller).EntryIp);
        Check(inst.Op == op && inst.OperandA == static_cast<uint32_t>(target), "call target");
    };
    checkCall(program.InitGlobalsFunctionIndex, OpCode::CallUser, count + 7);
    checkCall(count, OpCode::Schedule, count + 6);
    const auto& init = program.Instructions.at(program.Functions.at(count).EntryIp + 1);
    Check(init.Op == OpCode::CallUser && init.OperandA == static_cast<uint32_t>(count + 8), "synthetic call");
    for (int i = 0; i < count; ++i)
    {
        checkCall(i, OpCode::CallUser, (i + 1) % count);
    }
}

static void CheckDiagnosticsMatch(const std::vector<Diagnostic>& actual, const std::vector<Diagnostic>& expected)
{
    Check(actual.size() == expected.size(), "diagnostic count");
    for (size_t i = 0; i < actual.size(); ++i)
    {
        Check(actual[i].Line == expected[i].Line && actual[i].Column == expected[i].Column &&
              actual[i].IsWarning == expected[i].IsWarning && actual[i].Message == expected[i].Message,
              "diagnostic mismatch");
    }
}

static void CheckDiagnostics()
{
    // Padding follows the failure sites, so source positions must remain identical.
    const std::string invalid = "int Same() { return 1; }\nvoid Same(int x) {}\n"
                                "void Test() { Same(); Unknown(); }\nint bad = __init_globals();\n";
    CompiledProgram program;
    std::vector<Diagnostic> expected;
    std::vector<Diagnostic> actual;
    Check(!Compiler::Compile(invalid, program, expected) && !expected.empty(), "invalid declarations");
    Check(!Compiler::Compile(invalid + Helpers(256), program, actual), "invalid padded declarations");
    CheckDiagnosticsMatch(actual, expected);
    const auto shadow = "int __init_globals() { return 2; }\nauto x = __init_globals();\n"
                        "int Query() { return __init_globals(); }\n" + Helpers(256);
    Check(Compiler::Compile(shadow, program, actual) && actual.empty() && program.InitGlobalsFunctionIndex == 258 &&
          program.Instructions.at(0).Op == OpCode::CallUser && program.Instructions.at(0).OperandA == 0 &&
          program.Globals.at(0).Type == ValueType::Int, "user function must precede synthetic declaration");
    const auto& query = program.Instructions.at(program.Functions.at(1).EntryIp);
    Check(query.Op == OpCode::CallUser && query.OperandA == 0, "synthetic function must not replace user binding");
}

static void CheckConversions()
{
    CompiledProgram program;
    std::vector<Diagnostic> actual;
    Check(Compiler::Compile(R"(float score = 1;
void ReceiveAmount(float amount) {}
void Example() {
    Transform handle = self;
    transform.Position = float3(1.0f, 2, 3);
    ReceiveAmount(1);
}
)", program, actual) && actual.size() == 1 && actual[0].IsWarning && actual[0].Line == 4,
          "valid conversions, with one unused variable");
    const auto countOp = [&](OpCode op) {
        return std::count_if(program.Instructions.begin(), program.Instructions.end(),
                             [op](const Instruction& inst) { return inst.Op == op; });
    };
    // The four int literals become float constants at compile time; a component needs the entity at run time.
    Check(countOp(OpCode::IntToFloat) == 0 && countOp(OpCode::GetComponentEntity) == 1 &&
              std::none_of(program.Constants.begin(), program.Constants.end(),
                           [](const Value& value) { return value.Type == ValueType::Int; }),
          "implicit conversions of literals are folded");

    const std::string invalid = R"(float invalidGlobal = "bad";
void ReceiveAmount(float amount) {}
void Example() {
    int localValue = "bad";
    if (int flagValue = "bad") {}
    transform.Position = false;
    ReceiveAmount("bad");
    float3 wrong = float3("bad", 0, 0);
    float3 wrongSingle = float3("bad");
    float4 wrongPair = float4(float3(1), "bad");
}
)";
    const std::vector<Diagnostic> expected = {
        {1, 7, false, "グローバル変数 'invalidGlobal' の初期化 で型が一致しません（期待: float, 実際: string）"},
        {4, 9, false, "変数 'localValue' の初期化 で型が一致しません（期待: int, 実際: string）"},
        {5, 5, false, "if 条件内の変数 'flagValue' で型が一致しません（期待: int, 実際: string）"},
        {6, 24, false, "Position への代入 で型が一致しません（期待: float3, 実際: bool）"},
        {7, 5, false, "関数 'ReceiveAmount' の引数 で型が一致しません（期待: float, 実際: string）"},
        {8, 20, false, "ベクトルコンストラクタ引数 で型が一致しません（期待: float, 実際: string）"},
        {9, 26, false, "ベクトルコンストラクタ で型が一致しません（期待: float, 実際: string）"},
        {10, 24, false, "float4(float3, float) で型が一致しません（期待: float, 実際: string）"},
    };
    Check(!Compiler::Compile(invalid, program, actual), "invalid conversions");
    CheckDiagnosticsMatch(actual, expected);
}

static void CheckNestedSignatures()
{
    // The global initializer and the body both call forward, on opposite sides of __init_globals registration.
    const std::string declarations =
        "float ApplyScaleToTarget(float scale, Transform target) { return scale; }\n"
        "coroutine ScheduleAfterDelay(float delay) { wait(delay); }\n";
    const auto valid = "auto seed = ApplyScaleToTarget(ApplyScaleToTarget(1,self),self);\n"
                       "void Invoke() { ScheduleAfterDelay(ApplyScaleToTarget(2,self)); }\n" + declarations;
    CompiledProgram program;
    std::vector<Diagnostic> diagnostics;
    Check(Compiler::Compile(valid, program, diagnostics) && diagnostics.empty(), "nested calls");
    const auto countCalls = [&](OpCode op, uint32_t target, uint16_t arity) {
        return std::count_if(program.Instructions.begin(), program.Instructions.end(), [=](const Instruction& inst) {
            return inst.Op == op && inst.OperandA == target && inst.OperandB == arity;
        });
    };
    Check(program.Globals.at(0).Type == ValueType::Float && countCalls(OpCode::CallUser, 1, 2) == 3 &&
          countCalls(OpCode::Schedule, 2, 1) == 1, "nested function and coroutine signatures");

    const auto invalid = "void Invoke() { ApplyScaleToTarget(1); ApplyScaleToTarget(2,self,3); }\n" + declarations;
    Check(!Compiler::Compile(invalid, program, diagnostics), "invalid call arity");
    CheckDiagnosticsMatch(diagnostics, {
        {1, 17, false, "関数 'ApplyScaleToTarget' の引数数が一致しません（期待: 2, 実際: 1）"},
        {1, 40, false, "関数 'ApplyScaleToTarget' の引数数が一致しません（期待: 2, 実際: 3）"},
    });
    Check(countCalls(OpCode::CallUser, 1, 2) == 2 && program.Constants.size() == 3 &&
          program.Constants.at(1).Type == ValueType::Transform, "default missing argument and ignore surplus");
}

static void CheckLiteralPool(size_t count)
{
    // Editable defaults are interned before global initializers, not in source order.
    std::string script = "string delayed = \"deferred\";\n@editable string title = \"既定\";\nvoid Show() {\n";
    std::vector<std::string> expected{"", "既定", "deferred"};
    for (size_t i = 0; i < count; ++i)
    {
        // Interleave long text before and after the filter starts, including vector growth.
        const auto label = "msg" + std::to_string(i) + (i % 17 == 0 ? std::string(160, 'x') : "");
        expected.push_back(label);
        script += "Debug::Log(\"" + label + "\");\n";
    }
    for (const auto& label : expected)
    {
        script += "Debug::Log(\"" + label + "\");\n";
    }

    CompiledProgram program;
    std::vector<Diagnostic> diagnostics;
    Check(Compiler::Compile(script + "}\n", program, diagnostics) && diagnostics.empty(), "literal pool");
    Check(program.StringLiterals == expected && program.EditableProperties.at(0).DefaultValue.IntValue == 1,
          "first occurrence order and editable string default");
    for (size_t i = 0; i < expected.size(); ++i)
    {
        const auto& literal = program.Constants.at(2 + count + i);
        Check(literal.Type == ValueType::String && literal.IntValue == static_cast<int32_t>(i), "reused literal slot");
    }

    Check(!Compiler::Compile(script + "Debug::Log(\"bad\", \"arity\"); }\n", program, diagnostics) &&
          diagnostics.size() == 1 && program.StringLiterals == expected && !program.Constants.empty() &&
          program.Constants.back().Type == ValueType::String && program.Constants.back().IntValue == 0,
          "invalid logging call must reuse the empty string");
}

static void Benchmark(int count)
{
    const auto source = Helpers(count);
    const int repeats = std::clamp(2048 / count, 1, 250);
    std::array<double, 9> elapsed;
    for (double& us : elapsed)
    {
        const auto start = std::chrono::steady_clock::now();
        for (int i = 0; i < repeats; ++i)
        {
            CompiledProgram program;
            std::vector<Diagnostic> diagnostics;
            Check(Compiler::Compile(source, program, diagnostics), "benchmark");
        }
        us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count() / repeats;
    }
    std::sort(elapsed.begin(), elapsed.end());
    std::printf("%d helpers: median %.2f us/compile\n", count, elapsed[elapsed.size() / 2]);
}

int main(int argc, char** argv)
{
    // CheckCalls appends eight declarations: 55/56/57 helpers straddle the 64-function threshold.
    for (int count : {0, 1, 55, 56, 57, 2048})
    {
        CheckCalls(count);
    }
    CheckDiagnostics();
    CheckConversions();
    CheckNestedSignatures();
    for (size_t count : {124, 125, 126, 512})
    {
        CheckLiteralPool(count);
    }
    std::puts("PASS: UNA function calls, lifecycle, event signatures, bindings, conversions and literal slots");
    if (argc > 1 && std::string_view(argv[1]) == "--bench")
    {
        for (int count : {2, 8, 16, 32, 64, 128, 256, 512, 1024, 2048})
        {
            Benchmark(count);
        }
    }
}
