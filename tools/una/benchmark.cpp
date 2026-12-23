// VM and compiler timings. Prints the median of several runs; numbers are for comparing builds on one machine.
#include "harness.h"
#include <algorithm>
#include <chrono>

template <typename Work> static double Median(Work&& work)
{
    std::vector<double> times;
    for (int i = 0; i < 15; ++i)
    {
        const auto start = std::chrono::steady_clock::now();
        work();
        times.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
    }
    std::sort(times.begin(), times.end());
    return times[times.size() / 2];
}

static void Run(const char* name, const std::string& source)
{
    UnaTest::Script script(source);
    if (!script.Compiled)
    {
        std::printf("%-28s %s\n", name, script.FirstError().c_str());
        return;
    }
    std::string result;
    const double ms = Median([&] { result = script.Call("F"); });
    std::printf("%-28s %8.3f ms   (%s)\n", name, ms, result.c_str());
}

int main()
{
    Run("int loop", "int F() { int s = 0; for (int i = 0; i < 80000; ++i) { s = s + i % 7; } return s; }");
    Run("float math", "float F() { float x = 0.0f; for (int i = 0; i < 50000; ++i) { x = x * 0.5f + 1.25f * float(i); } return x; }");
    Run("vector math", "float3 F() { float3 p = float3(0.0f, 0.0f, 0.0f); float3 v = float3(1.0f, 2.0f, 3.0f); for (int i = 0; i < 50000; ++i) { p = p + v * 0.01f; } return p; }");
    Run("function calls", "float G(float a, float b) { return a * b + 1.0f; } float F() { float x = 1.0f; for (int i = 0; i < 40000; ++i) { x = G(x, 0.5f); } return x; }");
    Run("transform access", "float F() { for (int i = 0; i < 40000; ++i) { transform.Position.y += 0.001f; } return transform.Position.x; }");
    Run("global state", "float a = 0.0f; float b = 1.0f; float F() { a = 0.0f; for (int i = 0; i < 60000; ++i) { a += b * 0.5f; } return a; }");

    std::string big;
    for (int i = 0; i < 400; ++i)
    {
        const std::string n = std::to_string(i);
        big += "float value" + n + " = " + n + ".5f;\nfloat Work" + n + "(float dt) {\n    float x = value" + n +
               " * dt + Math::Sin(dt);\n    if (x > 1.0f) { x -= 1.0f; } else { x += Math::Lerp(0.0f, 1.0f, dt); }\n    for (int i = 0; i < 4; ++i) { x = x * 0.5f; }\n    return x;\n}\n";
    }
    std::printf("%-28s %8.3f ms   (%zu lines)\n", "compile", Median([&] {
                    Una::CompiledProgram program;
                    std::vector<Una::Diagnostic> diagnostics;
                    Una::Compiler::Compile(big, program, diagnostics);
                }), static_cast<size_t>(std::count(big.begin(), big.end(), '\n')));
}
