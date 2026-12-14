// Standalone regression: Release x64 includes, /std:c++23 /utf-8 /Gy /O2, no shared PCH;
// link unaapi.cpp, unalexer.cpp and unacompiler.cpp with /OPT:REF.
#include "editor/unacodespacecompletion.h"
#include <bit>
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
    // Incomplete edits may contain repeated declarations. Shadow in place without merging kinds.
    const std::string shadow = "float zzMark; float zzMate; bool zzMark() {} int zzMark(int n) {} "
                               "void Demo() { float3 zzMark; ";
    expect(shadow + "zzM", "zzMark");
    check(matches.size() == 3 && matches[0].Kind == Una::CompletionKind::Variable &&
          matches[0].Detail == "float3 zzMark" && matches[1].Label == "zzMate" &&
          matches[2].Kind == Una::CompletionKind::Function && matches[2].Detail == "int zzMark(...)",
          "shadowing retains first slot and independent function signature");
    expect(shadow + "} zzM", "zzMark");
    check(matches.size() == 3 && matches[0].Detail == "float zzMark", "restore outer binding");
    const std::string longName = "zzPlayerControllerVelocity";
    const auto longShadow =
        "AnimationModel " + longName + "; int " + longName + "(int n) {} void Edit() { float3 " + longName + "; ";
    expect(longShadow + "int target = zzPlayer", longName);
    check(matches.size() == 2 && matches[0].Kind == Una::CompletionKind::Function &&
          matches[0].InsertText == longName + "(" && matches[0].Detail == "int " + longName + "(...)" &&
          matches[1].Kind == Una::CompletionKind::Variable && matches[1].InsertText == longName &&
          matches[1].Detail == "float3 " + longName,
          "long function and variable retain independent insertions and details");
    expect(longShadow + "float3 target = zzPlayer", longName);
    check(matches.size() == 2 && matches[0].Kind == Una::CompletionKind::Variable &&
          matches[1].InsertText == longName + "(", "expected type reorders long shadowed symbols");
    expect(longShadow + longName, longName);
    check(matches.size() == 1 && matches[0].Kind == Una::CompletionKind::Function,
          "exact variable filtering keeps same-name function");
    expect(longShadow + "} zzPlayer", longName);
    check(matches.size() == 2 && matches[0].Detail == "AnimationModel " + longName && matches[0].InsertText == longName,
          "outer long variable restored after shadow");
    // A filtered-out exact match sits between the lower- and higher-priority accepted entries.
    const std::string ranked = "float zzMon; float zzM; float3 zzMap; float3 zzMaker; float3 selected = ";
    expect(ranked + "zzM", "zzMap");
    check(matches.size() == 3 && matches[1].Label == "zzMaker" && matches[2].Label == "zzMon",
          "rank expected types first without disturbing tied declarations");
    expect(ranked + "zzM", "zzM", true);
    check(matches.size() == 4 && matches[1].Label == "zzMap" && matches[3].Label == "zzMon",
          "forced exact hit precedes the preferred type");
    expect(ranked, "zzMap", true);
    check(matches.size() >= 4 && matches[1].Label == "zzMaker" && matches[2].Label == "zzMon" &&
          matches[3].Label == "zzM", "forced empty query keeps scope order within each type");
    expect(ranked + "zzMak", "zzMaker");
    check(matches.size() == 1, "single cached-context match");
    expect(ranked + "zzMissing", "");
    expect(ranked + "zzM", "zzMap");
    std::string many = "void OnUpdate(float dt) { ";
    for (int i = 0; i < 4096; ++i)
    {
        many += "float zzItem" + std::to_string(i) + "; ";
    }
    expect(many + "{ float3 zzItem0; zzI", "zzItem0");
    check(matches.size() == 4096 && matches[0].Detail == "float3 zzItem0" && matches[4095].Label == "zzItem4095",
          "large visible set preserves declaration order and shadowing");
    expect(many + "float3 zzItemLast; float3 selected = zzI", "zzItemLast");
    check(matches.size() == 4097 && matches[1].Label == "zzItem0" && matches[4096].Label == "zzItem4095",
          "a single final rank inversion reorders even a large prefix");
    // Receiver inference must use the text before the dot, even during incomplete edits.
    auto receiver = [&](const std::string& prefix, Una::ValueType expected, const char* name) {
        const auto text = prefix + ".Position; } Transform later;";
        Una::ValueType actual = Una::ValueType::Light;
        const bool found = Una::Compiler::InferReceiverTypeBeforeDot(text, prefix.size(), actual);
        check(found == (expected != Una::ValueType::Void) && actual == expected, name);
    };
    receiver("Transform focus; { Camera focus; focus", Una::ValueType::Camera, "shadowed receiver");
    receiver("Transform focus; { Camera focus; } focus", Una::ValueType::Transform, "restored receiver");
    receiver("Entity other; other.GetComponent<Camera>()", Una::ValueType::Camera, "component query");
    receiver("Transform Pick(int n) { return transform; } Pick(Math::Abs(-1))", Una::ValueType::Transform,
             "user function with nested call");
    receiver("int bad = 1e+; Transform hero; /* note */ hero", Una::ValueType::Transform, "earlier lexer error");
    receiver("later", Una::ValueType::Void, "ignore declarations after cursor");
    receiver("/* unfinished", Una::ValueType::Void, "unfinished comment");
    receiver(many + "Transform hero; hero", Una::ValueType::Transform, "large prefix");
    receiver(many + "/* unfinished", Una::ValueType::Void, "large incomplete prefix");
    Una::ValueType actual = Una::ValueType::Light;
    check(Una::Compiler::InferReceiverTypeBeforeDot(many + "self", many.size() + 4, actual) &&
          actual == Una::ValueType::Entity, "cursor at end of text");
    check(!Una::Compiler::InferReceiverTypeBeforeDot(many, 0, actual) && actual == Una::ValueType::Void,
          "zero offset");
    check(!Una::Compiler::InferReceiverTypeBeforeDot(many, std::string::npos, actual) && actual == Una::ValueType::Void,
          "offset beyond text");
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

    // The prefix is a verified byte count, not necessarily a line, token or UTF-8 boundary.
    auto editAndUndo = [&](const std::string& prefix, const std::string& before, const std::string& after) {
        std::vector<Una::Token> cached;
        Una::Lexer::Tokenize(prefix + before, cached, diagnostics, true);
        for (const auto* tail : {&after, &before})
        {
            const auto source = prefix + *tail;
            Una::Lexer::UpdateHighlightTokens(source, cached, prefix.size());
            Una::Lexer::Tokenize(source, tokens, diagnostics, true);
            check(std::equal(cached.begin(), cached.end(), tokens.begin(), tokens.end(),
                             [](const Una::Token& a, const Una::Token& b) {
                                 return a.Kind == b.Kind && a.StartOffset == b.StartOffset && a.Length == b.Length &&
                                        a.Line == b.Line && a.Column == b.Column && a.Text == b.Text &&
                                        a.IntValue == b.IntValue &&
                                        std::bit_cast<uint32_t>(a.FloatValue) == std::bit_cast<uint32_t>(b.FloatValue);
                             }),
                  "incremental highlights match full tokenization, including EOF");
        }
    };
    editAndUndo("int x;\r\nfloat y = 1.", ".2f;", "2f;"); // Changing the second dot also changes the preceding number.
    editAndUndo("float x; x = 1e", "+;", "-2f;");
    editAndUndo("int x; &", " y;", "& y;"); // Unknown single byte becomes an operator.
    editAndUndo("int x; /", "/ x;\n", "* x;\n");
    editAndUndo("int x;\n/* 日本語\r\nmiddle\n*", "/ int y;", " int y;");
    editAndUndo("string s = \"左\\\n右", "\"; int n;", "; int n;");
    editAndUndo("int x;\n// \xe6", "\x97\xa5\nint y;", "\x9c\x88\nfloat y;");
    editAndUndo("void OnStart() {\n", "    int abc;\n}", "");
    editAndUndo(many, "zzI", "/* open\nzzI");
    editAndUndo("", "int old;", "int new;");
    std::printf("UNA CodeSpace: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
