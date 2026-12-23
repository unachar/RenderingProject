// Text operations of the Code Space. "|" marks the caret and "^" the other end of the selection.
#include "editor/unacodespacecompletion.h"
#include "editor/unacodespaceediting.h"
#include "harness.h"
#include <random>

using namespace Una::CodeSpace;
using namespace UnaTest;

namespace
{
    struct Marked
    {
        std::string Text;
        Selection Range;
        explicit Marked(std::string text)
        {
            const bool selected = text.find('^') != std::string::npos;
            for (size_t i = 0; i < text.size(); ++i)
            {
                if (text[i] == '|' && Text.size() + (text.size() - i) <= text.size())
                {
                    Range.Cursor = Text.size();
                }
                else if (text[i] == '^')
                {
                    Range.Anchor = Text.size();
                }
                else
                {
                    Text += text[i];
                }
            }
            if (!selected) Range.Anchor = Range.Cursor;
        }
    };
    std::string Mark(const std::string& before, const TextChange& change)
    {
        std::string text = change.Apply(before);
        Check(change.Cursor <= text.size() && change.Anchor <= text.size(), "caret stays inside the document");
        if (change.Anchor == change.Cursor) return text.insert(change.Cursor, "|");
        const size_t late = (std::max)(change.Anchor, change.Cursor), early = (std::min)(change.Anchor, change.Cursor);
        text.insert(late, late == change.Cursor ? "|" : "^");
        return text.insert(early, early == change.Cursor ? "|" : "^");
    }
    void Same(const std::string& actual, const std::string& expected, const std::string& what)
    {
        Check(actual == expected, what + "\n--- expected\n" + expected + "\n--- actual\n" + actual);
    }
    template <typename Edit> void Edits(Edit&& edit, const std::string& before, const std::string& after, const char* what)
    {
        const Marked m(before);
        Same(Mark(m.Text, edit(m.Text, m.Range)), after, what);
    }
    // Type characters one after another, as the window does.
    std::string Type(const std::string& before, const std::string& keys)
    {
        Marked m(before);
        size_t cursor = m.Range.Cursor;
        for (const char key : keys)
        {
            if (key == '\b')
            {
                const char removed = m.Text[--cursor];
                m.Text.erase(cursor, 1);
                if (const auto change = AfterBackspace(m.Text, cursor, removed)) m.Text = change->Apply(m.Text), cursor = change->Cursor;
                continue;
            }
            m.Text.insert(cursor++, 1, key);
            if (const auto change = AfterTyping(m.Text, cursor)) m.Text = change->Apply(m.Text), cursor = change->Cursor;
        }
        return m.Text.insert(cursor, "|");
    }
    size_t At(const std::string& source, const std::string& marked)
    {
        const size_t bar = marked.find('|');
        const std::string plain = marked.substr(0, bar) + marked.substr(bar + 1);
        const size_t found = source.find(plain);
        Check(found != std::string::npos, "fixture contains " + plain);
        return found + bar;
    }
}

