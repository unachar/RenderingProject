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

static void CheckDiagnostics()
{
    // Padding follows the failure sites, so source positions must remain identical.
    const std::string invalid = "int Same() { return 1; }\nvoid Same(int x) {}\n"
                                "void Test() { Same(); Unknown(); }\nint bad = __init_globals();\n";
    CompiledProgram program;
    std::vector<Diagnostic> expected;
    std::vector<Diagnostic> actual;
    Check(!Compiler::Compile(invalid, program, expected) && !expected.empty(), "invalid declarations");
    Check(!Compiler::Compile(invalid + Helpers(256), program, actual) && actual.size() == expected.size(),
          "missing diagnostics");
    for (size_t i = 0; i < actual.size(); ++i)
    {
        Check(actual[i].Line == expected[i].Line && actual[i].Column == expected[i].Column &&
              actual[i].IsWarning == expected[i].IsWarning && actual[i].Message == expected[i].Message,
              "diagnostic mismatch");
    }
    const auto shadow = "int __init_globals() { return 2; }\nauto x = __init_globals();\n"
                        "int Query() { return __init_globals(); }\n" + Helpers(256);
    Check(Compiler::Compile(shadow, program, actual) && actual.empty() && program.InitGlobalsFunctionIndex == 258 &&
          program.Instructions.at(0).Op == OpCode::CallUser && program.Instructions.at(0).OperandA == 0 &&
          program.Globals.at(0).Type == ValueType::Int, "user function must precede synthetic declaration");
    const auto& query = program.Instructions.at(program.Functions.at(1).EntryIp);
    Check(query.Op == OpCode::CallUser && query.OperandA == 0, "synthetic function must not replace user binding");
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
    std::puts("PASS: UNA function calls, lifecycle, event signatures, duplicate and synthetic bindings");
    if (argc > 1 && std::string_view(argv[1]) == "--bench")
    {
        for (int count : {2, 8, 16, 32, 64, 128, 256, 512, 1024, 2048})
        {
            Benchmark(count);
        }
    }
}
