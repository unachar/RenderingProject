"""MSVC x64: exercise real listing snapshots, cell queries, registration and selection.

The test creates its own disposable asset tree. ImGui drawing and GPU thumbnail
work are replaced by observations of labels and requested handles/priorities.
"""
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory


root = Path(__file__).resolve().parents[1] / "source"
editor = (root / "editor/editorassets.cpp").read_text(encoding="utf-8-sig")
material = (root / "assets/materialasset.cpp").read_text(encoding="utf-8-sig")


def section(start, end, text=editor):
    first = text.index(start)
    return text[first:text.index(end, first)]


source = r"""
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "assetbrowserlisting.h"
#include "assetregistry.h"
#include <cassert>
#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <cwctype>
#include <fstream>
#include <iomanip>
#include <new>
#include <sstream>
#include <thread>
using namespace std;
namespace fs = std::filesystem;
""" + section("std::string FormatAssetHandle(", "bool MaterialSerializer::Validate(", material) + \
    section("    string PathToUtf8(", "    filesystem::path CanonicalOf(") + r"""
static thread_local size_t allocations;
void* operator new(size_t bytes) {
    ++allocations;
    if (void* p = malloc(bytes ? bytes : 1)) return p;
    throw bad_alloc();
}
void operator delete(void* p) noexcept { free(p); }
void operator delete(void* p, size_t) noexcept { free(p); }

namespace MaterialManager {
    AssetRegistry& Registry() { static AssetRegistry registry("asset"); return registry; }
}
namespace ImGui { double now; double GetTime() { return now; } }
namespace VirtualGeometryDebug { void DrawAssetInspector(const fs::path&) {} }
enum class ThumbnailPriority { Visible, Selected };
using ThumbnailHandle = AssetHandle;
namespace AssetThumbnailManager {
    vector<pair<AssetHandle, ThumbnailPriority>> requests;
    ThumbnailHandle Request(AssetHandle handle, ThumbnailPriority priority) {
        requests.emplace_back(handle, priority);
        return handle;
    }
}

struct ImGuiManager {
    fs::path m_SelectedAssetPath, listedDirectory;
    unordered_set<wstring> m_SelectedAssetKeys;
    unordered_map<string, AssetHandle> browserHandles;
    AssetBrowserListing listing;
    vector<AssetBrowserItem> entries;
    bool m_AssetBrowserRescan = false;
    string failed;
    void AddLog(const char*, const char* path, const char*) { failed = path; }
    wstring AssetSelectionKey(const fs::path&);
    bool IsAssetSelected(const fs::path&);

    void scan(const fs::path& m_CurrentAssetDirectory) {
        ++ImGui::now;
        do {
""" + section("    const bool directoryChanged = listedDirectory", "    if (listingChanged || directoryChanged ||") + r"""
            if (listingChanged || directoryChanged) {
                entries = listing.Items();
                listedDirectory = m_CurrentAssetDirectory;
            }
            std::this_thread::yield();
        } while (listing.Loading());
        assert(!listing.Error());
        for (const auto& entry : entries) assert(entry.Key == PathToUtf8(entry.path()));
    }

    size_t draw() {
        AssetThumbnailManager::requests.clear();
        size_t labels = 0;
""" + section("    const auto browserHandle =", "    const int columnCount =") + r"""
        for (size_t i = 0; i < entries.size(); ++i) {
""" + section("                    const filesystem::path& path = entries[i].path();", "                    ImGui::PushID(itemId") + \
    section("                    ThumbnailHandle thumbnail;", "                    if (thumbnail.State ==") + r"""
            assert(displayName == (fileName.empty() ? entries[i].Key : fileName));
            labels += displayName.size();
        }
        return labels;
    }
};
""" + section("wstring ImGuiManager::AssetSelectionKey(", "void ImGuiManager::ClearAssetSelection(") + r"""
void writeAsset(const fs::path& path, AssetHandle handle) {
    ofstream(path) << "fixture";
    ofstream(fs::path(path.wstring() + L".meta")) << FormatAssetHandle(handle);
}

int main() {
    using namespace AssetThumbnailManager;
    using enum ThumbnailPriority;
    ImGuiManager ui;
    const fs::path folder = "asset/Stage";
    const fs::path other = "asset/other";
    fs::create_directories(folder);
    fs::create_directories(other);
    const fs::path name = L"長い名前_空白 と絵文字_\U0001F30F.prefab";
    const auto original = folder / name;
    writeAsset(original, 101);
    writeAsset(other / name, 102);
    ui.scan(folder);
    assert(ui.entries.size() == 1 && ui.entries.front().Name == PathToUtf8(name));
    ui.m_SelectedAssetPath = original;
    ui.m_SelectedAssetKeys.insert(ui.AssetSelectionKey(fs::path(L"asset\\STAGE\\.\\") / name));
    ui.draw();
    assert(requests.size() == 2 && requests[0] == requests[1] && requests[1] == make_pair(AssetHandle{101}, Selected));
    assert(ui.browserHandles.size() == 1);
    // Selection normalizes case and '..', but the thumbnail map uses exact generic UTF-8 keys.
    ui.m_SelectedAssetPath = fs::path(L"asset\\other\\..\\Stage") / name;
    ui.entries.front().Name.clear();
    assert(ui.draw() == PathToUtf8(original).size());
    assert(ui.browserHandles.size() == 2 && ui.browserHandles.at(PathToUtf8(original)) == 101);
    assert(ui.browserHandles.at(PathToUtf8(ui.m_SelectedAssetPath)) == 101);
    const auto alternateCase = fs::path("asset/STAGE") / name;
    if (fs::exists(alternateCase)) {
        ui.m_SelectedAssetPath = alternateCase;
        ui.draw();
        assert(ui.browserHandles.size() == 3 && ui.browserHandles.at(PathToUtf8(alternateCase)) == 101);
        assert(requests[0] == requests[1] && requests[1].second == Selected);
    }
    // A filter can replace the displayed rows without clearing the handle map.
    ui.m_SelectedAssetPath = original;
    vector<AssetBrowserItem>().swap(ui.entries);
    ui.draw();
    assert(requests.size() == 1 && requests[0].first == 101 && ui.browserHandles.at(PathToUtf8(original)) == 101);
    ui.entries = ui.listing.Items();

    const auto meta = fs::path(original.wstring() + L".meta");
    const auto oldTime = fs::last_write_time(meta);
    ofstream(meta) << FormatAssetHandle(103);
    fs::last_write_time(meta, oldTime + chrono::seconds(5));
    ui.scan(folder);
    assert(ui.browserHandles.empty() && ui.entries.front().MetadataTime != oldTime);
    ui.draw();
    assert(requests.size() == 2 && requests[0].first == 103 && requests[1].first == 103);

    ui.m_SelectedAssetPath.clear();
    ui.m_SelectedAssetKeys.clear();
    string error;
    const auto moved = other / L"Moved.prefab";
    assert(MaterialManager::Registry().Move(103, moved, error));
    ui.browserHandles.clear();
    ui.draw(); // A stale snapshot of a moved asset should still request a rescan.
    assert(ui.m_AssetBrowserRescan && requests.front().first == 0 && ui.failed.empty());
    ui.scan(other);
    ui.draw();
    assert(ui.browserHandles.size() == 2 && ui.browserHandles.at(PathToUtf8(other / name)) == 102);
    assert(ui.browserHandles.at(PathToUtf8(moved)) == 103 && requests[0].second == Visible);
    ofstream("asset/other/broken.obj") << "x";
    ofstream("asset/other/broken.obj.meta") << "bad";
    ui.scan(other);
    ui.draw();
    assert(ui.failed == "asset/other/broken.obj" && !ui.m_AssetBrowserRescan);

    for (int i = 0; i < 120; ++i) {
        writeAsset(folder / ("long_thumbnail_item_" + to_string(i) + ".png"), 1000 + i);
    }
    ui.scan(folder);
    assert(ui.entries.size() == 120);
    const auto labels = ui.draw();
    assert(requests.size() == 120 && ui.browserHandles.size() == 120);
    const auto expected = requests;
    allocations = 0;
    const auto repeated = ui.draw();
    const size_t warm = allocations;
    assert(repeated == labels && requests == expected);
    printf("120 warm cell key/label queries: %zu allocations\n", warm);
    return warm == 0 ? 0 : 1;
}
"""


def test_asset_browser_cell_keys():
    with TemporaryDirectory() as tmp:
        path = Path(tmp)
        (path / "test.cpp").write_text(source, encoding="utf-8")
        subprocess.run(["cl", "/nologo", "/std:c++20", "/utf-8", "/EHsc", "/O2", "/DNOMINMAX",
                        f"/I{root / 'editor'}", f"/I{root / 'assets'}", "test.cpp",
                        str(root / "assets/assetregistry.cpp")], cwd=path, check=True, timeout=100)
        subprocess.run([path / "test.exe"], cwd=path, check=True, timeout=25)


if __name__ == "__main__":
    test_asset_browser_cell_keys()