static void Lines()
{
    Edits(IndentLines, "a\n^b\n\nc|\nd", "a\n^    b\n\n    c|\nd", "indent skips blank lines");
    Edits(OutdentLines, "^    a\n  b|\n\tc", "^a\nb|\n\tc", "outdent takes what is there");
    Edits(OutdentLines, "      a|b", "  a|b", "outdent one level");
    Edits(ToggleLineComment, "    fo|o();\n", "    // fo|o();\n", "comment one line");
    Edits(ToggleLineComment, "    // fo|o();\n", "    fo|o();\n", "uncomment one line");
    Edits(ToggleLineComment, "^  a\n\n    b|\n", "^  // a\n\n  //   b|\n", "comments line up at the shallowest indentation");
    Edits(ToggleLineComment, "^//a\n// b|\n", "^a\nb|\n", "uncomment with and without a space");
    Edits(ToggleLineComment, "^// a\nb|", "^// // a\n// b|", "mixed lines are commented");
    Edits(Duplicate, "a\nb|b\nc", "a\nbb\nb|b\nc", "duplicate a line");
    Edits(Duplicate, "x = ^ab|;", "x = ab^ab|;", "duplicate a selection");
    Edits(Duplicate, "^a\nb\n|c", "a\nb\n^a\nb\n|c", "duplicate several lines");
    Edits(DeleteLines, "a\nb|b\nc", "a\n|c", "delete a line");
    Edits(DeleteLines, "a\nb|", "|a", "delete the last line");
    Edits(DeleteLines, "on|ly", "|", "delete the only line");
    const auto up = [](std::string_view t, const Selection& s) { return *MoveLines(t, s, false); };
    const auto down = [](std::string_view t, const Selection& s) { return *MoveLines(t, s, true); };
    Edits(up, "a\nb|b\nc", "b|b\na\nc", "move up");
    Edits(down, "a|\nbb\nc", "bb\na|\nc", "move down");
    Edits(down, "^a\nb|\nc", "c\n^a\nb|", "move a block to the end");
    Check(!MoveLines("a\nb", {0, 0}, false) && !MoveLines("a\nb", {2, 2}, true), "cannot move past the ends");
}

static void Typing()
{
    Same(Type("|", "if (a"), "if (a|)", "parentheses close");
    Same(Type("|", "f(a);"), "f(a);|", "typing the closer steps over it");
    Same(Type("|", "f(\"x\");"), "f(\"x\");|", "quotes close and step over");
    Same(Type("|", "(\b"), "|", "backspace removes the pair");
    Same(Type("x|y", "("), "x(|y", "no pair in front of a word");
    Same(Type("// |", "(\""), "// (\"|", "comments are plain text");
    Same(Type("\"a |b\"", "("), "\"a (|b\"", "strings are plain text");
    Same(Type("|", "\"a \\\" b\""), "\"a \\\" b\"|", "escaped quotes do not close the string");
    Same(Type("void F() |", "{\n"), "void F() {\n    |\n}", "enter between braces");
    Same(Type("void F()\n|", "{\nint a = 1;\nif (a > 0)\n{\na++;"),
         "void F()\n{\n    int a = 1;\n    if (a > 0)\n    {\n        a++;|\n    }\n}", "nested blocks indent");
    Same(Type("    a = 1;|", "\n"), "    a = 1;\n    |", "enter keeps the indentation");
    Same(Type("{\n    {\n        |", "}"), "{\n    {\n    }|", "a lone closing brace lines up");
    Same(Type("a;|   b;", "\n"), "a;\n|   b;", "unindented lines are left alone");
    Same(Type("(|", ")"), "()|", "a missing closer is not swallowed");
    Same(Type("((|)", ")"), "(()|)", "only a surplus closer is stepped over");
    Same(Type("日本|", "("), "日本(|)", "after Japanese text");
}

static void FindReplace()
{
    const std::string text = "Foo foo foobar\nFOO";
    Check(FindAll(text, "foo", {}).size() == 4, "ignore case");
    Check(FindAll(text, "foo", {true, false}).size() == 2, "match case");
    Check(FindAll(text, "foo", {false, true}).size() == 3, "whole word");
    Check(FindAll(text, "", {}).empty() && FindAll("aaaa", "aa", {}).size() == 2, "no empty or overlapping matches");
    Check(FindAll("速度 速度計", "速度", {true, true}).size() == 1, "whole word with Japanese text");
    const auto change = ReplaceRanges(text, FindAll(text, "foo", {}), "x", 8);
    Same(change->Apply(text), "x x xbar\nx", "replace all");
    Check(change->Cursor == 4, "the caret keeps its place");
}

static const std::string kProgram = R"(enum State { Idle, Run = 5, Jump }

// 移動の速さ
@editable(0, 10)
float speed = 3.0f;
State current = State::Idle;
float[] samples = [1, 2];

// 合計を返す
float Sum(float[] values, float start = 0)
{
    float total = start;
    foreach (float value in values)
        total += value;
    return total;
}

