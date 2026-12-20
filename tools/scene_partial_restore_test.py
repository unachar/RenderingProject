"""C++20 and bundled JsonCpp: python tools/scene_partial_restore_test.py.

Run the actual load/save entry points, baseline, and startup fallback logic
with jsoncpp and files in a temporary directory. Fault-inject entity restores,
allocation and GPU waits; real scenes, GPU resources and settings are untouched.
"""
import os
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory

root = Path(__file__).resolve().parents[1]
scene = (root / "source/editor/editorscene.cpp").read_text(encoding="utf-8-sig")
header = (root / "source/editor/imguimanager.h").read_text(encoding="utf-8-sig")
settings = (root / "source/editor/editorsettings.cpp").read_text(encoding="utf-8-sig")
ui = (root / "source/editor/imguimanager.cpp").read_text(encoding="utf-8-sig")
restore_start = settings.index("    // cfg の scene= から前回開いていたシーンを復元する")
restore_tail = settings[restore_start:settings.index("\n}", restore_start)]
startup_start = ui.index("    if (!m_ProjectSettingsLoaded)")
startup_step = ui[startup_start:ui.index("    // シーンの切り替え", startup_start)]
jsoncpp = root / "External/RTXNS/external/donut/thirdparty/jsoncpp"


def function(source, signature, indent=""):
    start = source.rfind("\n", 0, source.index(signature)) + 1
    end = source.index("\n" + indent + "}", start) + len(indent) + 2
    return source[start:end] + "\n"


