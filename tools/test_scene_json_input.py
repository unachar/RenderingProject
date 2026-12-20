"""Exercise the scene loader's production input path, comparing parse results and allocation traffic against JsonCpp."""
from test_scene_archive_reads import root, run_archive_test

editor = (root / "source/editor/editorscene.cpp").read_text(encoding="utf-8-sig")
load = editor[editor.index("ImGuiManager::SceneLoadResult ImGuiManager::LoadSceneWithOutcome("):]
body = load[load.index("    Json::CharReaderBuilder reader;"):load.index("    const Json::Value& scene")]
body = body.replace("    string parseError;\n", "")
helper = root / "source/scene/scenejsoninput.h"
includes = f'#include "{helper.as_posix()}"\n' if helper.is_file() else ""
program = r"""
#include <json/json.h>
#include <algorithm>
#include <array>
#include <cassert>
#include <chrono>
#include <ctime>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <new>
#include <sstream>
#include <string>
#include <vector>
using namespace std;
""" + includes + r"""
bool sceneParse(istream& stream, Json::Value& root, string& parseError) {
""" + body + r"""
    return parseOk;
}

bool reference(istream& input, Json::Value& value, string& error) {
    Json::CharReaderBuilder builder;
    builder["collectComments"] = false;
    try { return Json::parseFromStream(builder, input, &value, &error); }
    catch (const Json::Exception& e) { error = e.what(); return false; }
}

static bool measure;
static size_t allocated, largeCalls, largest, requests;
void* operator new(size_t n) {
    if (measure) {
        ++requests;
        allocated += n;
        largeCalls += n >= 256 * 1024;
        largest = max(largest, n);
    }
    if (auto p = malloc(n ? n : 1)) return p;
    throw bad_alloc();
}
void* operator new[](size_t n) { return ::operator new(n); }
void operator delete(void* p) noexcept { free(p); }
void operator delete(void* p, size_t) noexcept { free(p); }
void operator delete[](void* p) noexcept { free(p); }
void operator delete[](void* p, size_t) noexcept { free(p); }

// A reported end position can differ from EOF (e.g. a concurrently appended or truncated file).
struct ChangingInput : stringbuf {
    streamoff endDelta;
    bool sequential;
    ChangingInput(const string& s, streamoff d, bool seq = false) : stringbuf(s), endDelta(d), sequential(seq) {}
    pos_type seekoff(off_type off, ios_base::seekdir where, ios_base::openmode which) override {
        if (sequential) return pos_type(off_type(-1));
        const auto result = stringbuf::seekoff(off, where, which);
        return where == ios_base::end && result != pos_type(off_type(-1)) ? result + endDelta : result;
    }
    pos_type seekpos(pos_type pos, ios_base::openmode which) override {
        return sequential ? pos_type(off_type(-1)) : stringbuf::seekpos(pos, which);
    }
};
static unsigned equivalences;
void check(const string& document, streamoff delta, bool sequential = false) {
    istringstream oracle(document);
    ChangingInput buf(document, delta, sequential);
    istream input(&buf);
    Json::Value a, b;
    string ea, eb;
    const auto va = reference(oracle, a, ea), vb = sceneParse(input, b, eb);
    assert(va == vb && ea == eb && a == b);
    ++equivalences;
}

struct Stats { size_t bytes, big; double ms, cpuMs; };
Stats fromFile(const filesystem::path& path, bool legacy) {
    ifstream in(path, ios::binary);
    assert(in);
    Json::Value value;
    string error;
    allocated = largeCalls = requests = largest = 0;
    const auto begin = chrono::steady_clock::now();
    const auto cpu = clock();
    measure = true;
    const bool ok = legacy ? reference(in, value, error) : sceneParse(in, value, error);
    measure = false;
    assert(ok && value["entities"][0]["id"].asUInt() == 42 && value["entities"].size() == 1);
    return {allocated, largeCalls, chrono::duration<double, milli>(chrono::steady_clock::now()-begin).count(),
            1000. * (clock()-cpu)/CLOCKS_PER_SEC};
}

int main() {
    const string entity = R"({"format":"DX12Scene","version":1,"entities":[{"id":42}]})";
    const vector<string> docs = {"", " ", "[]", "null", "{}", "12", "bad", "{\"x\":}", entity,
        string("\xef\xbb\xbf") + entity, "/* abc */ " + entity, entity + " xxx",
        entity.substr(0, entity.size()-1), string("[1,\0,2]",7), "["+string(1200,'[')+string(1200,']')+"]",
        R"({"s":"\u0000\uD83D\uDE00/日本語","a":null})"};
    for (const auto& doc: docs) {
        check(doc, 0);
        check(doc, 11);
        if (doc.size() > 2) check(doc, -2);
        check(doc, 0, true);
    }
    // Preserve nonzero input positions, including fallback for a concurrent append.
    for (int delta : {0,-5,9}) {
        ChangingInput buf("header"+entity,delta);
        istream input(&buf);
        input.seekg(6);
        Json::Value value; string error;
        assert(sceneParse(input,value,error) && value["entities"].size()==1);
    }

    struct BrokenDisk : stringbuf {
        BrokenDisk() : stringbuf("{\"entities\":[]}") {}
        streamsize xsgetn(char*, streamsize) override { throw ios_base::failure("injected read error"); }
    } broken;
    istream failed(&broken);
    Json::Value notParsed;
    string ioError;
    assert(!sceneParse(failed, notParsed, ioError) && !ioError.empty() && notParsed.isNull());

    const filesystem::path file = "mesh.scene";
    { ofstream out(file,ios::binary);
      out << "{\"meshVertices\":{\"data\":\"" << string(3*1024*1024,'A') << "\"},\"entities\":[{\"id\":42}]}"; }
    const auto old = fromFile(file,true), now = fromFile(file,false);
    printf("scene input: %u equivalences; compiler/JsonCpp allocator traffic: %zu -> %zu bytes, %zu -> %zu requests >=256KiB\n",
           equivalences, old.bytes, now.bytes, old.big, now.big);
    fflush(stdout);
    assert(now.bytes < old.bytes && now.big < old.big);
    if (getenv("SCENE_INPUT_BENCH")) {
        array<vector<double>,4> times;
        for (int round = 0; round < 36; ++round) {
            for (int i=0; i<2; ++i) {
                bool legacy = ((round+i)%2) == 0;
                const Stats s = fromFile(file,legacy);
                if (round >= 4) {
                    times[legacy ? 0 : 1].push_back(s.ms);
                    times[legacy ? 2 : 3].push_back(s.cpuMs);
                }
            }
        }
        for (auto& group : times) sort(group.begin(),group.end());
        printf("32 interleaved pairs: wall median %.2f / %.2f ms, p95 %.2f / %.2f ms; CPU median %.2f / %.2f, p95 %.2f / %.2f ms\n",
               (times[0][15]+times[0][16])*.5, (times[1][15]+times[1][16])*.5, times[0][30], times[1][30],
               (times[2][15]+times[2][16])*.5, (times[3][15]+times[3][16])*.5, times[2][30], times[3][30]);
    }
}
"""
if __name__ == "__main__":
    run_archive_test(program)
