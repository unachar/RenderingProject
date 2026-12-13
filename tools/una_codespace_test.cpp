// Standalone regression: Release x64 includes, /std:c++23 /utf-8 /Gy /O2, no shared PCH;
// link unaapi.cpp, unalexer.cpp and unacompiler.cpp with /OPT:REF.
#include "editor/unacodespacecompletion.h"
#include <cstdio>

int main()
{
    Una::CodeSpace::CompletionList matches;
    int checks = 0;
    int failures = 0;
    auto check = [&](bool ok, const char* name) {
        ++checks;
        if (!ok)
        {
            std::fprintf(stderr, "FAIL: %s\n", name);
            ++failures;
        }
    };
    auto expect = [&](const std::string& source, const std::string& expected, bool force = false) {
        std::vector<Una::Diagnostic> diagnostics;
        std::vector<Una::Token> tokens;
        Una::Lexer::Tokenize(source, tokens, diagnostics, true);
        matches.Update(source, source.size(), tokens, force);
        const std::string top = !matches.empty() ? matches[0].Label : "";
        check(top == expected, source.c_str());
        if (top != expected)
        {
            std::fprintf(stderr, "  expected '%s', got '%s'\n", expected.c_str(), top.c_str());
        }
    };
    expect("Time::GDT", "GetDeltaTime");
    expect("Time::gdt", "GetDeltaTime");
    expect("Time::Delta", "GetDeltaTime");
    expect("time::gdt", "");
    expect("GetComponent<AM", "AnimationModel");
    expect("self.GC", "GetComponent<T>");
    expect("OCE", "OnCollisionEnter");
    expect("@edi", "@editable");
    expect("transform.pos", "Position");
    expect("float moveSpeed; mo", "moveSpeed");
    expect("float moveSpeed; float3 moveDirection; float3 pos = mo", "moveDirection");
    expect("float moveSpeed; float3 moveDirection; moveSpeed = mo", "moveSpeed");
    expect("float moveSpeed; float3 moveDirection; moveDirection = mo", "moveDirection");
    expect("float moveSpeed; float3 moveDirection; moveDirection = mo", "moveDirection", true);
    expect("// 日本語のコメント Math::Sin", "");
    expect("/* 日本語\nMath::Sin", "");
    expect("/* 日本語\n*/Math::Sin", "Sin");
    expect("/* @header", "", true);
    expect("Debug::Log(\"コメント // Math::Sin", "");
    expect("Debug::Log(\"escaped \\\" Math::Sin", "");
    expect("3", "");
    expect("float3 moveDir; float moveSpeed; mo", "moveDir");
    expect("float3 moveDir; float moveSpeed; mov", "moveDir");
    expect("float3 moveDir; float moveSpeed; moveS", "moveSpeed");
    expect("float3 moveDir; float moveSpeed; moveSpeed", "");
    expect("float3 moveDir; float moveSpeed; moveSpeed", "moveSpeed", true);
    expect("float3 moveDir; float moveSpeed; mo", "moveDir");
    expect("float3 moveAlt; float moveSpeed; mo", "moveAlt"); // same length, new context
    expect("void OnUpdate(float dt) { float mySpeed; } myS", "");
    expect("float3 moveDir; float moveSpeed; float3 moveTarget = ", "moveDir", true);
    expect("float3 moveDir; float moveSpeed; float3 moveTarget = ", "");
    expect("float3 moveDir; float moveSpeed; float3 moveTarget = mo", "moveDir");
    expect("float move_speed; ms", "move_speed");
    expect("float myData; MYD", "myData");
    expect("Math::ClampM", "ClampMagnitude");
    expect("/* note */ self.GC", "GetComponent<T>");
    expect("float amount; amount = 2.0f", "");
    expect("/* comment */ @ed", "@editable");
    check(matches.ReplaceStart == 14 && matches.ReplaceEnd == 17, "attribute includes @ exactly once");
    expect("float moveSpeed; float3 moveDir; float3 next = ", "moveDir", true);
    expect("float moveSpeed; float3 moveDir; float3 next = mo", "moveDir");
    auto completeAt = [&](const std::string& source, size_t cursor, const std::string& expected) {
        std::vector<Una::Diagnostic> diagnostics;
        std::vector<Una::Token> tokens;
        Una::Lexer::Tokenize(source, tokens, diagnostics, true);
        matches.Update(source, cursor, tokens, true);
        check(!matches.empty() && source.substr(0, matches.ReplaceStart) + matches.Insertion(0, source) +
              source.substr(matches.ReplaceEnd) == expected, source.c_str());
    };
    completeAt("Time::GDTxyz();", 9, "Time::GetDeltaTime();");
    completeAt("Math::Cla(x, 0, 1)", 9, "Math::Clamp(x, 0, 1)");
    completeAt("GetComponent<AM>()", 15, "GetComponent<AnimationModel>()");
    completeAt("GC<Transform>()", 2, "GetComponent<Transform>()");
    completeAt("Tim::GetTime()", 3, "Time::GetTime()");
    completeAt("void OCE", 8, "void OnCollisionEnter(Entity other, float3 point, float3 normal)\n{\n    \n}");
    std::vector<Una::Diagnostic> diagnostics;
    std::vector<Una::Token> tokens;
    Una::Lexer::Tokenize("float x;\n/*\nabc\n*/\nint i;", tokens, diagnostics, true);
    check(tokens.at(Una::CodeSpace::FirstTokenAtOrAfter(tokens, 12)).Kind == Una::TokenKind::Comment,
          "comment starting above the viewport is visible");
    check(tokens.at(Una::CodeSpace::FirstTokenAtOrAfter(tokens, 18)).Text == "int",
          "comment ending above the viewport is skipped");
    std::printf("UNA CodeSpace: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
