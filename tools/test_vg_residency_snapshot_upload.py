"""Exercise the real residency upload path and GpuSceneBuffer with in-memory D3D resources."""
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def test_vg_residency_snapshot_upload():
    source = (ROOT / "source/virtualgeometry/virtualgeometrystreaming.cpp").read_text(encoding="utf-8-sig")
    buffer = (ROOT / "source/rendering/gpuscene/gpuscenebuffer.cpp").read_text(encoding="utf-8-sig")
    header = (ROOT / "source/rendering/gpuscene/gpuscenebuffer.h").read_text(encoding="utf-8-sig")
    code = (ROOT / "tools/vg_residency_snapshot_fixture.cpp.in").read_text(encoding="utf-8")
    start = source.index("        uint32_t frameIndex = GraphicsDevice::GetFrameIndex();\n        auto& frame = Current();")
    for marker, body in {
        "@HEADER@": header[header.index("struct GpuSceneUploadRange\n"):],
        "@BUFFER@": buffer[buffer.index("void GpuSceneUploadRanges::Add"):],
        "@IMPORT@": source[source.index("        RenderGraph::ResourceHandle Import("):source.index("        void CollectFeedback")],
        "@PREPARE@": source[start:source.index("        auto& stats = state.Stats;", start)],
    }.items():
        code = code.replace(marker, body)

    with tempfile.TemporaryDirectory(prefix="vg_snapshot_") as temp:
        path = Path(temp)
        (path / "fixture.cpp").write_text(code, encoding="utf-8")
        command = (["cl", "/nologo", "/std:c++20", "/EHsc", "/utf-8", "fixture.cpp"] if os.name == "nt" else
                   [os.environ.get("CXX", "c++"), "-std=c++20", "fixture.cpp", "-o", "fixture.exe"])
        subprocess.run(command, cwd=path, check=True)
        subprocess.run([path / "fixture.exe"], cwd=path, check=True)


if __name__ == "__main__":
    test_vg_residency_snapshot_upload()
