"""Build and run the actual UNA lexer with a C++20 compiler (GCC, Clang or MSVC)."""

import os
from pathlib import Path
import shutil
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[1]
SCRIPTING = ROOT / "source" / "scripting"
TEST = r"""
#include "unalexer.h"
#include <clocale>
#include <cstdio>
#include <cstdlib>
#include <limits>

// IsTypeKeyword depends on the Windows input API catalog. Tokenize must not need it.
bool Una::TryParseValueType(const std::string&, Una::ValueType&) { std::abort(); }

int main()
{
    using namespace Una;
    std::vector<Token> tokens;
    std::vector<Diagnostic> diagnostics;
    int checks = 0, failures = 0;
    auto check = [&](bool valid, const std::string& message) {
        ++checks;
        if (!valid) {
            std::fprintf(stderr, "FAIL: %s\n", message.c_str());
            ++failures;
        }
    };
    auto expectFloat = [&](const std::string& literal, float expected) {
        const bool ok = Lexer::Tokenize(literal, tokens, diagnostics);
        check(ok && diagnostics.empty() && tokens.size() == 2 &&
              tokens[0].Kind == TokenKind::FloatLiteral && tokens[0].FloatValue == expected &&
              tokens[0].Text == literal && tokens[0].Length == literal.size() &&
              tokens[1].Kind == TokenKind::EndOfFile && tokens[1].StartOffset == literal.size(),
              "valid literal " + literal);
    };
    for (const std::string literal : {"1e", "1E+", "1e-", "1e-f", ".3E+F", "1.eF",
                                      "3.5e38", "1e999f", "1e-999f"}) {
        const std::string source = "\n  " + literal + ";2f";
        const bool ok = Lexer::Tokenize(source, tokens, diagnostics, true);
        check(!ok && diagnostics.size() == 1 && diagnostics[0].Line == 2 &&
              diagnostics[0].Column == 3 && !diagnostics[0].IsWarning &&
              !diagnostics[0].Message.empty(), "reject at literal start: " + literal);
        check(tokens.size() == 4 && tokens[0].Text == literal &&
              tokens[0].Kind == TokenKind::FloatLiteral && tokens[0].StartOffset == 3 &&
              tokens[0].Length == literal.size() && tokens[1].Kind == TokenKind::Semicolon &&
              tokens[2].FloatValue == 2.f && tokens[3].Kind == TokenKind::EndOfFile &&
              tokens[3].StartOffset == source.size(), "recover after " + literal);
    }
    check(!Lexer::Tokenize("float speed = 1e+;", tokens, diagnostics) &&
          diagnostics.size() == 1 && diagnostics[0].Column == 15, "compiler tokenization");
    check(!Lexer::Tokenize("1e-\n2E", tokens, diagnostics) && diagnostics.size() == 2 &&
          diagnostics[1].Line == 2, "multiple errors, second at EOF");
    expectFloat("0e999F", 0.f);
    expectFloat("0e-999f", 0.f);
    expectFloat("0.0", 0.f);
    expectFloat("1f", 1.f);
    expectFloat("1.", 1.f);
    expectFloat(".5f", .5f);
    expectFloat("1.e-1f", .1f);
    expectFloat("2E+3F", 2000.f);
    expectFloat("1e-45f", std::numeric_limits<float>::denorm_min());
    expectFloat("3.4028234663852886e38F", (std::numeric_limits<float>::max)());
    check(Lexer::Tokenize("-2147483647 + 1.25f-3", tokens, diagnostics) && tokens.size() == 7 &&
          tokens[0].Kind == TokenKind::Minus && tokens[1].Kind == TokenKind::IntLiteral &&
          tokens[1].IntValue == 2147483647 && tokens[3].FloatValue == 1.25f &&
          tokens[4].Kind == TokenKind::Minus && tokens[5].IntValue == 3, "integer and sign boundaries");
    check(Lexer::Tokenize("1e2f.x // 1e-", tokens, diagnostics, true) && tokens.size() == 5 &&
          tokens[0].FloatValue == 100.f && tokens[1].Kind == TokenKind::Dot &&
          tokens[2].Text == "x" && tokens[3].Kind == TokenKind::Comment, "member access and comments");

    if (std::setlocale(LC_NUMERIC, "de_DE.UTF-8") || std::setlocale(LC_NUMERIC, "German_Germany")) {
        expectFloat("1.5e+2f", 150.f);
        expectFloat(".625", .625f);
    } else {
        std::puts("SKIP: decimal-comma locale unavailable");
    }
    std::printf("UNA float literals: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}
"""


def main():
    compiler = os.environ.get("CXX") or ("cl" if shutil.which("cl") else "c++")
    with tempfile.TemporaryDirectory() as tmp:
        work = Path(tmp)
        # The lexer itself is platform-neutral. Only a POD field in unatypes.h needs DirectX.
        (work / "pch.h").write_text("", encoding="utf-8")
        (work / "DirectXMath.h").write_text(
            "#pragma once\nnamespace DirectX { struct XMFLOAT4 { float x, y, z, w; }; }\n",
            encoding="utf-8",
        )
        (work / "test.cpp").write_text(TEST, encoding="utf-8")
        sources = ["test.cpp", str(SCRIPTING / "unalexer.cpp")]
        exe = work / "test.exe"
        if Path(compiler).stem.lower() == "cl":
            flags = ["/nologo", "/std:c++20", "/EHsc", "/utf-8", "/O2", "/I.", f"/I{SCRIPTING}", f"/Fe:{exe}"]
        else:
            flags = ["-std=c++20", "-O2", "-I.", f"-I{SCRIPTING}", "-o", str(exe)]
        subprocess.run([compiler, *flags, *sources], cwd=work, check=True)
        return subprocess.run([str(exe)], cwd=work).returncode


if __name__ == "__main__":
    raise SystemExit(main())