TEST = f'#include "{(root / "source/scene/scenejsoninput.h").as_posix()}"\n' + r"""
#include <json/json.h>
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>
using namespace std;
using EntityID = unsigned;
constexpr EntityID g_kINVALID_ENTITY = UINT32_MAX;
constexpr unsigned g_kMAX_ENTITIES = 32;
constexpr float XM_PIDIV4 = 0.7854f;
unsigned failures, allocation, failAllocation, failFence, restores, defaults, projectWrites, sceneChanges;
filesystem::path lastSaved, configuredPath;
vector<EntityID> discarded;
vector<EntityID> live;
bool prefetch, played, trackingAllowed = true, benchmarkEnvironment;
unsigned newScenes, prefetchCalls;
string lastLog;
unsigned GetEnvironmentVariableA(const char*, char* value, unsigned) {
    if (!benchmarkEnvironment) return 0;
    value[0] = '1';
    value[1] = '\0';
    return 1;
}
#define CHECK(a) do { if (!(a)) { fprintf(stderr, "FAIL %d: %s\n", __LINE__, #a); ++failures; } } while(false)
struct Entity { EntityID Id; EntityID GetID() const { return Id; } };
namespace World {
    Entity CreateEntity() {
        if (++allocation == failAllocation) return {g_kINVALID_ENTITY};
        live.push_back(allocation);
        return {allocation};
    }
    void DestroyEntity(Entity entity) {
        if (entity.Id == g_kINVALID_ENTITY) return;
        discarded.push_back(entity.Id);
        erase(live, entity.Id);
    }
}
namespace GraphicsDevice {
    unsigned waits;
    bool WaitForGpuIdle() { return ++waits != failFence; }
    auto GetIdleSignalCount() { return static_cast<unsigned long long>(waits); }
}
namespace ModelManager {
    vector<pair<string, bool>> prefetched;
    void PrefetchStaticModels(const vector<pair<string, bool>>& models) {
        CHECK(!prefetch);
        prefetched = models;
        prefetch = true;
        ++prefetchCalls;
    }
    void EndStaticModelPrefetch() { CHECK(prefetch); prefetch = false; }
}
namespace MaterialManager {
    unsigned notifications;
    void NotifyAssignmentsChanged() { ++notifications; }
}
namespace ProjectManager { bool IsPlaying() { return played; } }
namespace ImGui { double GetTime() { return 1.; } }
namespace EditorQol { void OnSceneChanged() { ++sceneChanges; } }
namespace Sun { void CreateDefault() { ++defaults; } }
namespace Camera {
    void CreateGameCamera(const char*, initializer_list<float>, initializer_list<float>, float, bool) { ++defaults; }
}
namespace SceneFile { constexpr int kVersion = 1; }
bool IsStartupTimingEnabled() { return false; }
void WriteGraphicsLog(const char*, ...) {}
string ToUtf8(const filesystem::path& path) { return path.generic_string(); }
filesystem::path RelativeToWorkingDirectory(const filesystem::path& p) { return p; }
struct PhysicsSystem { void ResetSimulation() {} };
struct SystemManager { template<typename T> static T* GetSystem() { return nullptr; } };
struct TrackingState { bool Active; } g_TrackingHash;
bool g_BaselineValid, g_BaselineStale, g_SavedHashPending;
vector<int> g_EntityHashes, g_BaselineHashes, g_BaselineBodies;

struct ImGuiManager {
""" + header[header.index("enum class SceneAction"):header.index("    static void RebuildLoadedEntity(")] + r"""
    static void StartupStep();
    static bool LoadProjectSettings();
    inline static bool m_ProjectSettingsLoaded;
    static void SaveCurrentScene(bool);
    static void BeginSceneBaseline(double);
    static void AddLog(const char* format, ...) { lastLog = format; }
    static void SaveProjectSettings() { ++projectWrites; configuredPath = m_ScenePath; }
""" + function(header, "    static bool IsSceneDirty()", "    ") + r"""
};
bool ImGuiManager::SceneTrackingAllowed() { return trackingAllowed; }
bool ImGuiManager::LoadProjectSettings() {
""" + restore_tail + r"""
}
void ImGuiManager::StartupStep() {
""" + startup_step + r"""
}
void ImGuiManager::CreateNewScene() {
    ++newScenes;
    if (DestroySceneEntities()) live = {9};
}
unsigned long long sceneHash;
uint64_t ImGuiManager::ComputeSceneHash() { return sceneHash; }
vector<EntityID> ImGuiManager::CollectSceneEntities() { return live; }
bool ImGuiManager::DestroySceneEntities() {
    if (!GraphicsDevice::WaitForGpuIdle()) return false;
    live.clear();
    g_TrackingHash.Active = false;
    return true;
}
void ImGuiManager::RestoreLoadedEntityAfterGpuIdle(EntityID entity, Json::Value& record,
                                                   const unordered_map<EntityID, EntityID>& mapping) {
    CHECK(find(live.begin(), live.end(), entity) != live.end());
    CHECK(mapping.size() == 3);
    // Same conversion used by SceneFile for the mesh primitive enum. 2^32 does not fit a Json::Int.
    (void)record["mesh"].get("primitive", 0).asInt();
    ++restores;
}
bool ImGuiManager::SaveScene(const filesystem::path& path) {
    lastSaved = path;
    ofstream(path, ios::binary) << "replacement save";
    return true;
}
""" + "".join(function(scene, name) for name in (
    "bool ImGuiManager::LoadScene(",
    "ImGuiManager::LoadSceneWithOutcome(",
    "void ImGuiManager::BeginSceneBaseline(",
    "void ImGuiManager::SaveCurrentScene(",
)) + r"""
using E = ImGuiManager;
using LoadResult = E::SceneLoadResult;
constexpr auto sourcePath = "input.scene";
const string good = R"({"format":"DX12Scene","version":1,"entities":[{"id":0},{"id":1},{"id":2}]})";
const string corrupt = R"({"format":"DX12Scene","version":1,"entities":[{"id":0},{"id":1,"mesh":{"primitive":4294967296}},{"id":2}]})";

void Reset(const string& contents) {
    ofstream(sourcePath, ios::binary) << contents;
    lastSaved.clear();
    E::m_ScenePath = configuredPath = "previous.scene";
    E::m_SceneCurrentHash = E::m_SceneSavedHash = 0; // Also cover a load before tracking starts.
    E::m_SceneTracking = false;
    E::m_SceneSettleUntil = E::m_SceneNextHashTime = 10.;
    E::m_RequestSaveAsPopup = false;
    sceneHash = 31;
    g_SavedHashPending = g_BaselineValid = g_BaselineStale = g_TrackingHash.Active = true;
    g_EntityHashes = g_BaselineHashes = g_BaselineBodies = {1};
    live = {9};
    discarded.clear();
    failFence = failAllocation = allocation = restores = defaults = projectWrites = sceneChanges = 0;
    GraphicsDevice::waits = MaterialManager::notifications = 0;
    ModelManager::prefetched.clear();
    prefetch = played = benchmarkEnvironment = false;
    trackingAllowed = true;
    E::m_ProjectSettingsLoaded = false;
    E::m_StartupScenePath.clear();
    newScenes = prefetchCalls = 0;
    lastLog.clear();
}
string OnDisk() {
    ifstream f(sourcePath, ios::binary);
    return {istreambuf_iterator<char>(f), istreambuf_iterator<char>()};
}
void CheckPartial(const string& contents) {
    CHECK(E::m_ScenePath.empty() && E::IsSceneDirty());
    CHECK(!prefetch && !g_SavedHashPending && !g_BaselineValid && g_BaselineBodies.empty());
    CHECK(E::m_SceneSettleUntil == 0. && E::m_SceneNextHashTime == 0. && sceneChanges == 1);
    CHECK(projectWrites == 0 && configuredPath == "previous.scene");
    E::SaveCurrentScene(false); // Ctrl+S must open Save As, not write to the source or previous path.
    CHECK(E::m_RequestSaveAsPopup && lastSaved.empty() && OnDisk() == contents);
}
void CheckPreflight() {
    const auto reject = [](const string& contents) {
        Reset(contents);
        try {
            CHECK(E::LoadSceneWithOutcome(sourcePath) == LoadResult::Rejected);
        } catch (const Json::Exception& error) {
            fprintf(stderr, "Scene preflight threw: %s\n", error.what());
            ++failures;
        }
        CHECK(!lastLog.empty() && !prefetch && prefetchCalls == 0 && GraphicsDevice::waits == 0);
        CHECK(allocation == 0 && restores == 0 && defaults == 0 && live == vector<EntityID>{9});
        CHECK(g_TrackingHash.Active && g_BaselineValid && g_SavedHashPending && sceneChanges == 0);
        CHECK(E::m_ScenePath == "previous.scene" && projectWrites == 0 && OnDisk() == contents);
    };
    reject(R"({"format":"DX12Scene","entities":[],"other":)" + string(1100, '[') + "1" + string(1100, ']') + "}");
    for (const string format : {"[]", "{}", R"("DX12Scene\u0000")"}) {
        reject(R"({"entities":[],"format":)" + format + "}");
    }
    const string header = R"({"format":"DX12Scene","entities":[],"version":)";
    for (const string version : {"[]", "{}", R"("1")", "-2147483649", "2147483648", "1e12"}) {
        reject(header + version + "}");
    }
    for (const string version : {"null", "false", "true", "-2147483648", "2147483647", "1.75", "2.5"}) {
        Reset(header + version + "}");
        CHECK(E::LoadSceneWithOutcome(sourcePath) == LoadResult::Complete && projectWrites == 1);
    }
    const string models = R"({"format":"DX12Scene","entities":[{"staticModel":{"path":"A.glb"}},)"
                          R"({"staticModel":{"path":3,"convert":[]}},{"staticModel":{"path":"B.glb","convert":)";
    for (const string flag : {"[]", "{}", R"("false")"}) {
        reject(models + flag + "}}]}");
    }
    // Opening a corrected file at the same path needs no editor reset.
    ofstream(sourcePath, ios::binary) << good;
    CHECK(E::LoadScene(sourcePath) && restores == 3 && projectWrites == 1 && OnDisk() == good);

    for (const string flag : {"null", "false", "0", "-0.0", "true", "-1", "0.5", "4294967296"}) {
        Reset(models + flag + "}}]}");
        // Check prefetch's asBool conversions, not component deserialization (which can differ).
        failFence = 1;
        CHECK(E::LoadSceneWithOutcome(sourcePath) == LoadResult::Rejected && GraphicsDevice::waits == 1);
        CHECK(prefetchCalls == 1 && !prefetch && restores == 0 && live == vector<EntityID>{9});
        const bool enabled = flag == "true" || flag == "-1" || flag == "0.5" || flag == "4294967296";
        CHECK(ModelManager::prefetched == (vector<pair<string, bool>>{{"A.glb", true}, {"B.glb", enabled}}));
    }
}
void CheckCreateDefaults() {
    const string prefix = R"({"format":"DX12Scene","entities":[],"createDefaults":)";
    for (const string invalid : {R"("true")", "[]", "{}"}) {
        const string contents = prefix + invalid + "}";
        Reset(contents);
        try {
            CHECK(E::LoadSceneWithOutcome(sourcePath) == LoadResult::Rejected);
        } catch (const Json::Exception& error) {
            fprintf(stderr, "createDefaults escaped loader: %s\n", error.what());
            ++failures;
        }
        CHECK(lastLog.find("createDefaults") != string::npos);
        CHECK(GraphicsDevice::waits == 0 && prefetchCalls == 0 && allocation == 0 && defaults == 0);
        CHECK(E::m_ScenePath == "previous.scene" && live == vector<EntityID>{9});
        CHECK(g_TrackingHash.Active && g_BaselineValid && g_SavedHashPending && sceneChanges == 0);
        CHECK(configuredPath == "previous.scene" && projectWrites == 0 && OnDisk() == contents);

        // A nonempty scene never consults this flag.
        Reset(good.substr(0, good.size() - 1) + R"(,"createDefaults":)" + invalid + "}");
        CHECK(E::LoadSceneWithOutcome(sourcePath) == LoadResult::Complete && restores == 3 && defaults == 0);
    }
    for (const string flag : {"false", "null", "0", "-0.0", "true", "-1", "0.5", "4294967296"}) {
        Reset(prefix + flag + "}");
        const bool enabled = flag == "true" || flag == "-1" || flag == "0.5" || flag == "4294967296";
        CHECK(E::LoadSceneWithOutcome(sourcePath) == LoadResult::Complete && defaults == (enabled ? 2u : 0u));
        CHECK(E::m_ScenePath == sourcePath && projectWrites == 1 && GraphicsDevice::waits == 1);
    }
    Reset(R"({"format":"DX12Scene","entities":[]})");
    CHECK(E::LoadSceneWithOutcome(sourcePath) == LoadResult::Complete && defaults == 0);
}
void CheckStartup() {
    Reset(corrupt);
    E::m_ScenePath.clear();
    E::m_StartupScenePath = sourcePath;
    E::StartupStep();
    E::StartupStep(); // initialized once, must not reset the recovery on the next update
    CHECK(newScenes == 0 && E::m_StartupScenePath.empty() && live == (vector<EntityID>{1, 3}));
    CheckPartial(corrupt);

    Reset(corrupt);
    E::m_ScenePath.clear();
    E::m_StartupScenePath = sourcePath;
    failFence = 2;
    E::StartupStep();
    CHECK(newScenes == 0 && live == (vector<EntityID>{1, 2}));
    CheckPartial(corrupt);

    Reset(corrupt);
    E::m_ScenePath.clear();
    E::m_StartupScenePath = sourcePath;
    trackingAllowed = false;
    benchmarkEnvironment = true;
    E::StartupStep();
    CHECK(newScenes == 0 && !E::IsSceneDirty() && E::m_ScenePath.empty() && live == (vector<EntityID>{1, 3}));

    Reset(good);
    E::m_ScenePath.clear();
    E::m_StartupScenePath = sourcePath;
    E::StartupStep();
    CHECK(newScenes == 0 && E::m_ScenePath == sourcePath && live == (vector<EntityID>{1, 2, 3}));

    for (unsigned mode = 0; mode < 4; ++mode) {
        Reset(mode == 0 ? "invalid scene" : good);
        E::m_ScenePath.clear();
        if (mode == 0 || mode == 3) E::m_StartupScenePath = sourcePath;
        if (mode == 1) E::m_StartupScenePath = "missing.scene";
        if (mode == 3) failFence = 1;
        E::StartupStep();
        CHECK(newScenes == 1 && E::m_StartupScenePath.empty() && live == vector<EntityID>{9});
    }
}

int main() {
    CheckPreflight();
    CheckCreateDefaults();
    // The existing bool entry point is used by TSR capture; it must reject partial data.
    Reset(corrupt);
    CHECK(!E::LoadScene(sourcePath) && restores == 2);
    CheckPartial(corrupt);
    Reset(good);
    CHECK(E::LoadScene(sourcePath) && restores == 3);
    CheckStartup();
    Reset(good);
    CHECK(E::LoadSceneWithOutcome(sourcePath) == LoadResult::Complete && restores == 3 && E::m_ScenePath == sourcePath);
    CHECK(!prefetch && !E::IsSceneDirty() && E::m_SceneSavedHash == sceneHash);
    CHECK(projectWrites == 1 && configuredPath == sourcePath && GraphicsDevice::waits == 1);

    Reset(R"({"format":"DX12Scene","entities":[],"createDefaults":true})");
    CHECK(E::LoadSceneWithOutcome(sourcePath) == LoadResult::Complete && restores == 0 && defaults == 2);
    CHECK(E::m_ScenePath == sourcePath && projectWrites == 1);

    Reset(R"({"format":"DX12Scene","entities":[{"id":7},{"id":7}]})");
    CHECK(E::LoadSceneWithOutcome(sourcePath) == LoadResult::Rejected && GraphicsDevice::waits == 0 && !prefetch);
    CHECK(E::m_ScenePath == "previous.scene" && projectWrites == 0 && live == vector<EntityID>{9});

    Reset(good);
    failFence = 1;
    CHECK(E::LoadSceneWithOutcome(sourcePath) == LoadResult::Rejected && GraphicsDevice::waits == 1 && !prefetch);
    CHECK(E::m_ScenePath == "previous.scene" && projectWrites == 0 && live == vector<EntityID>{9});

    Reset(corrupt);
    CHECK(E::LoadSceneWithOutcome(sourcePath) == LoadResult::Partial && restores == 2 && GraphicsDevice::waits == 2);
    CHECK(discarded == vector<EntityID>{2} && live == (vector<EntityID>{1, 3}));
    CHECK(MaterialManager::notifications == 1);
    CheckPartial(corrupt);

    Reset(good);
    failAllocation = 2;
    CHECK(E::LoadSceneWithOutcome(sourcePath) == LoadResult::Partial && restores == 2 && GraphicsDevice::waits == 1);
    CHECK(discarded.empty() && live == (vector<EntityID>{1, 3}));
    CheckPartial(good);

    Reset(corrupt);
    failFence = 2;
    CHECK(E::LoadSceneWithOutcome(sourcePath) == LoadResult::Partial && restores == 1 && GraphicsDevice::waits == 2);
    // Failed object's GPU state cannot be freed; only untouched reservations may be released.
    CHECK(discarded == vector<EntityID>{3} && live == (vector<EntityID>{1, 2}));
    CHECK(MaterialManager::notifications == 0);
    CheckPartial(corrupt);
    printf("Partial scene restore: %u failures\n", failures);
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
"""


if __name__ == "__main__":
    with TemporaryDirectory() as tmp:
        folder = Path(tmp)
        (folder / "test.cpp").write_text(TEST, encoding="utf-8")
        files = [str(jsoncpp / "src/lib_json" / f"json_{part}.cpp") for part in ("reader", "value", "writer")]
        compiler = os.environ.get("CXX") or ("cl" if os.name == "nt" else "c++")
        if Path(compiler).stem.lower() == "cl":
            flags = ["/nologo", "/std:c++20", "/utf-8", "/EHsc", "/O2", f"/I{jsoncpp / 'include'}"]
        else:
            flags = ["-std=c++20", "-O2", f"-I{jsoncpp / 'include'}", "-o", "test.exe"]
        subprocess.run([compiler, *flags, "test.cpp", *files], cwd=folder, check=True)
        subprocess.run([str(folder / "test.exe")], cwd=folder, check=True, timeout=12)
