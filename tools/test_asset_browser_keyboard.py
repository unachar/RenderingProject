"""C++20: exercise the browser's keyboard and selection code with synthetic ImGui input."""
import os
from pathlib import Path
import shutil
import subprocess
from tempfile import TemporaryDirectory


editor = Path(__file__).resolve().parents[1] / "source/editor"
assets = (editor / "editorassets.cpp").read_text(encoding="utf-8-sig")


def section(start, end):
    first = assets.index(start)
    return assets[first:assets.index(end, first)]


keyboard = section("    auto indexOf = ", "    if (keyboardFocusIndex >= 0)")
selection = section("wstring ImGuiManager::AssetSelectionKey(", "void ImGuiManager::OpenAssetItem(")
source = r"""
#include "assetbrowserlisting.h"
#include <cassert>
#include <cwctype>
#include <initializer_list>
#include <unordered_set>
using namespace std;
using Path = filesystem::path;

enum Key {
    ImGuiKey_A, ImGuiKey_Escape, ImGuiKey_Delete, ImGuiKey_F2, ImGuiKey_C, ImGuiKey_X, ImGuiKey_V,
    ImGuiKey_D, ImGuiKey_Enter, ImGuiKey_KeypadEnter, ImGuiKey_Backspace, ImGuiKey_UpArrow, ImGuiKey_DownArrow,
    ImGuiKey_RightArrow, ImGuiKey_LeftArrow, ImGuiKey_Home, ImGuiKey_End, ImGuiKey_Space
};
struct ImGuiIO { bool KeyCtrl = false, KeyShift = false, KeyAlt = false, WantTextInput = false; };
namespace ImGui {
    ImGuiIO io;
    bool active = false, held = false;
    unsigned keys = 0;
    const ImGuiIO& GetIO() { return io; }
    bool IsAnyItemActive() { return active; }
    bool IsKeyPressed(Key k, bool repeat = true) { return (!held || repeat) && (keys & (1u << k)); }
}

// Count accesses to listing paths, not elapsed time. SyncAssetSelection still checks the focus.
size_t visits = 0;
struct Row : AssetBrowserItem {
    const filesystem::path& path() const { ++visits; return AssetBrowserItem::path(); }
};
vector<Row> entries;
struct ImGuiManager {
    Path m_SelectedAssetPath, m_AssetSelectionAnchor, m_RenamingAssetPath, revealedPrefab;
    Path m_CurrentAssetDirectory = "asset/models", m_AssetRoot = "asset";
    vector<Path> m_SelectedAssetPaths, pendingDeletePaths;
    unordered_set<wstring> m_SelectedAssetKeys;
    bool listFocused = true, scrollToPrefab = false, deleteRequested = false;
    int columnCount = 4;
    wstring AssetSelectionKey(const Path&);
    bool IsAssetSelected(const Path&);
    void ClearAssetSelection();
    void SelectAssetOnly(const Path&);
    void AddAssetToSelection(const Path&);
    void RemoveAssetFromSelection(const Path&);
    void SyncAssetSelection();
    vector<Path> GetSelectedAssetPaths();
    void BeginAssetRename(const Path& p) { m_RenamingAssetPath = p; }
    void CopyAssetsToClipboard(bool) { assert(false); }
    void PasteAssetClipboard(const Path&) { assert(false); }
    void DuplicateSelectedAssets() { assert(false); }
    void OpenAssetItem(const Path&) { assert(false); }

    int frame(initializer_list<Key> keys = {}) {
        visits = 0;
        ImGui::keys = 0;
        for (Key k : keys) ImGui::keys |= 1u << k;
        SyncAssetSelection();
""" + keyboard + r"""
        return keyboardFocusIndex;
    }
};
""" + selection + r"""
int main() {
    ImGuiManager b;
    auto& io = ImGui::io;
    entries.resize(10000);
    for (size_t i = 0; i < entries.size(); ++i)
        entries[i].Path = "asset/models/ship_" + to_string(i) + ".prefab";

    b.SelectAssetOnly(entries.back().Path);
    assert(b.frame() == -1 && visits == 0);
    assert(b.frame({ImGuiKey_Home}) == 0 && visits == 1);
    assert(b.frame({ImGuiKey_End}) == 9999 && visits == 1);
    assert(b.frame({ImGuiKey_RightArrow}) == 9999);

    entries.resize(10); // filtered out the old focus
    assert(b.frame() == -1 && visits == 0);
    io.KeyCtrl = true;
    assert(b.frame({ImGuiKey_Space}) == -1 && b.m_SelectedAssetPath == "asset/models/ship_9999.prefab");
    io.KeyCtrl = false;
    assert(b.frame({ImGuiKey_DownArrow}) == 0);
    b.m_SelectedAssetPath = "ASSET/models/./SHIP_3.prefab";
    assert(b.frame({ImGuiKey_DownArrow}) == 7 && b.m_SelectedAssetPaths.size() == 1);
    ImGui::held = true;
    assert(b.frame({ImGuiKey_UpArrow}) == 3);
    assert(b.frame({ImGuiKey_End}) == -1 && visits == 0);
    ImGui::held = false;
    io.KeyShift = true;
    assert(b.frame({ImGuiKey_RightArrow, ImGuiKey_LeftArrow, ImGuiKey_End}) == 4);
    assert(b.m_SelectedAssetPaths == (vector<Path>{entries[3].Path, entries[4].Path}));
    io.KeyCtrl = true;
    assert(b.frame({ImGuiKey_UpArrow}) == 0 && b.m_SelectedAssetPaths.size() == 5);
    io.KeyShift = false;
    assert(b.frame({ImGuiKey_RightArrow, ImGuiKey_Space}) == 1);
    assert(b.frame({ImGuiKey_Space}) == -1 && !b.IsAssetSelected(entries[1].Path));
    assert(b.m_SelectedAssetPath == entries[2].Path && b.m_SelectedAssetPaths.size() == 4);

    io = {};
    b.listFocused = false;
    assert(b.frame({ImGuiKey_RightArrow}) == -1 && visits == 0);
    b.listFocused = true;
    io.WantTextInput = true;
    assert(b.frame({ImGuiKey_RightArrow}) == -1 && visits == 0);
    io.WantTextInput = false;
    ImGui::active = true;
    assert(b.frame({ImGuiKey_RightArrow}) == -1 && visits == 0);
    ImGui::active = false;
    assert(b.frame({ImGuiKey_F2, ImGuiKey_End}) == -1 && !b.m_RenamingAssetPath.empty());
    assert(b.frame({ImGuiKey_RightArrow}) == -1 && visits == 0);
    b.m_RenamingAssetPath.clear();
    assert(b.frame({ImGuiKey_Backspace}) == -1 && b.m_CurrentAssetDirectory == "asset");
    assert(b.m_SelectedAssetPath == "asset/models");
    b.scrollToPrefab = true;
    b.revealedPrefab = "asset/new.prefab";
    assert(b.frame() == -1 && b.scrollToPrefab);
    entries[5].Path = b.revealedPrefab;
    assert(b.frame() == 5 && !b.scrollToPrefab);
    assert(b.frame() == -1 && visits == 0);
}
"""


if __name__ == "__main__":
    compiler = os.environ.get("CXX") or ("cl" if shutil.which("cl") else "c++")
    with TemporaryDirectory() as tmp:
        work = Path(tmp)
        (work / "test.cpp").write_text(source, encoding="utf-8")
        if Path(compiler).stem.lower() == "cl":
            flags = ["/nologo", "/std:c++20", "/EHsc", "/utf-8", "/O2", f"/I{editor}"]
        else:
            flags = ["-std=c++20", "-O2", f"-I{editor}", "-o", "test.exe"]
        subprocess.run([compiler, *flags, "test.cpp"], cwd=work, check=True)
        subprocess.run([str(work / "test.exe")], cwd=work, check=True, timeout=15)
        print("Asset browser keyboard: idle path visits, selection, shortcuts and prefab reveal passed.")