void OnUpdate(float dt)
{
    float speed2 = speed * dt;
    if (speed2 > 1) { float speed = 9; speed2 += speed; }
    for (int i = 0; i < 3; i++) { current = State::Run; }
    transform.Position.x += Sum(samples, 1) + speed2;
    State next = current == State::Run ? State::Jump : State::Idle;
    Debug::Log(next);
}
)";

static void Symbols()
{
    const SymbolIndex index(kProgram);
    const auto count = [&](const std::string& marked) { return FindReferences(index, At(kProgram, marked)).size(); };
    Check(count("float spe|ed = 3.0f") == 2, "a shadowing local is a different variable");
    Check(count("float spe|ed = 9") == 2, "the shadowing local");
    Check(count("total += val|ue") == 2, "foreach variable");
    Check(count("State::R|un;") == 3, "enum member");
    Check(count("St|ate current") == 8, "enum type: " + std::to_string(count("St|ate current")));
    Check(count("Su|m(samples") == 2, "function");
    Check(count("float[] val|ues") == 2, "array parameter");
    Check(count("transform.Pos|ition") == 0 && count("Debug::L|og") == 0 && count("retu|rn") == 0, "not user symbols");

    const std::string inside = "int hp = 1;\nvoid OnStart() { Debug::Log($\"HP {hp:1} {{hp}} {Math::MaxInt(hp, 2)}\"); }";
    const SymbolIndex insideIndex(inside);
    Check(FindReferences(insideIndex, 5).size() == 3 && FindReferences(insideIndex, At(inside, "{h|p:1")).size() == 3,
          "names inside interpolated strings are uses");
    std::string reason;
    Same(RenameSymbol(inside, 5, "life", reason)->Apply(inside),
         "int life = 1;\nvoid OnStart() { Debug::Log($\"HP {life:1} {{hp}} {Math::MaxInt(life, 2)}\"); }", "rename inside strings");
    auto renamed = RenameSymbol(kProgram, At(kProgram, "State::R|un;"), "Sprint", reason);
    Check(renamed && FindAll(renamed->Apply(kProgram), "Sprint", {true, true}).size() == 3, "rename an enum member " + reason);
    renamed = RenameSymbol(kProgram, At(kProgram, "float spe|ed = 3.0f"), "velocity", reason);
    Check(renamed && FindAll(renamed->Apply(kProgram), "velocity", {true, true}).size() == 2, "rename a global");
    Check(Script(renamed->Apply(kProgram)).Compiled, "renamed script still compiles");
    for (const auto& [marked, name] : std::vector<std::pair<std::string, std::string>>{
             {"float spe|ed = 3.0f", "samples"}, {"float speed|2 = speed", "speed"}, {"float spe|ed = 3.0f", "9a"}, {"float spe|ed = 3.0f", "while"},
             {"float spe|ed = 3.0f", "float"}, {"transform.Pos|ition", "p"}, {"float spe|ed = 3.0f", "speed"}, {"float to|tal", "start"}})
    {
        Check(!RenameSymbol(kProgram, At(kProgram, marked), name, reason) && !reason.empty(), "refused: " + marked + " -> " + name);
    }

    const auto outline = BuildOutline(kProgram, index);
    std::string names;
    for (const auto& item : outline) names += item.Name + ":" + std::to_string(item.Line) + " ";
    Same(names, "State:1 speed:5 current:6 samples:7 Sum:10 OnUpdate:18 ", "outline");
    Same(outline[4].Detail, "float (float[] values, float start = 0)", "function detail");
    Same(outline[0].Detail, "Idle, Run = 5, Jump", "enum detail");
}

