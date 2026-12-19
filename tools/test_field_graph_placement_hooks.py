"""Check production hooks for the CPU graph drop transaction; no D3D12 invocation."""
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def section(text, start, end):
    return text.split(start, 1)[1].split(end, 1)[0]


def read(path):
    return (ROOT / path).read_text(encoding="utf-8-sig")


assets = read("source/editor/editorassets.cpp")
updates = read("source/editor/imguimanager.cpp")
header = read("source/editor/imguimanager.h")
scene = read("source/editor/editorscene.cpp")
procedural = read("source/editor/editorprocedural.cpp")
worker = read("source/editor/fieldgraphplacement.h")

assert "FieldGraphPlacement::Controller graphDrop" in assets
assert "bool PlaceFieldMesh(const FieldSurface::Mesh&" in header

drag = section(assets, "void ImGuiManager::AcceptSceneAssetDrop(", "void ImGuiManager::ValidateSceneModelDrag(")
delivery = drag.index("!state.Model && payload->IsDelivery()")
assert drag.index("IsSceneFieldGraph(state.Path)") > delivery
assert drag.index("state.Delivered = true", delivery) < drag.index("PlaceAssetInScene(state.Path, mouse);", delivery)
assert "UpdateSceneModelDrag(mouse, payload->IsDelivery(), viewProjection)" in drag

source = section(assets, "void ImGuiManager::BeginAssetDragSource(", "filesystem::path ImGuiManager::CreatePrefabFromDrop(")
# Do not canonicalize an absolute .fieldgraph payload before the worker sees its links.
assert "IsSceneFieldGraph(path) ? PathToUtf8(path) : MakeRelativeAssetPath(path)" in source
assert 'SetDragDropPayload("ASSET_PATH", relative.c_str(), relative.size() + 1)' in source

place = section(assets, "void ImGuiManager::PlaceAssetInScene(", "EntityID ImGuiManager::PlaceStaticModelInScene(")
graph = section(place, "if (IsSceneFieldGraph(path))", "const bool prefab")
assert graph.count("GetAssetPlacementPosition(sceneMouse, pos)") == 1
assert "GraphDropContext(m_FieldGraphSceneEpoch" in graph
assert "graphDrop.Queue" in graph and "pos.x,pos.y,pos.z" in graph
assert "World::CreateEntity" not in graph and "ImGui::GetMousePos" not in graph
assert "LoadPrefabInstance(path" in place and "PlaceStaticModelInScene(path" in place
tick = section(assets, "void ImGuiManager::BeginSceneAssetDragFrame()", "EntityID ImGuiManager::UpdateSceneModelDrag(")
assert tick.index("graphDrop.SetContext") < tick.index("graphDrop.Poll(PlaceFieldMesh")
assert "ProjectManager::GetPlaySession()" in assets and "ProjectManager::IsPlaying()" in tick
assert "ImGui::IsAnyItemActive()" in tick and "graphDrop.Cancel()" in tick
assert updates.index("BeginSceneAssetDragFrame();") < updates.index("Registry().DrawVisibleWindows();")
cut = section(scene, "bool ImGuiManager::DestroySceneEntities()", "void ImGuiManager::RestoreLoadedEntityAfterGpuIdle(")
assert cut.index("WaitForGpuIdle()") < cut.index("++m_FieldGraphSceneEpoch") < cut.index("Registry::DestroySceneEntities(")

placement = section(procedural, "bool ImGuiManager::PlaceFieldMesh(", "void ImGuiManager::DrawProceduralWindow(")
assert placement.index("World::CreateEntity()") < placement.index("FieldMeshBridge::Upload")
assert placement.index("World::DestroyEntity(entity)") < placement.index("PushUndoSnapshot(missing)")
assert "Add<TransformComponent>().Add<MeshComponent>()" in placement
assert "SceneFile::" not in worker and "World::" not in worker
print("Field graph scene-drop wiring: delivery-only, fixed position, context gating, common Mesh/Undo route.")
