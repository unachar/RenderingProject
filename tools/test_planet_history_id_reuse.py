"""Exercise the production Undo/Redo and live-stop code with small ECS/D3D doubles.

Run from any working directory with: python3 tools/test_planet_history_id_reuse.py
This checks numeric-ID reuse and ordering without requiring Windows or a GPU.
It does not replace the editor's actual D3D12 integration validation.
"""

import os
import shlex
import subprocess
import tempfile
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]


def definition(source, signature):
    start = source.index(signature)
    opened = source.index("{", start)
    depth = 0
    for index in range(opened, len(source)):
        if source[index] == "{":
            depth += 1
        elif source[index] == "}":
            depth -= 1
            if depth == 0:
                return source[start:index + 1]
    raise ValueError(f"Unclosed definition: {signature}")


DOUBLES = r"""
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <optional>
#include <ranges>
#include <utility>
#include <vector>

using namespace std;
using EntityID = unsigned;
using UINT64 = uint64_t;
constexpr EntityID id = 5;
struct Entity {
    EntityID id;
};
struct MeshComponent {
    std::shared_ptr<int> VertexBuffer;
    std::shared_ptr<int> NaniteMesh;
};
struct Registry {
    struct EntityRef { EntityID Id = 0; unsigned Generation = 0; };
    inline static bool alive = false;
    inline static bool terrainMarker = false;
    inline static unsigned generation = 0;
    static bool IsCurrent(EntityRef ref) {
        return ref.Id == id && alive && ref.Generation == generation;
    }
    static EntityRef Allocate(bool isPreview) {
        assert(!alive);
        alive = true;
        terrainMarker = isPreview;
        return {id, ++generation};
    }
};
struct ComponentManager {
    inline static MeshComponent mesh;
    template<class T> static bool HasComponent(EntityID e) { return e == id && Registry::alive; }
    template<class T> static T& GetComponentUnchecked(EntityID) { return mesh; }
};
struct World {
    static void DestroyEntity(Entity e) {
        assert(e.id == id && Registry::alive);
        Registry::alive = false;
        Registry::terrainMarker = false;
        ComponentManager::mesh = {};
    }
};
struct GraphicsDevice {
    inline static bool idle = true;
    inline static UINT64 completed = 0;
    static bool WaitForGpuIdle() { return idle; }
    static UINT64 GetCompletedFence() { return completed; }
    static UINT64 GetPendingSubmissionFence() { return 99; }
};
struct RetiredMeshDouble {
    UINT64 Fence = 0;
    std::shared_ptr<int> VertexBuffer;
    std::shared_ptr<int> Mesh;
};
struct CoordinatorDouble {
    unsigned cancelled = 0;
    bool Cancel(unsigned owner) {
        cancelled = owner;
        return owner != 0;
    }
};
struct LiveState {
    Registry::EntityRef Visible;
    std::array<RetiredMeshDouble, 4> Retired;
    bool Enabled = false;
    unsigned Owner = 0;
    CoordinatorDouble Coordinator;
    std::optional<int> Prepared, Requested, RetryUploadAfter;
    const char* Status = "";
};

LiveState g_LivePlanet;

struct ProceduralScene {
    static bool StopPlanetPreviewForHistory();
};
struct ImGuiManager {
    struct EntitySnapshot { EntityID Entity; bool WasAlive; std::shared_ptr<int> mesh; };
    vector<vector<EntitySnapshot>> m_UndoStack, m_RedoStack;
    unsigned m_EditRevision = 0;
    bool sawPreviewInInverse = false;
    void Undo();
    void Redo();
    void FinalizeUndoCaptureIfIdle() {}
    unsigned releasedIds = 0;
    void ReleaseGeneratedIds(const vector<EntitySnapshot>& snapshots) {
        // Geometry graph output must give IDs back before the inverse is captured, but only for history that is applied.
        assert(!Registry::terrainMarker);
        releasedIds += static_cast<unsigned>(snapshots.size());
    }
    EntitySnapshot CaptureEntity(EntityID e) {
        assert(e == id);
        sawPreviewInInverse |= Registry::terrainMarker;
        return {e, Registry::alive, ComponentManager::mesh.VertexBuffer};
    }
    void RestoreHistoryGroupAfterGpuIdle(const vector<EntitySnapshot>& snapshots) {
        for (const auto& entry : snapshots) {
            if (!entry.WasAlive) {
                if (Registry::alive) World::DestroyEntity(Entity{entry.Entity});
                continue;
            }
            if (!Registry::alive) Registry::Allocate(false);
            ComponentManager::mesh.VertexBuffer = entry.mesh;
            // The ordinary history format does not store TerrainChunk;
            // restoring onto an already-alive preview would leave its marker.
        }
    }
};
"""