static void Help()
{
    const SymbolIndex index(kProgram);
    const auto hover = [&](const std::string& marked) {
        const auto info = FindHover(kProgram, index, At(kProgram, marked));
        return info ? info->Title + " / " + info->Description : std::string("none");
    };
    Same(hover("= spe|ed * dt"), "float speed / 移動の速さ", "hover a global with its comment");
    Same(hover("Su|m(samples"), "float Sum(float[] values, float start = 0) / 合計を返す", "hover a function");
    Same(hover("State::R|un;"), "State::Run = 5 / ", "hover an enum member");
    Same(hover("State::Ju|mp"), "State::Jump = 6 / ", "implicit enum value");
    Check(hover("transform.Pos|ition").starts_with("float3 Transform.Position"), "hover a field");
    Check(hover("Debug::L|og").starts_with("void Debug::Log(any value)"), "hover an API function");
    Check(hover("fore|ach").starts_with("foreach / "), "hover a keyword " + hover("fore|ach"));

    const auto signature = [&](const std::string& source, const std::string& marked) -> std::string {
        const SymbolIndex local(source);
        const auto help = FindSignature(source, local, At(source, marked));
        if (!help) return "none";
        const auto parameters = SignatureParameters(help->Signatures[0]);
        return help->Signatures[0] + " @" +
               (help->ActiveArgument < parameters.size()
                    ? help->Signatures[0].substr(parameters[help->ActiveArgument].Start, parameters[help->ActiveArgument].Length)
                    : "-");
    };
    Same(signature(kProgram, "Sum(samples, |1)"), "float Sum(float[] values, float start = 0) @float start = 0", "user function");
    Same(signature("void F() { Math::Lerp(1, Math::Sin(2), |", "Math::Sin(2), |"), "float Math::Lerp(float a, float b, float t) @float t", "nested call");
    Same(signature("void F() { transform.LookAt(|", "LookAt(|"), "void Transform::LookAt(float3 targetPos) @float3 targetPos", "method");
    Same(signature("void F() { float3(1, |", "float3(1, |"), "float3(float x, float y, float z) @float y", "constructor");
    Same(signature("void F() { int a = 1; |", "1; |"), "none", "outside a call");
    Same(signature("void F() { if (a) |", "(a) |"), "none", "after a call");
    Same(signature("void F() { float[] a = []; a.Add(|", "Add(|"), "void float[]::Add(float item) @float item", "array method");

    std::vector<Una::Token> tokens;
    std::vector<Una::Diagnostic> ignored;
    const std::string brackets = "f(a[1], \")\") { /* } */ }";
    Una::Lexer::Tokenize(brackets, tokens, ignored, true);
    const auto pair = [&](size_t cursor) {
        const auto found = MatchingBrackets(tokens, cursor);
        return found ? std::to_string(found->first) + "-" + std::to_string(found->second) : std::string("none");
    };
    Same(pair(1) + " " + pair(2) + " " + pair(4) + " " + pair(12) + " " + pair(brackets.size()), "1-11 1-11 3-5 1-11 13-23", "brackets ignore strings and comments");
    Check(pair(8) == "none", "no bracket at the caret");
}

static void Completion()
{
    const auto top = [](const std::string& source, size_t cursor = SIZE_MAX) {
        CompletionList list;
        std::vector<Una::Token> tokens;
        std::vector<Una::Diagnostic> ignored;
        Una::Lexer::Tokenize(source, tokens, ignored, true);
        list.Update(source, (std::min)(cursor, source.size()), tokens, true);
        std::string text;
        for (size_t i = 0; i < (std::min)(list.size(), size_t{3}); ++i) text += (i ? "," : "") + list[i].Label;
        return text;
    };
    Same(top("enum State { Idle, Run }\nvoid F() { State s = State::"), "Idle,Run", "enum members");
    Same(top("enum State { Idle, Run }\nvoid F() { State s = State::R"), "Run", "filtered enum member");
    Same(top("enum State { Idle, Run }\nvoid F() { Sta"), "State,OnStart,OnCollisionStay", "enum name");
    Same(top("void F() { float[] a = []; a.Ad"), "Add", "array member");
    Same(top("void F() { float[] list = []; foreach (auto v in list) { v.x; } lis"), "list,OnCollisionEnter,OnCollisionStay", "array variable");
    Same(top("void F() { float3[] a = []; a[0].Normal"), "Normalized", "member of an element");
    Same(top("void F() { foreach (float3 p in q) { p.Normal"), "Normalized", "foreach variable");
    Same(top("void F() { float3[] a; for (auto p : a) { p.Normal"), "Normalized", "inferred foreach variable");
    Same(top("void F() { string s; s.Split(\",\").Jo"), "Join", "method result");
    Same(top("void F() { $\"a\".ToU"), "ToUpper", "interpolated string");
}

