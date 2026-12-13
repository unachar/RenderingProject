"""MSVC x64: python tools/asset_delete_metadata_test.py.

Test the confirmed-delete logic and the real AssetRegistry refresh in a private
temporary Asset tree. No engine window, original assets or settings are used.
"""
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory

root = Path(__file__).resolve().parents[1]
editor = (root / "source/editor/editorassets.cpp").read_text(encoding="utf-8-sig")
assets = root / "source/assets"
jsoncpp = root / "External/RTXNS/external/donut/thirdparty/jsoncpp"


def function(name, indent=""):
    start = editor.index(name)
    end = editor.index("\n" + indent + "}", start) + len(indent) + 2
    return editor[start:end] + "\n"


begin = editor.index("            for (const auto& target : pendingDeletePaths)")
end = editor.index("            ImGui::CloseCurrentPopup();", begin)
confirmed = editor[begin:end]

SOURCE = r"""
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "assetregistry.h"
#include <algorithm>
#include <cstdio>
#include <cstdarg>
#include <cwctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>
#include <unordered_set>

using namespace std;
namespace fs = std::filesystem;
unsigned failures;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %d: %s\n", __LINE__, #c); ++failures; } } while(false)

fs::path removedByRace;
// Model a main file changing between a status query and remove(), with false and no error.
bool FixtureRemove(const fs::path& path, error_code& ec) {
    if (!removedByRace.empty() && path == removedByRace) {
        ec.clear();
        return false;
    }
    return fs::remove(path, ec);
}
""" + function("string PathToUtf8(", "    ") + function("filesystem::path CanonicalOf(", "    ") + r"""
namespace MaterialManager {
    AssetRegistry registry(fs::absolute("asset"));
    void Refresh() {
        string error;
        CHECK(registry.Refresh(error));
    }
}
struct ImGuiManager {
    static inline fs::path m_AssetRoot = fs::absolute("asset");
    static inline vector<fs::path> m_AssetClipboard, m_SelectedAssetPaths;
    static inline fs::path m_SelectedAssetPath, m_AssetSelectionAnchor;
    static inline unordered_set<wstring> m_SelectedAssetKeys;
    static inline vector<string> logs;
    static inline bool m_AssetClipboardCut = true, m_AssetBrowserRescan = false;
    static void Confirm(vector<fs::path> pendingDeletePaths) {
        error_code ec;
""" + confirmed.replace("filesystem::remove(", "FixtureRemove(") + r"""
    }
    static void AddLog(const char* format, ...) {
        char text[1024];
        va_list args;
        va_start(args, format);
        vsnprintf(text, sizeof(text), format, args);
        va_end(args);
        logs.emplace_back(text);
    }
    static wstring AssetSelectionKey(const fs::path&);
    static bool IsInsideAssetRoot(const fs::path&);
    static void ClearAssetSelection();
    static void AddAssetToSelection(const fs::path&);
    static void RemoveAssetFromSelection(const fs::path&);
    static void DeleteAssetPath(const fs::path&);
};
""" + "".join(function(name).replace("filesystem::remove(", "FixtureRemove(") for name in (
    "wstring ImGuiManager::AssetSelectionKey(",
    "bool ImGuiManager::IsInsideAssetRoot(",
    "void ImGuiManager::ClearAssetSelection(",
    "void ImGuiManager::AddAssetToSelection(",
    "void ImGuiManager::RemoveAssetFromSelection(",
    "void ImGuiManager::DeleteAssetPath(",
)) + r"""

using E = ImGuiManager;
const auto workspace = fs::current_path();

void Write(const fs::path& file, const string& bytes) {
    const auto relative = fs::absolute(file).lexically_normal().lexically_relative(workspace);
    if (relative.empty() || *relative.begin() == "." || *relative.begin() == "..")
        std::abort();
    fs::create_directories(file.parent_path());
    std::ofstream(file, ios::binary) << bytes;
}
string Read(const fs::path& file) {
    ifstream stream(file, ios::binary);
    return {istreambuf_iterator<char>(stream), istreambuf_iterator<char>()};
}
struct AssetFixture {
    fs::path Main, Meta, Graph, Recovery;
    AssetHandle OriginalHandle;
    AssetFixture(const fs::path& file, AssetHandle handle)
        : Main(file), Meta(file.wstring() + L".meta"), Graph(file.wstring() + L".graph.json"),
          Recovery(file.wstring() + L".graph.recovery.json"), OriginalHandle(handle) {
        Write(Main, "material");
        Write(Meta, FormatAssetHandle(handle) + "\n");
        Write(Graph, "graph");
        Write(Recovery, "recovery");
    }
    void CheckPreserved(bool registered = true) const {
        CHECK(Read(Main) == "material" && Read(Meta) == FormatAssetHandle(OriginalHandle) + "\n");
        CHECK(Read(Graph) == "graph" && Read(Recovery) == "recovery");
        if (registered)
            CHECK(MaterialManager::registry.Resolve(OriginalHandle) == Main);
    }
    void CheckGone() const {
        CHECK(!fs::exists(Main) && !fs::exists(Meta) && !fs::exists(Graph) && !fs::exists(Recovery));
        CHECK(MaterialManager::registry.Resolve(OriginalHandle).empty());
    }
};

int main() {
    CHECK(E::m_AssetRoot.parent_path() == workspace && E::m_AssetRoot.filename() == "asset");
    AssetFixture locked(E::m_AssetRoot / "Locked.material", 1);
    AssetFixture good(E::m_AssetRoot / "Good.material", 2);
    AssetFixture outside(workspace / "asset-other" / "Outside.material", 3);
    MaterialManager::Refresh();
    CHECK(MaterialManager::registry.Resolve(1) == locked.Main);
    const HANDLE handle = CreateFileW(locked.Main.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    CHECK(handle != INVALID_HANDLE_VALUE);
    E::m_AssetClipboard = {locked.Main, good.Main, outside.Main};
    E::AddAssetToSelection(locked.Main);
    E::AddAssetToSelection(good.Main);
    E::Confirm({locked.Main, good.Main, outside.Main});
    locked.CheckPreserved();
    outside.CheckPreserved(false);
    good.CheckGone();
    CHECK(E::m_AssetClipboard == (vector<fs::path>{locked.Main, outside.Main}));
    CHECK(E::m_SelectedAssetPaths == vector<fs::path>{locked.Main} && E::m_AssetClipboardCut);
    const auto logged = [](const char* prefix, const fs::path& path) {
        return std::any_of(E::logs.begin(), E::logs.end(), [&](const std::string& line) {
            return line.starts_with(prefix) && line.find(PathToUtf8(path)) != std::string::npos;
        });
    };
    CHECK(logged("削除失敗:", locked.Main) && logged("削除:", good.Main) &&
          logged("削除中止（asset外）:", outside.Main) && E::m_AssetBrowserRescan);
    CHECK(CloseHandle(handle));
    E::Confirm({locked.Main});
    locked.CheckGone();
    CHECK(E::m_AssetClipboard == vector<fs::path>{outside.Main});

    AssetFixture race(E::m_AssetRoot / "Race.material", 4);
    removedByRace = race.Main;
    E::Confirm({race.Main});
    removedByRace.clear();
    race.CheckPreserved();

    const auto missing = E::m_AssetRoot / "Missing.material";
    auto orphan = missing; orphan += L".meta";
    Write(orphan, "keep");
    const auto folder = E::m_AssetRoot / "Nested";
    AssetFixture child(folder / "Child.material", 5);
    CHECK(folder.parent_path() == E::m_AssetRoot && folder.lexically_normal() == folder);
    E::Confirm({missing, folder});
    CHECK(Read(orphan) == "keep" && !fs::exists(folder));
    child.CheckGone();

    // remove_all may report an error after removing other descendants; the folder itself
    // and its own metadata must not be treated as successfully removed.
    const auto lockedFolder = E::m_AssetRoot / "LockedFolder";
    const auto childLock = lockedFolder / "busy.txt";
    auto folderMeta = lockedFolder; folderMeta += L".meta";
    CHECK(lockedFolder.parent_path() == E::m_AssetRoot && lockedFolder.lexically_normal() == lockedFolder);
    Write(childLock, "busy");
    Write(folderMeta, "folder identity");
    const HANDLE folderGate = CreateFileW(childLock.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                          OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    CHECK(folderGate != INVALID_HANDLE_VALUE);
    E::Confirm({lockedFolder});
    CHECK(fs::is_directory(lockedFolder) && Read(childLock) == "busy" && Read(folderMeta) == "folder identity");
    CHECK(CloseHandle(folderGate));
    E::Confirm({lockedFolder});
    CHECK(!fs::exists(lockedFolder) && !fs::exists(folderMeta));

    printf("Asset delete metadata: %u failures\n", failures);
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
"""


if __name__ == "__main__":
    with TemporaryDirectory() as tmp:
        folder = Path(tmp).resolve()
        (folder / "test.cpp").write_text(SOURCE, encoding="utf-8")
        files = [str(jsoncpp / "src/lib_json" / f"json_{part}.cpp") for part in ("reader", "value", "writer")]
        subprocess.run(["cl", "/nologo", "/std:c++20", "/utf-8", "/EHsc", "/O2", "/DNOMINMAX",
                        f"/I{assets}", f"/I{jsoncpp / 'include'}", "test.cpp", str(assets / "assetregistry.cpp"),
                        str(assets / "materialasset.cpp"), *files], cwd=folder, check=True)
        subprocess.run([str(folder / "test.exe")], cwd=folder, check=True, timeout=20)
