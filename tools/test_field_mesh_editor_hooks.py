"""Verify the source wiring for the editor-only GPU mesh bake."""
from pathlib import Path
from xml.etree import ElementTree as ET

ROOT = Path(__file__).resolve().parents[1]


def read(relative):
    return (ROOT / relative).read_text(encoding="utf-8-sig")


def main():
    app = read("source/editor/editorprocedural.cpp")
    slot = app.split('if (ImGui::BeginTabItem("Field Studio"))', 1)[1].split(
        'if (ImGui::BeginTabItem("Field Studio: ノード"))', 1)[0]
    begin = slot.index("GpuBake::Enabled()")
    enqueue = slot.index("GpuBake::Queue(recipe, gpuRevision)")
    guards = slot[begin:enqueue]
    for token in ("ProjectManager::IsPlaying()", "planetPatch != PlanetBake::Off", "recipe.Resolution > 32"):
        assert token in guards
    assert "[params = recipe, mode = planetPatch, focus = nestedFocus, direction = globeFocus]" in slot
    assert "BakeModes::Build(mode, params, result.Mesh, focus, direction)" in slot
    assert "bakedNestedFocus = result.NestedFocus" in slot
    assert "DrawNestedEarthFocus(nestedFocus)" in slot
    for token in ("PlanetBake::CrossFaceEarthGlobe", "DrawCrossFaceEarthFocus(globeFocus)",
                  "result.GlobeFocus = direction", "bakedGlobeFocus = result.GlobeFocus",
                  "!BakeModes::SameFocus(globeFocus, bakedGlobeFocus)"):
        assert token in slot
    assert "&& !staleFocus && !earthBusy && !earthWhilePlaying" in slot
    assert "PlaceFieldMesh(baked, BakeModes::Label(" in slot
    assert "PatchPreview::HydraulicName" in slot
    assert "GpuBake::Read(gpuRevision, baked)" in slot
    assert slot.count("GpuBake::Cancel(gpuRevision)") >= 3
    assert "if (planetPatch == PlanetBake::Off)" in slot
    assert "!planetPatch" not in slot

    frame = read("source/rendering/renderframe.cpp").split("void RenderFrame::EndDraw()", 1)[1]
    order = [frame.index(key) for key in (
        "SetDescriptorHeap()",
        "FieldMeshEditorBake::RecordBeforeEditorDraw()",
        "ExecuteCommandLists(",
        "FieldMeshEditorBake::OnFrameExecuted()",
        "m_SwapChain->Present(",
        "m_QueueTimeline.SignalFrame(",
        "if (!GraphicsDevice::CheckDeviceHealth(signalHr",
        "FieldMeshEditorBake::OnFrameSubmitted(m_FenceValues[m_FrameIndex])")]
    assert order == sorted(order)
    teardown = read("source/rendering/graphicsdevice.cpp").split("void GraphicsDevice::Uninit()", 1)[1]
    assert teardown.index("WaitForGpuIdle()") < teardown.index("FieldMeshEditorBake::ShutdownAfterGraphicsDrain(gpuDrained)")         < teardown.index("AssetThumbnailManager::Shutdown()")

    project = ET.parse(ROOT / "DirectX12.vcxproj")
    ns = {"m": "http://schemas.microsoft.com/developer/msbuild/2003"}
    target = r"source\rendering\field\fieldmesheditorbake.cpp"
    assert len([e for e in project.findall("./m:ItemGroup/m:ClCompile", ns) if e.attrib["Include"] == target]) == 1
    print("Field Studio GPU bake wiring: optional guarded UI, actual execute/signal order, and idle teardown verified.")


if __name__ == "__main__":
    main()