CASES = r"""
static std::shared_ptr<int> DeletedUserMesh() {
    const auto user = Registry::Allocate(false);
    assert(user.Id == id);
    auto geometry = std::make_shared<int>(1234);
    ComponentManager::mesh.VertexBuffer = geometry;
    World::DestroyEntity(Entity{user.Id});
    return geometry;
}

static std::weak_ptr<int> RecycleAsPreview() {
    g_LivePlanet = {};
    g_LivePlanet.Visible = Registry::Allocate(true);
    assert(g_LivePlanet.Visible.Id == id);
    g_LivePlanet.Enabled = true;
    g_LivePlanet.Owner = 71;
    g_LivePlanet.Prepared = 13;
    ComponentManager::mesh.VertexBuffer = std::make_shared<int>(4321);
    return ComponentManager::mesh.VertexBuffer;
}

int main() {
    for (bool redo : {false, true}) {
        auto user = DeletedUserMesh();
        const auto retiredPreview = RecycleAsPreview();
        const auto preview = g_LivePlanet.Visible;
        ImGuiManager history;
        auto& applied = redo ? history.m_RedoStack : history.m_UndoStack;
        auto& inverse = redo ? history.m_UndoStack : history.m_RedoStack;
        auto apply = [&] { if (redo) history.Redo(); else history.Undo(); };

        apply(); // Empty history must not stop a valid preview.
        assert(g_LivePlanet.Enabled && Registry::IsCurrent(preview));
        applied.push_back({{id, true, user}});
        GraphicsDevice::idle = false;
        apply();
        assert(g_LivePlanet.Enabled && Registry::IsCurrent(preview) && applied.size() == 1);
        GraphicsDevice::idle = true;

        // A blocked release must not consume history or capture the preview.
        for (auto& slot : g_LivePlanet.Retired) slot.Fence = 2;
        apply();
        assert(Registry::IsCurrent(preview) && applied.size() == 1 && inverse.empty() && history.releasedIds == 0);
        GraphicsDevice::completed = 2;
        apply();
        assert(applied.empty() && inverse.size() == 1 && !inverse.front().front().WasAlive);
        assert(history.m_EditRevision == 1 && !history.sawPreviewInInverse && history.releasedIds == 1);
        assert(!g_LivePlanet.Enabled && !g_LivePlanet.Prepared &&
               g_LivePlanet.Coordinator.cancelled == 71 && !Registry::IsCurrent(preview));
        assert(Registry::alive && !Registry::terrainMarker && ComponentManager::mesh.VertexBuffer == user);
        assert(!retiredPreview.expired()); // Superseded GPU geometry is still fence-owned.
        assert(ProceduralScene::StopPlanetPreviewForHistory());
        assert(Registry::alive && ComponentManager::mesh.VertexBuffer == user);

        // Replaying the inverse should restore the true absent state, not cached preview.
        if (redo) history.Undo(); else history.Redo();
        assert(!Registry::alive && !Registry::terrainMarker);
        GraphicsDevice::completed = 0;
    }
    std::puts("Undo and Redo numeric-ID reuse: user mesh restored unmarked, inverse excludes preview");
}
"""


def main():
    history = (ROOT / "source/editor/editorhistory.cpp").read_text(encoding="utf-8-sig")
    scene = (ROOT / "source/procedural/proceduralscene.cpp").read_text(encoding="utf-8-sig")
    selected = [definition(scene, signature) for signature in (
        "void CollectLivePlanetRetired()",
        "bool HasLivePlanetRetireSlot(unsigned reserve)",
        "void RetireLivePlanet(Registry::EntityRef ref)",
        "void StopLivePlanet()",
        "bool ProceduralScene::StopPlanetPreviewForHistory()",
    )]
    selected += [definition(history, f"void ImGuiManager::{action}()") for action in ("Undo", "Redo")]
    with tempfile.TemporaryDirectory(prefix="planet-history-") as directory:
        src = Path(directory) / "history.cpp"
        exe = Path(directory) / "history"
        src.write_text("\n".join([DOUBLES, *selected, CASES]), encoding="utf-8")
        compiler = shlex.split(os.environ.get("CXX", "c++"))
        subprocess.run([*compiler, "-std=c++20", "-Wall", "-Wextra", "-Werror", str(src), "-o", str(exe)],
                       check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
