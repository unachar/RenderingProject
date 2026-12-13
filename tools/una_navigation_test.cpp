// Standalone MSVC: /std:c++20 /utf-8 /EHsc /Itools/UnaLanguage/Server /Isource
// Link source/scripting/unalexer.cpp and source/scripting/unaapi.cpp.
#include "editor/unacodespacenavigation.h"
#include <cstdio>

int main()
{
    int checks = 0;
    int failures = 0;
    // ^ is the cursor, $ marks the expected name (omitted for no destination).
    auto test = [&](std::string source) {
        ++checks;
        size_t cursor = source.find('^');
        source.erase(cursor, 1);
        const size_t start = source.find('$');
        const bool expected = start != std::string::npos;
        size_t length = 0;
        if (expected)
        {
            if (start < cursor)
                --cursor;
            source.erase(start, 1);
            length = source.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_", start)
                     - start;
        }
        Una::CodeSpace::DefinitionSpan span{42, 42};
        const bool found = Una::CodeSpace::FindDefinition(source, cursor, span);
        if (found != expected || span.StartOffset != (expected ? start : 0) || span.Length != length)
        {
            ++failures;
            std::fprintf(stderr, "FAIL %d: got (%zu,%zu) at %zu: %s\n", checks, span.StartOffset, span.Length,
                         cursor, source.c_str());
        }
    };

    test("int $speed; void Move() { sp^eed++; }");
    test("void Move() { sp^eed++; } int $speed;");
    test("void Move() { ^Run(); } coroutine $Run() { wait(1); }");
    test("void Move() { int Run = 1; R^un(); } void $Run() {}");
    test("void Move() { int $Run = 1; R^un++; } void Run() {}");
    test("class Script : public Base { public: void Move() { ^Run(); } void $Run() {} };");
    test("struct Script { void Move() { ^speed++; } public float $speed; };");
    test("int a; void Move(const int $a) { ^a++; }");
    test("void Move(int a) {} void Stop() { ^a++; }");
    test("void Move(int a) { { auto $a = 3; ^a++; } }");
    test("void Move(int $a) { { int a = 3; } ^a++; }");
    test("void Move(int $a) { { auto a = ^a + 1; } }");
    test("void Move() { ^a++; int a = 2; }");
    test("void Move() { { int a; } { ^a++; } }");
    test("void Move() { int $a; for (int a=0; a<4; a++) { } ^a++; }");
    test("void Move() { for (int $a=0; a<4; ^a++) { } }");
    test("void Move() { for (int $a=0; a<4; a++) if (true) ^a++; }");
    test("void Move() { for (int a=0; a<4; a++) a++; ^a++; }");
    test("void Move() { if (auto $rb = GetComponent<Physics>()) { } else { ^rb; } }");
    test("void Move() { if (auto rb = Check()) Check(); else Check(); ^rb; }");
    test("void Move() { switch (1) { case 1: int a; break; default: ^a++; } }");
    test("void Move() { switch (1) { case 1: int $a; ^a++; break; } }");
    test("int x; void Move() { self.^x; }");
    test("void Run() {} void Move() { self . /*skip*/ ^Run(); }");
    test("void Run() {} void Move() { Debug::^Run(); }");
    test("int Debug; void Move() { ^Debug::Run(); }");
    test("int editable; @^editable int x;");
    test("int x; // ^x");
    test("int x; /* ^x */");
    test("int x; string str = \"\\\" ^x\";");
    test("int x; /* ^x");
    test("int x; string str = \"^x");
    test("// 速度 🚀\r\nint /*空白*/ $speed_2; void Move() { speed_2^; }");
    test("void Move() { int $speed = 1; if (true) { ^speed");
    test("void Move() { int $speed; ^speed++; /*");
    test("void Move() { int ^$value = 7; }");
    test("void Move() { int x;  ^  x++; }");
    test("void Move() { ^return; }");
    test("} ) ; { ^missing");
    test("^");

    std::printf("UNA navigation: %d/%d passed\n", checks - failures, checks);
    return failures == 0 ? 0 : 1;
}
