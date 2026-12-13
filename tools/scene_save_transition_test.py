"""Run in an x64 MSVC developer prompt: python tools/scene_save_transition_test.py.

Exercise the real editor command dispatch, async write/replacement and save polling
in a temporary directory. Only the downstream DX12/ECS scene mutations are stubbed.
"""
from pathlib import Path
from tempfile import TemporaryDirectory
import subprocess

editor = Path(__file__).resolve().parents[1] / "source/editor"
scene = (editor / "editorscene.cpp").read_text(encoding="utf-8-sig")
header = (editor / "imguimanager.h").read_text(encoding="utf-8-sig")


def block(source, signature, indent=""):
    start = source.index(signature)
    closing = "\n" + indent + "}"
    return source[start:source.index(closing, start) + len(closing)] + "\n"


source = r"""
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <future>
#include <mutex>
#include <string>
using namespace std;
namespace ProjectManager { bool IsPlaying() { return false; } void Stop() {} }
namespace NiagaraWindow { bool CanQuit() { return true; } }
namespace UnaBlueprintWindow { bool CanQuit() { return true; } }
int opened, created, quit, failures, earlyDispatch;
string loaded;
void RecordQuit(int) { ++quit; }
#define PostQuitMessage RecordQuit
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%i\n", #c, __LINE__); ++failures; } } while(false)
""" + block(scene, "struct SaveResult", "    ") + r""";
future<SaveResult> g_PendingSave;
mutex g_SaveFileMutex;
bool g_SavedHashPending;
uint64_t g_SavedHashRevision;
""" + block(scene, "SaveResult WriteSceneFile(", "    ") + r"""
struct ImGuiManager {
""" + header[header.index("enum class SceneAction"):header.index("static bool SceneTrackingAllowed();")] + r"""
    inline static bool m_ShowNiagaraWindow = false;
    static void AddLog(const char*, ...) {}
    static void PollPendingSceneSave(bool wait);
    static void RequestSceneAction(SceneAction, const filesystem::path& path = {});
    static void RequestQuit();
    static void ProcessSceneAction();
    static bool LoadScene(const filesystem::path& path) {
        ++opened;
        earlyDispatch += g_PendingSave.valid();
        ifstream(path) >> loaded;
        PollPendingSceneSave(true); // Legacy teardown waited here, after the file had already been read.
        return true;
    }
    static void CreateNewScene() {
        ++created;
        earlyDispatch += g_PendingSave.valid();
        PollPendingSceneSave(true);
    }
""" + block(header, "static bool IsSceneDirty()", "    ") + r"""
};
""" + "".join(block(scene, "void ImGuiManager::" + name + "(") for name in (
    "PollPendingSceneSave", "RequestSceneAction", "RequestQuit", "ProcessSceneAction")) + r"""
using E = ImGuiManager;
using Action = E::SceneAction;
void Reset() {
    CHECK(!g_PendingSave.valid());
    E::m_SceneTracking = true;
    E::m_ExecuteSceneAction = E::m_RequestSaveChangesPopup = false;
    E::m_PendingSceneAction = Action::None;
    E::m_SceneSavedHash = E::m_SceneCurrentHash = 123;
    E::m_EditRevision = g_SavedHashRevision = 5;
    E::m_SceneSettleUntil = 3;
    g_SavedHashPending = true;
    opened = created = quit = earlyDispatch = 0;
    loaded.clear();
}
int main() {
    Reset();
    ofstream("saved.scene") << "old";
    promise<void> permit;
    g_PendingSave = async(launch::async, [&] {
        // A deadline keeps a regression that blocks in the UI from hanging the test.
        permit.get_future().wait_for(chrono::milliseconds(250));
        return WriteSceneFile("new", "saved.scene", "saved.scene");
    });
    E::RequestSceneAction(Action::Open, "saved.scene");
    const auto start = chrono::steady_clock::now();
    for (int i = 0; i < 120; ++i) {
        E::ProcessSceneAction();
        E::PollPendingSceneSave(false);
    }
    const auto elapsed = chrono::duration<double, milli>(chrono::steady_clock::now() - start).count();
    printf("120 editor polls during held save: %.3f ms\n", elapsed);
    CHECK(!opened && E::m_ExecuteSceneAction && g_PendingSave.valid());
    permit.set_value();
    if (g_PendingSave.valid()) g_PendingSave.wait();
    E::ProcessSceneAction();
    E::ProcessSceneAction();
    CHECK(loaded == "new" && opened == 1 && !earlyDispatch);
    filesystem::create_directory("blocked.scene.tmp");
    for (auto action : {Action::Open, Action::New, Action::Quit}) {
        for (bool finishAtFrameEnd : {false, true}) {
            for (int mode = 0; mode < 4; ++mode) {
                Reset();
                promise<SaveResult> save;
                g_PendingSave = save.get_future();
                if (action == Action::Quit) E::RequestQuit();
                else E::RequestSceneAction(action, "saved.scene");
                CHECK(!quit);
                if (mode == 1) ++E::m_EditRevision;
                if (mode == 2) save.set_value(WriteSceneFile("bad", "blocked.scene", "blocked.scene"));
                else if (mode == 3) save.set_exception(make_exception_ptr(runtime_error("I/O")));
                else save.set_value({true, "saved.scene"});
                try {
                    if (finishAtFrameEnd) E::PollPendingSceneSave(false);
                    E::ProcessSceneAction();
                } catch (...) { CHECK(false); }
                if (g_PendingSave.valid()) {
                    try { E::PollPendingSceneSave(true); } catch (...) { CHECK(false); }
                }
                if (mode == 0) {
                    CHECK(opened == (action == Action::Open));
                    CHECK(created == (action == Action::New));
                    CHECK(quit == (action == Action::Quit));
                    CHECK(!earlyDispatch);
                } else {
                    CHECK(!opened && !created && !quit);
                    CHECK(E::IsSceneDirty() && !E::m_ExecuteSceneAction);
                    CHECK(!g_SavedHashPending && E::m_SceneSettleUntil == 0);
                }
            }
        }
    }
    Reset();
    E::RequestSceneAction(Action::New);
    E::ProcessSceneAction();
    CHECK(created == 1);
    Reset();
    E::RequestQuit();
    CHECK(quit == 1);
    Reset();
    ++E::m_SceneCurrentHash;
    E::RequestSceneAction(Action::Open, "saved.scene");
    E::ProcessSceneAction();
    CHECK(E::m_RequestSaveChangesPopup && !opened);
    printf("Scene save transition: %i failures\n", failures);
    return failures ? 1 : 0;
}
"""


if __name__ == "__main__":
    with TemporaryDirectory() as tmp:
        folder = Path(tmp)
        (folder / "test.cpp").write_text(source, encoding="utf-8")
        subprocess.run(["cl", "/nologo", "/std:c++20", "/utf-8", "/EHsc", "/O2",
                        "test.cpp", "/link", "user32.lib"], cwd=folder, check=True)
        subprocess.run([str(folder / "test.exe")], cwd=folder, check=True, timeout=12)

