"""MSVC x64: python tools/scene_temporal_cut_test.py

Exercise the real editor teardown, temporal decision and DLSS reset decision with
an unchanged editor camera. Mock ECS destruction and the GPU/NGX calls only.
"""
from pathlib import Path
from tempfile import TemporaryDirectory
import subprocess

root = Path(__file__).resolve().parents[1] / "source"
scene = (root / "editor/editorscene.cpp").read_text(encoding="utf-8-sig")
camera = (root / "scene/camera.cpp").read_text(encoding="utf-8-sig")
dlss = (root / "rendering/dlssupscaler.cpp").read_text(encoding="utf-8-sig")


def function(source, signature, indent=""):
    start = source.index(signature)
    end = source.index("\n" + indent + "}", start) + len(indent) + 2
    return source[start:end] + "\n"


# Keep the engine's command ordering: PrepareFrame, ImGui scene switch,
# temporal capture, NGX reset decision, then successful NGX state commit.
assign_reset = dlss.split("evaluation.InRenderSubrectDimensions = {g_RenderWidth, g_RenderHeight};", 1)[1]
assign_reset = assign_reset.split("const auto result = NGX_D3D12_EVALUATE_DLSS_EXT", 1)[0]
commit = dlss.split("NGX_D3D12_EVALUATE_DLSS_EXT", 1)[1].split("commands->SetDescriptorHeaps(1, heaps);", 1)[1]
commit = commit.split("g_Active = true;", 1)[0]
source = r"""
#include "temporalhistorycontext.h"
#include <algorithm>
#include <cstdio>
#include <vector>
using namespace std;
using namespace TemporalHistory;
using UINT = unsigned;
using EntityID = unsigned;
constexpr auto g_kINVALID_ENTITY = UINT32_MAX;
struct Camera { static void NotifyCut(); };
""" + function(camera, "void Camera::NotifyCut()") + r"""
namespace GraphicsDevice {
    bool idle = true;
    bool WaitForGpuIdle() { return idle; }
    UINT GetWidth() { return 1920; } UINT GetHeight() { return 1080; }
    UINT GetSceneWidth() { return 960; } UINT GetSceneHeight() { return 540; }
}
namespace EditorVisibility { void Clear() {} }
namespace ProceduralScene { void ShutdownTerrainChunks() {} }
namespace ProjectManager { bool IsPlaying() { return false; } void Stop() {} }
namespace TimeLineSystem { void Clear() {} }
namespace Registry {
    vector<EntityID> removed;
    void DestroySceneEntities(vector<EntityID> ids) { removed.insert(removed.end(), ids.begin(), ids.end()); }
}
struct { bool Active; } g_TrackingHash;
vector<int> g_RecordCache, m_LastPickCandidates, m_SelectedEntities, m_UndoStack, m_RedoStack, m_PendingUndo;
EntityID m_SelectedEntity, m_EntitySelectionAnchor;
bool m_HasPendingUndo, primitiveCreation;
struct ImGuiManager {
    static void PollPendingSceneSave(bool) {}
    static void AddLog(const char*, ...) {}
    static void CancelRename() {}
    static vector<EntityID> CollectSceneEntities() { return {7, 8}; }
    static bool DestroySceneEntities();
};
""" + function(scene, "bool ImGuiManager::DestroySceneEntities()") + r"""
struct { float x, y; } g_Jitter;
bool g_Active = false, g_ResetHistory = true, g_Prepared = false;
UINT g_JitterFrame = 0;
EntityID g_Camera = g_kINVALID_ENTITY;
uint64_t g_CameraCutGeneration = 0;
struct DlssUpscaler {
    static bool IsRequested() { return true; }
    static void PrepareFrame(EntityID);
};
""" + function(dlss, "float Halton(", "    ") + function(dlss, "void DlssUpscaler::PrepareFrame(") + r"""
bool EvaluateDlss() {
    struct { bool InReset; } evaluation{};
""" + assign_reset + commit + r"""
    return evaluation.InReset;
}
int main() {
    State previous;
    int failures = 0, resets = 0;
    for (int i = 0; i < 120; ++i) {
        DlssUpscaler::PrepareFrame(3);
        const auto jitter = g_Jitter;
        Context::BeginFrame(1920, 1080);
        const bool switchScene = i == 10 || i == 20 || i == 21 || i == 80;
        GraphicsDevice::idle = i != 40;
        if (switchScene || i == 40) {
            Registry::removed.clear();
            if (ImGuiManager::DestroySceneEntities() != GraphicsDevice::idle) ++failures;
            const auto expected = GraphicsDevice::idle ? vector<EntityID>{7, 8} : vector<EntityID>{};
            if (Registry::removed != expected) ++failures;
        }
        if (i == 20 || i == 21 || i == 60) Context::NotifySceneChanged(); // restored object or normal edit
        if (i == 90) Camera::NotifyCut(); // late bookmark jump
        const auto current = Context::Capture(3, 960, 540, 0);
        const auto decision = Evaluate(previous, current, i != 0);
        const bool reset = EvaluateDlss();
        const bool needReset = i == 0 || switchScene || i == 90;
        if (reset != needReset || !decision.CanReuse != (needReset || i == 60) ||
            (i > 0 && bool(decision.Reasons & CameraChanged) != needReset) ||
            jitter.x != g_Jitter.x || jitter.y != g_Jitter.y) {
            printf("frame=%d reset=%d expected=%d reasons=%u\n", i, reset, needReset, decision.Reasons);
            ++failures;
        }
        resets += reset;
        previous = current;
    }
    printf("120 frames: %d DLSS resets, %d failures\n", resets, failures);
    return failures ? 1 : 0;
}
"""

if __name__ == "__main__":
    with TemporaryDirectory() as tmp:
        folder = Path(tmp)
        (folder / "test.cpp").write_text(source, encoding="utf-8")
        subprocess.run(["cl", "/nologo", "/std:c++20", "/utf-8", "/EHsc", "/O2",
                        "/I" + str(root / "rendering"), "test.cpp"], cwd=folder, check=True)
        subprocess.run([str(folder / "test.exe")], cwd=folder, check=True, timeout=10)
