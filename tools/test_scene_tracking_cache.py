"""Run incremental editor tracking against fresh maps (x64 MSVC prompt or C++20).

Uses the archive fixture and JsonCpp from test_scene_archive_reads, with synthetic
ECS data, clock and editor services. No scene files or GPU resources are touched.
"""
import os
from pathlib import Path
import shutil
import subprocess
from tempfile import TemporaryDirectory

from test_scene_archive_reads import jsoncpp, root, section, source as archive_test


scene = (root / "source/editor/editorscene.cpp").read_text(encoding="utf-8-sig")
source = archive_test.partition("int main()")[0] + r"""
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <new>
using namespace std;
static size_t allocations, rejectAllocation;
void* operator new(size_t bytes) {
    if (++allocations == rejectAllocation) throw bad_alloc();
    if (void* p = malloc(bytes ? bytes : 1)) return p;
    throw bad_alloc();
}
void operator delete(void* p) noexcept { free(p); }
void operator delete(void* p, size_t) noexcept { free(p); }

vector<EntityID> ids;
TransformComponent transforms[16384];
bool alive[16384];
size_t maxBodyMapBuckets;
namespace Registry { bool IsAlive(EntityID id) { return alive[id]; } }
namespace ImGui {
    double now;
    double GetTime() { return now; }
    bool IsAnyItemActive() { return false; }
}
namespace ProjectManager { bool IsPlaying() { return false; } }
namespace EditorQol { void OnSceneChanged() {} }
unsigned GetEnvironmentVariableA(const char*, char*, unsigned) { return 0; }
void WriteGraphicsLog(const char*, ...) {}
void VisitLiveEntity(Archive& archive, EntityID id) {
    if (archive.Writing()) maxBodyMapBuckets = max(maxBodyMapBuckets, archive.EntityMap->bucket_count());
    bool present = true;
    Component(archive, "transform", present, transforms[id]);
}
struct ImGuiManager {
    inline static bool m_SceneTracking;
    inline static double m_SceneNextHashTime, m_SceneSettleUntil;
    inline static uint64_t m_SceneCurrentHash, m_SceneSavedHash, m_EditRevision, m_SceneSettleRevision;
    static bool SceneTrackingAllowed() { return true; }
    static vector<EntityID> CollectSceneEntities() { return ids; }
    static void PollPendingSceneSave(bool) {}
    static uint64_t ComputeSceneHash();
    static void BeginSceneBaseline(double);
    static void UpdateSceneTracking();
};
""" + section(scene, "uint64_t ImGuiManager::ComputeSceneHash()", "\nnamespace") + \
    section(scene, "    void StreamEntityBody(", "    struct DeterministicSaveStats") + \
    section(scene, "    struct IncrementalSceneHash", "    bool ParseEntityBody(") + \
    section(scene, "    bool g_SavedHashPending =", "    SaveResult WriteSceneFile(") + \
    section(scene, "void ImGuiManager::BeginSceneBaseline(", "    static bool titleInitialized") + r"""
}
using Editor = ImGuiManager;

size_t sweep() {
    ImGui::now += 1;
    allocations = 0;
    do { Editor::UpdateSceneTracking(); } while (g_TrackingHash.Active);
    return allocations;
}

void verify(bool baseline = false) {
    // Full synchronous hashing always constructs fresh ordinal IDs.
    assert(Editor::m_SceneCurrentHash == Editor::ComputeSceneHash());
    unordered_map<EntityID, EntityID> identity;
    for (EntityID id : ids) identity.emplace(id, id);
    for (EntityID id : ids) {
        const auto stable = HashEntityStable(id, identity);
        assert(g_EntityHashes.at(id) == stable);
        if (baseline) {
            string body;
            StreamEntityBody(id, identity, body);
            assert(g_BaselineHashes.at(id) == stable && g_BaselineBodies.at(id) == body);
        }
    }
    if (baseline) assert(g_BaselineValid && g_BaselineHashes.size() == ids.size());
}

size_t newScene() {
    g_TrackingHash.Active = false; // Teardown cancels an in-flight sweep.
    Editor::BeginSceneBaseline(0);
    maxBodyMapBuckets = 0;
    sweep();
    // The independent map built by verify() may choose more buckets than a reserved one.
    const auto captureBuckets = maxBodyMapBuckets;
    verify(true);
    return captureBuckets;
}

int main() {
    newScene();
    for (EntityID i = 0; i < 3000; ++i) {
        const EntityID id = i * 4;
        ids.push_back(id);
        alive[id] = true;
        transforms[id].Position.x = float(i);
        transforms[id].Parent = i ? id - 4 : g_kINVALID_ENTITY;
    }
    newScene();
    const auto saved = Editor::m_SceneSavedHash;
    const size_t unchanged = sweep();
    verify();
    assert(Editor::m_SceneCurrentHash == saved);

    // Fail while rebuilding, then switch back to the original list. A partially
    // filled map must not be considered a cache hit just because the IDs match.
    swap(ids[1], ids[2998]);
    ImGui::now += 1;
    allocations = 0;
    rejectAllocation = 7;
    bool interrupted = false;
    try { Editor::UpdateSceneTracking(); }
    catch (const bad_alloc&) { interrupted = true; }
    rejectAllocation = 0;
    assert(interrupted);
    swap(ids[1], ids[2998]);
    sweep();
    if (Editor::m_SceneCurrentHash != saved) {
        fprintf(stderr, "Incomplete ID map reused after an interrupted rebuild\n");
        return 1;
    }
    verify();

    // Same count, different ordinal assignments. Runtime IDs in per-entity hashes must not shift.
    const auto stable = g_EntityHashes;
    swap(ids[1], ids[2998]);
    sweep();
    verify();
    assert(Editor::m_SceneCurrentHash != saved && stable == g_EntityHashes);

    // Same count, different membership. A now-missing parent must map to invalid.
    alive[4] = false;
    alive[16383] = true;
    ids[2998] = 16383;
    transforms[16383].Parent = 0;
    sweep();
    verify();
    assert(stable.at(8) != g_EntityHashes.at(8));
    alive[4] = true;
    ids[2998] = 4;
    transforms[4].Position.x += 1;
    sweep();
    verify();
    assert(stable.at(4) != g_EntityHashes.at(4) && stable.at(8) == g_EntityHashes.at(8));

    // Reuse the very same IDs for a different scene, including a cancelled multi-frame sweep.
    ImGui::now += 1;
    Editor::UpdateSceneTracking();
    assert(g_TrackingHash.Active);
    transforms[0].Parent = 8;
    newScene();
    ids.clear();
    newScene();
    ids = {0};
    const auto tinyBuckets = newScene();
    // Do not retain the large scene's identity buckets for a tiny restore baseline.
    assert(tinyBuckets == MakeIdentityMap(ids).bucket_count());
    printf("Unchanged 3000-entity sweep: %zu allocation(s)\n", unchanged);
#if !defined(_ITERATOR_DEBUG_LEVEL) || _ITERATOR_DEBUG_LEVEL == 0
    // Only the snapshot vector copy is needed. Neither ID map should allocate nodes.
    if (unchanged > 1) return 1;
#endif
}
"""


def test_scene_tracking_cache():
    compiler = os.environ.get("CXX") or ("cl" if shutil.which("cl") else "c++")
    msvc = Path(compiler).stem.lower() == "cl"
    flags = ["/nologo", "/std:c++20", "/EHsc", "/utf-8", "/O2"] if msvc else ["-std=c++20", "-O2", "-o", "test.exe"]
    include = "/I" if msvc else "-I"
    files = ["test.cpp"]
    if (jsoncpp / "src/lib_json/json_value.cpp").exists():
        flags.append(include + str(jsoncpp / "include"))
        files.extend(str(jsoncpp / f"src/lib_json/json_{part}.cpp") for part in ("reader", "value", "writer"))
    else:
        files.append("jsoncpp.lib" if msvc else "-ljsoncpp")
    with TemporaryDirectory() as tmp:
        path = Path(tmp)
        (path / "test.cpp").write_text(source, encoding="utf-8")
        subprocess.run([compiler, *flags, include + str(root / "source/assets"), *files], cwd=path, check=True, timeout=120)
        subprocess.run([path / "test.exe"], cwd=path, check=True, timeout=15)


if __name__ == "__main__":
    test_scene_tracking_cache()