static void Format()
{
    const auto formats = [](const std::string& before, const std::string& after, const char* what) {
        Same(FormatDocument(before), after, what);
        Same(FormatDocument(after), after, (std::string(what) + " (again)").c_str());
    };
    formats("void F()\n{\nint a = 1;   \nif (a > 0)\n{\n  a++;\n}\nelse\na--;\nb();\n}\n",
            "void F()\n{\n    int a = 1;\n    if (a > 0)\n    {\n        a++;\n    }\n    else\n        a--;\n    b();\n}\n", "blocks");
    formats("void F() {\nswitch (x) {\ncase 1:\na();\nbreak;\ndefault:\n{\nb();\n}\n}\n}\n",
            "void F() {\n    switch (x) {\n        case 1:\n            a();\n            break;\n        default:\n            {\n                b();\n            }\n    }\n}\n", "switch");
    formats("float x = Foo(1,\n2);\nfloat y =\n1 + 2;\n", "float x = Foo(1,\n    2);\nfloat y =\n    1 + 2;\n", "continued lines");
    formats("@editable\nfloat a = 1;\n\n\n\n\n  float b = 2;", "@editable\nfloat a = 1;\n\nfloat b = 2;", "attributes and blank lines");
    formats("void F()\n{\n/* keep\n     this */\n// note\nfor (int i = 0; i < 3; i++)\nif (i > 1)\na();\nb();\n}\n",
            "void F()\n{\n    /* keep\n     this */\n    // note\n    for (int i = 0; i < 3; i++)\n        if (i > 1)\n            a();\n    b();\n}\n", "comments and nested headers");
    formats("enum S\n{\nA,\nB\n}\nint[] a = [\n1,\n2\n];\n", "enum S\n{\n    A,\n    B\n}\nint[] a = [\n    1,\n    2\n];\n", "lists");

    // Whatever the input, only white space changes and formatting twice changes nothing more.
    std::mt19937 random(7);
    const char* const parts[] = {"{", "}", "(", ")", "[", "]", "\n", "\n", "\n", " ", "  ", ";", "if (a)", "else", "case 1:", "switch (x)", "for (;;)",
                                 "a = b", "// c {\n", "/* d\n } */", "\"s { \"", ",", "do", "while (x)", "@editable", "日本", "\t", "$\"{a}\""};
    const auto kinds = [](const std::string& text) {
        std::vector<Una::Token> tokens;
        std::vector<Una::Diagnostic> ignored;
        Una::Lexer::Tokenize(text, tokens, ignored, false);
        std::string joined;
        for (const auto& t : tokens) joined += t.Text + "\1";
        return joined;
    };
    for (int round = 0; round < 3000; ++round)
    {
        std::string text;
        for (int i = 0; i < 25; ++i) text += parts[random() % std::size(parts)];
        const auto once = FormatDocument(text);
        if (kinds(once) != kinds(text) || FormatDocument(once) != once)
        {
            Check(false, "formatting is safe and stable:\n" + text + "\n---\n" + once + "\n---\n" + FormatDocument(once));
            return;
        }
    }
    Check(true, "random documents");
    for (const auto& sample : Una::ApiCatalog::GetTemplates())
    {
        Same(FormatDocument(sample.Code), sample.Code, sample.Title.c_str());
    }
}

int main()
{
    Lines();
    Typing();
    FindReplace();
    Symbols();
    Help();
    Completion();
    Format();
    std::printf("%d checks, %d failed\n", g_Checks, g_Failures);
    return g_Failures != 0;
}
