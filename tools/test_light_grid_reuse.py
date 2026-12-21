"""Compile the production Forward+/deferred grid recording path against a D3D12 command recorder."""
from pathlib import Path
import os
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def test_reuse():
    source = (ROOT / "source/rendering/lightinstancebuilder.cpp").read_text(encoding="utf-8-sig")
    start = source.index("namespace\n{")
    snapshot = source[start:source.index("bool CreateBuffer(", start)]
    start = source.index("void LightInstanceBuilder::BeginFrame(")
    build = source[start:source.index("D3D12_GPU_VIRTUAL_ADDRESS LightInstanceBuilder::GetTileIndexAddress", start)]
    # Keep reset, execution and teardown wiring under test too.
    frame = (ROOT / "source/rendering/renderframe.cpp").read_text(encoding="utf-8-sig")
    assert frame.index("m_CommandList->Reset(") < frame.index("LightInstanceBuilder::BeginFrame(")
    assert frame.index("m_CommandQueue->ExecuteCommandLists(") < frame.index("LightInstanceBuilder::OnFrameExecuted(")
    device = (ROOT / "source/rendering/graphicsdevice.cpp").read_text(encoding="utf-8-sig")
    split = device[device.index("GraphicsDevice::SubmitForExternalCompute("):]
    assert split.index("m_CommandQueue->ExecuteCommandLists(") < split.index("LightInstanceBuilder::OnFrameExecuted(") < split.index("m_CommandList->Reset(")
    shutdown = source[source.index("void LightInstanceBuilder::Shutdown()"):source.index("bool LightInstanceBuilder::IsAvailable()")]
    assert "g_GridSnapshots[frame].Status = GridStatus::Empty" in shutdown
    assert "g_GridSnapshots[frame].SubmittedInShaderRead = false" in shutdown
    fixture = (ROOT / "tools/light_grid_reuse_fixture.cpp.in").read_text()
    with tempfile.TemporaryDirectory() as tmp:
        src = Path(tmp) / "grid.cpp"
        src.write_text(fixture.replace("// INSERT SNAPSHOT", snapshot).replace("// INSERT BUILD", build))
        if os.name == "nt":
            exe = Path(tmp) / "grid.exe"
            args = [os.getenv("CXX", "cl"), "/nologo", "/EHsc", "/std:c++20", "/O2", "/utf-8", f"/I{ROOT / 'source/rendering'}", str(src), f"/Fe:{exe}"]
        else:
            exe = Path(tmp) / "grid"
            args = [os.getenv("CXX", "c++"), "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", f"-I{ROOT / 'source/rendering'}", str(src), "-o", str(exe)]
            if os.getenv("GRID_SANITIZE"):
                args.extend(["-fsanitize=address,undefined", "-fno-omit-frame-pointer"])
        subprocess.run(args, cwd=tmp, check=True)
        subprocess.run([str(exe)], cwd=tmp, check=True)


if __name__ == "__main__":
    test_reuse()
