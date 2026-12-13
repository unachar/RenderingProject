"""MSVC x64 prompt: python tools/prefab_folder_drop_test.py.

Uses the actual drop and inspector handlers, hierarchy traversal, prefab validator
and native file write with a small ECS/draw fixture. No window or real assets.
"""
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory

root = Path(__file__).resolve().parents[1]
editor = root / "source/editor"
assets = (editor / "editorassets.cpp").read_text(encoding="utf-8-sig")
scene = (editor / "editorscene.cpp").read_text(encoding="utf-8-sig")
jsoncpp = root / "External/RTXNS/external/donut/thirdparty/jsoncpp"
modern = "filesystem::path ImGuiManager::CreatePrefabFromDrop(" in assets


def block(src, name, indent=""):
    start = src.rfind("\n", 0, src.index(name)) + 1
    end = src.index("\n" + indent + "}", start) + len(indent) + 2
    return src[start:end] + "\n"


source = r"""
#include <windows.h>
#include <json/json.h>
#include "editor/prefabformat.h"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <sstream>
#include <string_view>
using namespace std;
using EntityID = unsigned;
constexpr EntityID g_kINVALID_ENTITY = UINT32_MAX;
unsigned failures;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %d: %s\n", __LINE__, #c); ++failures; } } while(false)
struct NameComponent {
    string Name;
    string PrefabAssetPath;
    EntityID PrefabLocalId = g_kINVALID_ENTITY;
    bool IsPrefabRoot = false;
};
enum class ComponentType { NAME };
struct XMFLOAT3 { float x, y, z; };
struct TransformComponent {};
struct EntitySnapshot { EntityID Id; NameComponent Name; };
struct Entity {
    NameComponent Name;
    uint64_t Generation = 1;
    EntityID Parent = g_kINVALID_ENTITY;
};
vector<Entity> entities(5);
vector<EntitySnapshot> undo;
vector<filesystem::path> moved;
unsigned otherUpdates;
struct Registry {
    struct EntityRef { EntityID Id = g_kINVALID_ENTITY; uint64_t Generation = 0; };
    static EntityRef GetEntityRef(EntityID id) {
        return id < entities.size() ? EntityRef{id, entities[id].Generation} : EntityRef{};
    }
    static bool IsCurrent(const EntityRef& ref) {
        return ref.Id < entities.size() && ref.Generation == entities[ref.Id].Generation;
    }
};
struct ComponentManager {
    template<class T> static bool HasComponent(EntityID id) { return id < entities.size(); }
    template<class T> static T& GetComponentUnchecked(EntityID id) { return entities.at(id).Name; }
    static void AddComponent(EntityID, ComponentType) { abort(); }
};
namespace SceneHierarchy {
    bool HasTransform(EntityID id) { return id < entities.size(); }
    EntityID Parent(EntityID id) { return id < entities.size() ? entities[id].Parent : g_kINVALID_ENTITY; }
    vector<EntityID> Entities() { return {0, 1, 2, 3, 4}; }
    void Update() {}
}
namespace SceneFile {
    constexpr int kVersion = 1;
    struct Archive {
        explicit Archive(string& body) : Body(body) {}
        string& Body;
        const unordered_map<EntityID, EntityID>* EntityMap = nullptr;
    };
}
void VisitLiveEntityThunk(SceneFile::Archive& archive, EntityID id) {
    const auto parent = archive.EntityMap->find(entities.at(id).Parent);
    const string parentId = parent == archive.EntityMap->end() ? "-1" : to_string(parent->second);
    archive.Body = R"("transform":{"parent":)" + parentId + R"(},"light":{"intensity":)" + to_string(id + 3) + "}";
}

struct ImGuiPayload { const void* Data; int DataSize; };
namespace ImGui {
    const char* type;
    ImGuiPayload payload;
    const ImGuiPayload* AcceptDragDropPayload(const char* key) { return strcmp(type, key) == 0 ? &payload : nullptr; }
}
constexpr const char* kAssetMultiPayload = "ASSET_MULTI";
constexpr const char* kAssetDirectoryPayload = "ASSET_FOLDER";
constexpr const char* AssetPayloadType = "MATERIAL_HANDLE";
struct AssetDragPayload { unsigned Handle; };
namespace MaterialManager {
    struct DummyRegistry { filesystem::path Resolve(unsigned) { return "asset/resolved.material"; } };
    DummyRegistry Registry() { return {}; }
}
""" + block(assets, "string PathToUtf8(", "    ") + block(assets, "filesystem::path CanonicalOf(", "    ") + \
    block(scene, "struct SaveResult", "    ") + ";\nmutex g_SaveFileMutex;\n" + \
    block(scene, "SaveResult WriteSceneFile(", "    ") + block(scene, "string StreamSceneJson(", "    ") + r"""
struct ImGuiManager {
    static inline vector<EntityID> m_SelectedEntities;
    static inline vector<filesystem::path> m_DraggedAssetPaths;
    static inline filesystem::path m_AssetRoot = "asset";
    static inline filesystem::path m_CurrentAssetDirectory = "asset";
    static inline filesystem::path m_LastRelocatedAssetPath, m_SelectedAssetPath, m_AssetSelectionAnchor;
    static inline bool m_AssetBrowserRescan = false;
    static void AddLog(const char*, ...) {}
    static bool IsEditableEntity(EntityID id) { return id < entities.size(); }
    static bool IsInsideAssetRoot(const filesystem::path& path);
    static string MakeRelativeAssetPath(const filesystem::path& path);
    static filesystem::path MakeUniqueAssetPath(const filesystem::path&, const filesystem::path&, const filesystem::path&);
    static const char* GetEntityDisplayName(EntityID id) { return entities.at(id).Name.Name.c_str(); }
    static void FinalizeUndoCaptureIfIdle(bool) {}
    static EntitySnapshot CaptureEntity(EntityID id) { return {id, entities.at(id).Name}; }
    static void PushUndoGroup(const vector<EntitySnapshot>& snapshots) { undo = snapshots; }
    static void SelectEntity(EntityID id) { m_SelectedEntities = {id}; }
    static EntityID GetPrefabRoot(EntityID id);
    static EntityID LoadPrefabInstance(const filesystem::path&, EntityID, const TransformComponent*, const XMFLOAT3*,
                                       vector<EntitySnapshot>*) { ++otherUpdates; return g_kINVALID_ENTITY; }
    static void ClearAssetSelection() {}
    static void AddAssetToSelection(const filesystem::path&) {}
    static bool MoveAssetPath(const filesystem::path& source, const filesystem::path&) { moved.push_back(source); return true; }
""" + (r"""
    static Registry::EntityRef CapturePrefabDragRoot();
    static bool CreatePrefabFromSelection();
    static filesystem::path CreatePrefabFromDrop(const Registry::EntityRef&, const filesystem::path&);
    static filesystem::path AcceptAssetMoveDrop(const filesystem::path&);
    static bool SavePrefabAsset(EntityID, const filesystem::path&, bool createOnly = false);
""" if modern else r"""
    static void AcceptAssetMoveDrop(const filesystem::path&);
    static bool SavePrefabAsset(EntityID, const filesystem::path&);
""") + r"""
};
""" + "".join(block(assets, name) for name in (
    "ImGuiManager::IsInsideAssetRoot(", "ImGuiManager::MakeRelativeAssetPath(",
    "ImGuiManager::MakeUniqueAssetPath(", "ImGuiManager::AcceptAssetMoveDrop("
)) + "".join(block(scene, name) for name in ("ImGuiManager::GetPrefabRoot(", "ImGuiManager::SavePrefabAsset(")) + (
    block(scene, "ImGuiManager::CapturePrefabDragRoot(") + block(assets, "ImGuiManager::CreatePrefabFromDrop(")
    + block(scene, "ImGuiManager::CreatePrefabFromSelection(") if modern else ""
) + ("#define HAS_PREFAB_DRAG_ROOT\n" if modern else "") + r"""
using E = ImGuiManager;
string Read(const filesystem::path& p) {
    ifstream stream(p, ios::binary);
    return {istreambuf_iterator<char>(stream), istreambuf_iterator<char>()};
}
void DropRoot(Registry::EntityRef root, const filesystem::path& dir) {
    ImGui::type = "SCENE_ENTITIES";
    ImGui::payload = {&root, sizeof(root)};
    E::AcceptAssetMoveDrop(dir);
}
int main() {
    filesystem::create_directories("asset/nested");
    filesystem::create_directories("outside");
    entities[0].Name.Name = "反射/船.";
    entities[1].Name.Name = "Child";
    entities[1].Parent = 0;
    entities[2].Name.Name = "Other";
    entities[3].Name.Name = "Detached";
    entities[4].Name.Name = "Original";

    const filesystem::path occupied = L"asset/nested/反射_船.prefab";
    ofstream(occupied) << "original bytes";
    E::m_SelectedEntities = {0, 1};
    Registry::EntityRef root = Registry::GetEntityRef(0);
#ifdef HAS_PREFAB_DRAG_ROOT
    root = E::CapturePrefabDragRoot();
    CHECK(root.Id == 0);
    E::m_SelectedEntities.push_back(3);
    CHECK(E::CapturePrefabDragRoot().Id == g_kINVALID_ENTITY);
#endif

    // A selection change after drag start must not create a prefab from the wrong row.
    E::m_SelectedEntities = {2};
    DropRoot(root, "asset/nested");
    const filesystem::path created = L"asset/nested/反射_船 1.prefab";
    CHECK(Read(occupied) == "original bytes" && filesystem::is_regular_file(created));
    Json::Value prefab;
    string error;
    istringstream written(Read(created));
    CHECK(Json::parseFromStream(Json::CharReaderBuilder{}, written, &prefab, &error));
    CHECK(PrefabFormat::Validate(prefab, error));
    CHECK(prefab["entities"].size() == 2 && prefab["root"].asUInt() == 0);
    if (prefab["entities"].size() == 2) {
        CHECK(prefab["entities"][1]["transform"]["parent"].asUInt() == 0);
        CHECK(prefab["entities"][1]["light"]["intensity"].asUInt() == 4);
    }
    CHECK(entities[0].Name.IsPrefabRoot && entities[1].Name.PrefabLocalId == 1 &&
          entities[1].Name.PrefabAssetPath == entities[0].Name.PrefabAssetPath);
    CHECK(entities[2].Name.PrefabAssetPath.empty() && E::m_AssetBrowserRescan);
    CHECK(undo.size() == 2);
    for (const auto& snapshot : undo) CHECK(snapshot.Name.PrefabAssetPath.empty());

    const string oldLink = entities[0].Name.PrefabAssetPath;
    DropRoot(root, "asset"); // a linked root must not be detached or create a silent variant
    CHECK(!filesystem::exists(L"asset/反射_船.prefab") && entities[0].Name.PrefabAssetPath == oldLink);
    const auto stale = Registry::GetEntityRef(3);
    ++entities[3].Generation;
    E::m_SelectedEntities = {3};
    DropRoot(stale, "asset");
    CHECK(!filesystem::exists("asset/Detached.prefab"));
    DropRoot(Registry::GetEntityRef(4), "outside");
    CHECK(filesystem::is_empty("outside"));
    DropRoot(Registry::GetEntityRef(4), "asset"); // root/blank space destination
    CHECK(filesystem::is_regular_file("asset/Original.prefab"));
    entities[4].Parent = 3; // dropping the parent must not flatten the existing nested instance
    DropRoot(Registry::GetEntityRef(3), "asset");
    CHECK(!filesystem::exists("asset/Detached.prefab") && entities[4].Name.IsPrefabRoot);
#ifdef HAS_PREFAB_DRAG_ROOT
    CHECK(!E::SavePrefabAsset(2, occupied, true) && Read(occupied) == "original bytes");
    CHECK(entities[2].Name.PrefabAssetPath.empty());

    // The inspector's "save as prefab" is creation, not Apply. It must not rebind
    // a linked root, its child or an unlinked parent containing another instance.
    E::m_CurrentAssetDirectory = "asset/inspector";
    filesystem::create_directories(E::m_CurrentAssetDirectory);
    E::m_AssetBrowserRescan = false;
    undo.clear();
    const auto original = entities;
    for (EntityID id : {0u, 1u, 3u}) {
        E::m_SelectedEntities = {id};
        CHECK(!E::CreatePrefabFromSelection());
        CHECK(E::m_SelectedEntities == vector<EntityID>{id});
    }
    for (size_t i = 0; i < entities.size(); ++i) {
        CHECK(entities[i].Name.PrefabAssetPath == original[i].Name.PrefabAssetPath);
        CHECK(entities[i].Name.PrefabLocalId == original[i].Name.PrefabLocalId);
        CHECK(entities[i].Name.IsPrefabRoot == original[i].Name.IsPrefabRoot);
    }
    CHECK(filesystem::is_empty(E::m_CurrentAssetDirectory) && undo.empty() && !E::m_AssetBrowserRescan);

    // A missing asset root must not report a selection change.
    entities[4].Parent = g_kINVALID_ENTITY;
    entities[3].Parent = 2;
    E::m_SelectedEntities = {2, 3};
    const auto selected = E::m_SelectedEntities;
    E::m_AssetRoot = "missing";
    CHECK(!E::CreatePrefabFromSelection());
    CHECK(!filesystem::exists("missing") && entities[2].Name.PrefabAssetPath.empty() && undo.empty());
    CHECK(E::m_SelectedEntities == selected && !E::m_AssetBrowserRescan);
    E::m_AssetRoot = "asset";

    // Creation uses a unique staging file, not Apply's replaceable .prefab.tmp.
    ofstream("asset/inspector/Other.prefab") << "occupied";
    ofstream("asset/inspector/Other 1.prefab.tmp") << "unrelated";
    CHECK(E::CreatePrefabFromSelection());
    CHECK(Read("asset/inspector/Other.prefab") == "occupied");
    CHECK(Read("asset/inspector/Other 1.prefab.tmp") == "unrelated");
    CHECK(filesystem::is_regular_file("asset/inspector/Other 1.prefab"));
    CHECK(entities[2].Name.IsPrefabRoot && entities[2].Name.PrefabAssetPath == "asset/inspector/Other 1.prefab");
    CHECK(!entities[3].Name.IsPrefabRoot && entities[3].Name.PrefabAssetPath == entities[2].Name.PrefabAssetPath);
    CHECK(E::m_SelectedEntities == vector<EntityID>{2});
    CHECK(undo.size() == 2 && E::m_AssetBrowserRescan && otherUpdates == 0);
    for (const auto& snapshot : undo) CHECK(snapshot.Name.PrefabAssetPath.empty());
#endif

    ImGui::type = "ASSET_PATH";
    const char existingPrefab[] = "asset/example.prefab";
    ImGui::payload = {existingPrefab, sizeof(existingPrefab)};
    E::AcceptAssetMoveDrop("asset/nested");
    CHECK(moved == vector<filesystem::path>{existingPrefab});
    printf("Prefab folder drop: %u failures\n", failures);
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
"""


if __name__ == "__main__":
    if modern:
        assert "acceptFolderDrop(node.Path)" in assets and "acceptFolderDrop(path)" in assets
        assert "acceptFolderDrop(m_CurrentAssetDirectory)" in assets and "AssetListBackgroundDrop" in assets
        assert "const bool reveal = !revealedPrefab.empty() && entry.path() == revealedPrefab;" in assets
    with TemporaryDirectory() as tmp:
        folder = Path(tmp).resolve()
        (folder / "test.cpp").write_text(source, encoding="utf-8")
        libs = [str(jsoncpp / "src/lib_json" / f"json_{part}.cpp") for part in ("reader", "value", "writer")]
        subprocess.run(["cl", "/nologo", "/std:c++20", "/EHsc", "/utf-8", "/O2", "/DNOMINMAX",
                        f"/I{root / 'source'}", f"/I{jsoncpp / 'include'}", "test.cpp", *libs], cwd=folder, check=True)
        subprocess.run([str(folder / "test.exe")], cwd=folder, check=True, timeout=20)
