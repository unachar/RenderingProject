// For a test build, add this file to DirectX12 (x64), set /SUBSYSTEM:CONSOLE and
// leave the engine objects linked. main runs instead of WinMain. Use Debug or ASan
// to catch an unchecked return slot. No scene, graphics device or input is needed.
#include "pch.h"
#include "scripting/unavm.h"
#include <cstdio>
#include <cstdlib>

using namespace Una;

static void Check(bool ok, const char* what)
{
    if (!ok)
    {
        std::fprintf(stderr, "FAIL: %s\n", what);
        std::exit(1);
    }
}

static std::shared_ptr<CompiledProgram> Compile(const std::string& code)
{
    auto program = std::make_shared<CompiledProgram>();
    std::vector<Diagnostic> diagnostics;
    Check(Compiler::Compile(code, *program, diagnostics) && diagnostics.empty(), "compile");
    return program;
}

static void CheckBuiltinResults(int locals)
{
    // A zero-argument call pushes a result without popping anything. The four
    // calls in this constructor must keep their results live simultaneously.
    std::string code = "float4 times; void OnUpdate() {\n";
    for (int i = 0; i < locals; ++i)
        code += "float v" + std::to_string(i) + " = Time::GetTime();\n";
    code += "times = float4(Time::GetTime(), Time::GetTime(), Time::GetTime(), Time::GetTime()); }";
    auto program = Compile(code);
    Check(program->Functions.at(program->OnUpdateFunctionIndex).LocalSlotCount == locals, "local count");
    ScriptRuntimeInstance instance;
    Check(VirtualMachine::InitializeInstance(instance, program, 0, {}), "initialize");
    auto checkTimes = [&] {
        Check(instance.Globals.at(0).Type == ValueType::Float4, "vector result type");
        for (float value : instance.Globals[0].VectorValue)
            Check(value == VirtualMachine::GetPlayTimeSeconds(), "time result");
    };
    VirtualMachine::AdvancePlayTime(0.25f);
    Check(VirtualMachine::InvokeOnUpdate(instance, 0, 0.25f), "first update");
    checkTimes();
    const size_t capacity = instance.Stack.capacity();
    Check(instance.Stack.size() >= static_cast<size_t>(locals) + 4, "builtin result slots");
    VirtualMachine::AdvancePlayTime(0.5f);
    Check(VirtualMachine::InvokeOnUpdate(instance, 0, 0.5f) && instance.Stack.capacity() == capacity, "reuse");
    checkTimes();
}

int main()
{
    for (int locals : {0, 28, 29, 30, 31, 32, 33, 508, 509, 510, 511, 512, 513, 1024})
        CheckBuiltinResults(locals);

    auto program = Compile(R"(
        int count = 0;
        int Depth(int n) { if (n == 0) return 0; return 1 + Depth(n - 1); }
        void OnUpdate() { count = Depth(count); }
    )");
    ScriptRuntimeInstance a, b;
    Check(VirtualMachine::InitializeInstance(a, program, 0, {}) &&
          VirtualMachine::InitializeInstance(b, program, 1, {}), "shared program");
    Check(a.Stack.data() != b.Stack.data() && a.Stack.size() < 512, "small independent stacks");
    constexpr int limit = static_cast<int>(VirtualMachine::kMaxCallDepth);
    a.Globals[0] = Value::MakeInt(limit - 1);
    Check(VirtualMachine::InvokeOnUpdate(a, 0, 0.1f) && a.Globals[0].IntValue == limit - 1, "deep calls");
    a.Globals[0] = Value::MakeInt(limit);
    Check(!VirtualMachine::InvokeOnUpdate(a, 0, 0.1f) && a.HasRuntimeError, "call limit");
    Check(VirtualMachine::InvokeOnUpdate(b, 1, 0.1f) && !b.HasRuntimeError && b.Globals[0].IntValue == 0,
          "other instance unaffected");
    std::puts("PASS: UNA stack growth, zero-argument returns, reuse, call depth and isolation");
}
