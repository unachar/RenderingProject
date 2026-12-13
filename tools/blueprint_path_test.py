"""Run from an x64 MSVC developer prompt: python tools/blueprint_path_test.py.

Exercise the editor's path and enumeration functions with real filesystem calls.
Only ECS storage and editor state are replaced; all files live in one temp folder.
"""
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory

window = Path(__file__).resolve().parents[1] / "source/editor/unablueprintwindow.cpp"
code = window.read_text(encoding="utf-8-sig")


def function(signature):
    start = code.index(signature)
    end = code.index("\n    }", start)
    return code[start : end + 6] + "\n"


test = r"""
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>
namespace fs = std::filesystem;
using EntityID = size_t;
struct ScriptComponent { std::string AssetPath; };
struct { fs::path Path; } s;
std::vector<EntityID> dense;
std::vector<ScriptComponent> scripts(3002);
namespace Registry { bool IsAlive(EntityID i) { return i != 3000; } }
namespace ComponentManager {
    template<class> const auto& GetDenseEntities() { return dense; }
    template<class> bool HasComponent(EntityID i) { return i != 3001; }
    template<class> const auto& GetComponentUnchecked(EntityID i) { return scripts.at(i); }
}
size_t probes, comparisons;
bool Exists(const fs::path& p, std::error_code& ec) { ++probes; return fs::exists(p, ec); }
bool Equivalent(const fs::path& a, const fs::path& b, std::error_code& ec) {
    ++probes;
    return fs::equivalent(a, b, ec);
}
#define CHECK(c) do { if (!(c)) { std::cerr << "FAIL: " #c << '\n'; std::exit(1); } } while(false)
""" + function("std::string ToLower(") + function("std::string PathToUtf8(")
test += r"""
bool Legacy(const std::string& name) {
    if (name.empty() || s.Path.empty()) return false;
    auto other = fs::u8path(name);
    std::error_code ec;
    return (Exists(other, ec) && Equivalent(other, s.Path, ec)) ||
        ToLower(PathToUtf8(other.lexically_normal())) == ToLower(PathToUtf8(s.Path.lexically_normal()));
}
"""
lookup = function("bool SamePath(").replace("{", "{\n        ++comparisons;", 1)
test += lookup.replace("std::filesystem::exists(", "Exists(").replace("std::filesystem::equivalent(", "Equivalent(")
test += function("std::vector<EntityID> EntitiesUsingBlueprint(")
test += r"""
bool budget = true;
void Compare(const char* label, size_t calls, size_t maxQueries) {
    probes = comparisons = 0;
    std::vector<EntityID> expected;
    const auto start = std::chrono::steady_clock::now();
    for (auto i : dense)
        if (Registry::IsAlive(i) && ComponentManager::HasComponent<ScriptComponent>(i) && Legacy(scripts[i].AssetPath))
            expected.push_back(i);
    auto old = probes;
    probes = 0;
    const auto mid = std::chrono::steady_clock::now();
    const auto actual = EntitiesUsingBlueprint();
    const auto end = std::chrono::steady_clock::now();
    CHECK(expected == actual);
    using Us = std::chrono::duration<double, std::micro>;
    std::cout << label << ": filesystem calls " << old << " -> " << probes
              << ", comparisons " << comparisons << ", us " << Us(mid - start).count()
              << " -> " << Us(end - mid).count() << '\n';
    budget &= comparisons <= calls && probes <= maxQueries;
}

int main() {
    auto local = fs::path(u8"assets/\u30c6\u30b9\u30c8.unabp");
    std::ofstream(local) << "first";
    std::ofstream("other.unabp") << "second";
    std::error_code ec;
    fs::create_hard_link(local, "alias.unabp", ec);
    const bool hardlink = !ec;
    if (!hardlink) std::cout << "SKIP: hardlink denied; testing a real relative alias instead\n";
    const auto alias = hardlink ? std::string("alias.unabp") : PathToUtf8(local);
    s.Path = fs::absolute(local);
    auto exact = PathToUtf8(s.Path);
    auto junction = PathToUtf8("junction" / local.filename());
    if (fs::exists("junction")) CHECK(SamePath(junction));
    CHECK(SamePath(alias) && SamePath(PathToUtf8(local)));
    CHECK(!SamePath("") && !SamePath("other.unabp"));
    CHECK(SamePath(PathToUtf8(s.Path.parent_path() / "nonexistent" / ".." / local.filename())));

    for (size_t i = 0; i < 3002; ++i) {
        dense.push_back(3001 - i);
        scripts[i].AssetPath = exact;
    }
    Compare("exact x3000", 1, 0);
    for (auto& script : scripts) script.AssetPath = alias;
    Compare("alias x3000", 1, 2);
    std::vector<std::string> names = {exact, alias, "other.unabp", "", PathToUtf8(local),
                                      "absent.unabp", junction, PathToUtf8(s.Path.parent_path() / "." / local.filename())};
    for (size_t i = 0; i < scripts.size(); ++i) scripts[i].AssetPath = names[i % names.size()];
    Compare("mixed + stale entities", names.size(), 10);
    if (hardlink) {
        fs::rename("alias.unabp", "previous.unabp", ec);
        CHECK(!ec);
        fs::create_hard_link("other.unabp", "alias.unabp", ec);
        CHECK(!ec);
    } else {
        fs::rename(local, "previous.unabp", ec);
        CHECK(!ec);
    }
    CHECK(!SamePath(alias));
    Compare("changed filesystem", names.size(), 10);
    s.Path = "other.unabp";
    scripts[0].AssetPath = alias;
    Compare("new document + edited script", names.size(), 12);
    s.Path = "Missing/Folder/Test.unabp";
    probes = 0;
    CHECK(SamePath("missing/./folder/test.UNABP"));
    budget &= probes == 0;
    CHECK(!SamePath("missing/different.unabp"));
    s.Path.clear();
    CHECK(!SamePath(exact) && EntitiesUsingBlueprint().empty());
    CHECK(budget);
    std::cout << "PASS: paths, changed files, entity order, per-scan cache\n";
}
"""

work = window.parents[2] / "build/obj"
work.mkdir(parents=True, exist_ok=True)
with TemporaryDirectory(prefix="blueprint-path-", dir=work) as temp:
    root = Path(temp)
    (root / "assets").mkdir()
    junction = subprocess.run(
        ["cmd", "/d", "/c", "mklink", "/J", "junction", "assets"], cwd=root, capture_output=True
    )
    if junction.returncode:
        print("SKIP: temporary junction not permitted", flush=True)
    else:
        print("Temporary junction created", flush=True)
    (root / "paths.cpp").write_text(test, encoding="utf-8")
    subprocess.run(["cl", "/nologo", "/O2", "/std:c++20", "/EHsc", "/utf-8", "paths.cpp"], cwd=root, check=True)
    subprocess.run([str(root / "paths.exe")], cwd=root, check=True)

