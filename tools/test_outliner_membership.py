"""Exercise the editor's hierarchy scratch sets and Shift selection without a renderer.

Run with Python 3 and a C++20 compiler (on Windows, use an x64 VS prompt).
Draw tree expansion and click delivery are simulated; selected flags, duplicate
guards, parent grouping and the entire selection path come from editorscene.cpp.
"""
from pathlib import Path
import os
import subprocess
from tempfile import TemporaryDirectory

root = Path(__file__).resolve().parents[1]
scene = (root / "source/editor/editorscene.cpp").read_text(encoding="utf-8-sig")


def section(begin, end):
    start = scene.index(begin)
    return scene[start:scene.index(end, start)]


mask = "static std::bitset<g_kMAX_ENTITIES> OutlinerSelectionMask"
helper = section(mask, "void ImGuiManager::DrawHierarchyWindow()") if mask in scene else ""

source = r"""
#include <algorithm>
#include <array>
#include <bitset>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <new>
#include <numeric>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>
using namespace std;
using EntityID = uint32_t;
using IDs = vector<EntityID>;
constexpr EntityID g_kMAX_ENTITIES = 16384, g_kINVALID_ENTITY = UINT32_MAX;

size_t allocations, linearScans, finalized;
void* operator new(size_t n) {
    ++allocations;
    if (auto p = malloc(n ? n : 1)) return p;
    throw bad_alloc();
}
void operator delete(void* p) noexcept { free(p); }
void operator delete(void* p, size_t) noexcept { free(p); }

IDs dense;
array<EntityID, g_kMAX_ENTITIES> parents;
bitset<g_kMAX_ENTITIES> excluded;
struct TransformComponent {};
namespace ComponentManager {
    template<class T> const IDs& GetDenseEntities() { return dense; }
}
namespace SceneHierarchy {
    IDs Entities() { return dense; }
    EntityID Parent(EntityID id) { return parents.at(id); }
}
namespace Registry { bool IsAlive(EntityID id) { return id < g_kMAX_ENTITIES; } }
namespace ImGui {
    struct IO { bool KeyCtrl; } io{};
    IO& GetIO() { return io; }
    // Enough of ImGui to run the off-screen shortcut: every row sits at the same height, on or off screen.
    struct Vec2 { float x, y; };
    float rowY = 0;
    size_t dummies = 0;
    int depth = 0;
    Vec2 GetCursorScreenPos() { return {0, rowY}; }
    const void* GetDragDropPayload() { return nullptr; }
    void PushID(int) { ++depth; }
    void PopID() { --depth; }
    unsigned GetID(const char*) { return 1; }
    bool TreeNodeGetOpen(unsigned) { return true; }
    void Dummy(Vec2) { ++dummies; }
}
using ImVec2 = ImGui::Vec2;
bool IsEditableEntity(EntityID id) { return Registry::IsAlive(id) && !excluded.test(id); }
void FinalizeUndoCaptureIfIdle(bool force) { assert(force); ++finalized; }
""" + helper + r"""
struct ImGuiManager {
    EntityID m_SelectedEntity = g_kINVALID_ENTITY, m_EntitySelectionAnchor = g_kINVALID_ENTITY;
    IDs m_SelectedEntities, highlights;
    bool IsEntitySelected(EntityID);
    void SyncEntitySelection();
    void SelectEntity(EntityID, bool = false);
    void SelectEntityRange(EntityID, const IDs&);

    const IDs& draw(bool filter = false) {
        int totalCount = 0;
        const bool anyFilterActive = filter;
        const EntityID m_RenamingEntity = g_kINVALID_ENTITY;
        const float listTop = 0, listBottom = 100, offscreenMargin = 10, textLineHeight = 10;
        highlights.clear();
""" + section("    static vector<EntityID> visible;", "    // 種類アイコン") + r"""
        assert(totalCount == int(all.size()));
""" + section("    std::function<void(EntityID)> drawEntity =", "        const char* displayName =") + r"""
        visible.push_back(entity);
        constexpr unsigned ImGuiTreeNodeFlags_Selected = 1;
        unsigned flags = 0;
""" + section("        if (selectedSet.", "        const auto childList =") + r"""
        if (flags) highlights.push_back(entity);
        auto it = children.find(entity);
        if (!filter && it != children.end())
            for (auto child : it->second) drawEntity(child);
    };
        const auto& rows = filter ? all : children[g_kINVALID_ENTITY];
        for (auto id : rows) drawEntity(id);
        for (auto id : rows) drawEntity(id); // a root revisited during a folder change
        return visible;
    }
};
""" + section("bool ImGuiManager::IsEntitySelected(", "void ImGuiManager::ReparentSelection(").replace(
    "return find(m_SelectedEntities.begin()", "++linearScans; return find(m_SelectedEntities.begin()") + r"""
int main() {
    ImGuiManager ui;
    parents.fill(g_kINVALID_ENTITY);
    parents[10] = 0;
    parents[7] = 8;
    parents[8] = 42;
    parents[9] = g_kMAX_ENTITIES;
    excluded.set(42);
    dense = {10, 0, 16383, 7, 8, 9, 42};
    ui.m_SelectedEntities = {8, 7, 10, g_kINVALID_ENTITY};
    ui.m_EntitySelectionAnchor = 8;
    const auto& rows = ui.draw();
    assert((rows == IDs{0, 10, 16383, 8, 7, 9}));
    assert((ui.highlights == IDs{10, 8, 7}));
    {
        // Rows outside the list only reserve space, but selection ranges still see every row in the same order.
        const IDs onscreen = rows;
        assert(ImGui::dummies == 0);
        ImGui::rowY = 5000;
        assert(ui.draw() == onscreen && ImGui::dummies == 4 && ImGui::depth == 0); // 0 and 8 have open children
        assert((ui.highlights == IDs{8}));
        const size_t before = ImGui::dummies;
        ui.draw(true); // a filter always evaluates every row
        assert(ImGui::dummies == before);
        ImGui::rowY = 0;
        ui.draw();
    }
    ui.SelectEntityRange(10, rows);
    assert((ui.m_SelectedEntities == IDs{10, 16383, 8}));
    assert(ui.m_SelectedEntity == 10 && ui.m_EntitySelectionAnchor == 8 && finalized == 1);
    ImGui::io.KeyCtrl = true;
    ui.SelectEntityRange(9, rows);
    assert((ui.m_SelectedEntities == IDs{10, 16383, 8, 7, 9}) && finalized == 2);
    assert((ui.draw(true) == IDs{10, 0, 16383, 7, 8, 9}));

    // Same numeric IDs, different parents and editability; then delete the anchor.
    parents[0] = 10;
    parents[10] = 16383;
    parents[7] = g_kINVALID_ENTITY;
    parents[8] = 7;
    excluded.reset(42);
    dense = {10, 0, 16383, 7, 8, 42};
    assert((ui.draw() == IDs{16383, 10, 0, 7, 8, 42}));
    dense = {0, 42};
    ImGui::io.KeyCtrl = false;
    ui.SelectEntityRange(42, ui.draw());
    assert(ui.m_SelectedEntities == IDs{42} && ui.m_EntitySelectionAnchor == 42 && finalized == 3);
    dense.clear();
    assert(ui.draw().empty() && ui.highlights.empty());

    parents.fill(g_kINVALID_ENTITY);
    dense.resize(g_kMAX_ENTITIES);
    iota(dense.begin(), dense.end(), 0u);
    ui.m_SelectedEntities = dense;
    ui.draw();
    allocations = 0;
    const auto& denseRows = ui.draw();
    assert(denseRows == dense && ui.highlights == dense);
    const auto warm = allocations;
    linearScans = 0;
    ui.m_EntitySelectionAnchor = dense.back();
    ui.SelectEntityRange(0, denseRows);
    assert(ui.m_SelectedEntities == dense && ui.m_SelectedEntity == 0);
    ui.m_SelectedEntities = {16383, 0};
    ImGui::io.KeyCtrl = true;
    ui.SelectEntityRange(0, denseRows);
    assert(ui.m_SelectedEntities.size() == dense.size());
    assert(ui.m_SelectedEntities.front() == 16383 && ui.m_SelectedEntity == 0);
    assert(equal(dense.begin(), dense.end() - 1, ui.m_SelectedEntities.begin() + 1));
    printf("16384 warm rows: %zu allocations; Shift and Ctrl+Shift: %zu linear membership scans\n",
           warm, linearScans);
    // Fixed std::function overhead is fine. Per-row allocations or rescans are not.
    return warm > 16 || linearScans > 2 ? 1 : 0;
}
"""


def test_outliner_membership():
    with TemporaryDirectory() as tmp:
        path = Path(tmp)
        (path / "test.cpp").write_text(source, encoding="utf-8")
        if os.name == "nt":
            build = ["cl", "/nologo", "/std:c++20", "/utf-8", "/EHsc", "/O2", "test.cpp"]
        else:
            build = ["c++", "-std=c++20", "-O2", "test.cpp", "-o", "test.exe"]
        subprocess.run(build, cwd=path, check=True, timeout=90)
        subprocess.run([path / "test.exe"], cwd=path, check=True, timeout=15)


if __name__ == "__main__":
    test_outliner_membership()
