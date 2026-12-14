"""MSVC x64: compare the prefab save parser with JsonCpp's former stream path."""
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory

root = Path(__file__).resolve().parents[1]
jsoncpp = root / "External/RTXNS/external/donut/thirdparty/jsoncpp"
scene = (root / "source/editor/editorscene.cpp").read_text(encoding="utf-8-sig")
start = scene.index("    Json::Value prefab;", scene.index("bool ImGuiManager::SavePrefabAsset("))
parse = scene[start:scene.index('    prefab["format"]', start)]
# Expose the resulting tree and diagnostics, including on partial/invalid input.
parse = parse.replace("    Json::Value prefab;\n", "").replace("    string error;\n", "")

source = r"""
#include <json/json.h>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <new>
#include <sstream>
#include <string>
using namespace std;

static size_t requested;
void* operator new(size_t bytes) {
    requested += bytes;
    if (void* p = malloc(bytes ? bytes : 1)) return p;
    throw bad_alloc();
}
void operator delete(void* p) noexcept { free(p); }
void operator delete(void* p, size_t) noexcept { free(p); }

string logged;
void AddLog(const char*, const char* message) { logged = message; }
string StreamSceneJson(const string& text, int, int) { return text; }

bool saveParser(const string& entities, Json::Value& prefab, string& error) {
    constexpr int fileIds = 0, VisitLiveEntityThunk = 0;
""" + parse + r"""
    return true;
}

bool reference(const string& text, Json::Value& prefab, string& error, bool failedStream = false) {
    Json::CharReaderBuilder builder;
    istringstream contents(StreamSceneJson(text, 0, 0));
    if (failedStream) contents.setstate(ios::failbit);
    return Json::parseFromStream(builder, contents, &prefab, &error);
}

void compare(const Json::Value& actual, const Json::Value& expected) {
    assert(actual.type() == expected.type() && actual == expected);
    assert(actual.getOffsetStart() == expected.getOffsetStart());
    assert(actual.getOffsetLimit() == expected.getOffsetLimit());
    for (int i = 0; i < Json::numberOfCommentPlacement; ++i) {
        auto where = static_cast<Json::CommentPlacement>(i);
        assert(actual.hasComment(where) == expected.hasComment(where));
        if (actual.hasComment(where)) assert(actual.getComment(where) == expected.getComment(where));
    }
    if (actual.isArray()) {
        for (Json::ArrayIndex i = 0; i < actual.size(); ++i) compare(actual[i], expected[i]);
    }
    if (actual.isObject()) {
        for (const auto& key : actual.getMemberNames()) compare(actual[key], expected[key]);
    }
}

void check(const string& text, bool failedStream = false) {
    Json::Value actual, expected;
    string error, expectedError;
    logged.clear();
    bool ok = saveParser(text, actual, error);
    assert(ok == reference(text, expected, expectedError, failedStream));
    assert(error == expectedError);
    assert(logged == (ok ? "" : expectedError.c_str()));
    compare(actual, expected);
}

int main() {
    const string scene = R"({"format":"DX12Scene","version":1,"entities":[{"id":0,"name":"\u540d\ud83c\udf0f"}]})";
    for (const string s : {"", " ", "null", "0", "{}", "[]", "[1,,3]", "[1,2,]", "{bad}",
        "{\"a\":1,\"a\":2}", "// header\r\n{ /* nested */ \"id\": 0, // tail\n \"value\": false, }\n// root",
        "[NaN]", "[Infinity]", "{\"a\":\"\\u0000inside\"}", "{\"x\":\"\\ud800\"}", "'bad'", "{1:2}",
        "{\"a\":\"\xC0\xAF\"}", "\xEF\xBB\xBF" "{\"bom\":2}", "{\"a\":true} trailing", "/* unclosed"}) {
        check(s);
    }
    // parseFromStream copies rdbuf() even with a failed stream state.
    check("", true);
    check(scene, true);
    for (size_t cut = 0; cut <= scene.size(); ++cut) check(scene.substr(0, cut));
    for (int c = 0; c < 256; ++c) {
        const string byte(1, static_cast<char>(c)); // includes embedded NUL and invalid UTF-8
        check(scene + byte + "trailing");
        check("{\"name\":\"before" + byte + "after\"}");
        check("{\"numbers\":[0,1" + byte + "2]}");
    }

    const string mesh = "{\"meshVertices\":{\"data\":\"" + string(1024 * 1024, 'A') + "\"}}";
    Json::Value actual, expected;
    string error, expectedError;
    requested = 0;
    assert(reference(mesh, expected, expectedError));
    const size_t streamBytes = requested;
    requested = 0;
    assert(saveParser(mesh, actual, error));
    const size_t saveBytes = requested;
    compare(actual, expected); // both source buffers have already gone out of scope
    printf("Input %zu B: stream %zu B, prefab save parser %zu B\n", mesh.size(), streamBytes, saveBytes);
    return saveBytes + mesh.size() > streamBytes ? 1 : 0;
}
"""


def test_prefab_parse_buffer():
    with TemporaryDirectory() as tmp:
        path = Path(tmp)
        (path / "test.cpp").write_text(source, encoding="utf-8")
        files = [str(jsoncpp / f"src/lib_json/json_{part}.cpp") for part in ("reader", "value", "writer")]
        subprocess.run(["cl", "/nologo", "/std:c++20", "/utf-8", "/EHsc", "/O2",
                        f"/I{jsoncpp / 'include'}", "test.cpp", *files], cwd=path, check=True, timeout=120)
        subprocess.run([path / "test.exe"], cwd=path, check=True, timeout=15)


if __name__ == "__main__":
    test_prefab_parse_buffer()
