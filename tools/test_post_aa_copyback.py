"""Run the production post-AA root bindings, draw/RTV transitions and copy sequence without a GPU."""
from pathlib import Path
import os
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def test_post_aa_copyback():
    render = ROOT / "source/rendering"
    post = (render / "postprocesspass.cpp").read_text(encoding="utf-8-sig")
    targets = (render / "rendertargets.cpp").read_text(encoding="utf-8-sig")
    draw = post.split("void PostProcessPass::ApplyAntiAliasing()", 1)[1].split("\n}\n", 1)[0].split("{", 1)[1]
    capture = post[post.index("const uint64_t historyConfiguration ="):post.index("    UpdateCameraConstants();")]
    state = "\n".join(line for line in post.splitlines() if line.strip().startswith(
        ("uint64_t g_PostTaaHistoryGeneration ", "bool g_ScaledTaaAlternateIsHistory ")))
    alloc = targets[targets.index("bool RenderTargets::EnsureScaledTaaAlternate()"):targets.index("bool RenderTargets::CreateSceneRenderTarget()")]
    alloc = alloc.replace("bool RenderTargets::EnsureScaledTaaAlternate()", "static bool EnsureScaledTaaAlternate()")
    init = targets[targets.index("D3D12_SHADER_RESOURCE_VIEW_DESC aaSrvDesc{}"):targets.index("m_TaaFrameIndex = 0;")]
    fixture = (ROOT / "tools/post_aa_copyback_fixture.cpp.in").read_text()
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp)
        src = path / "fixture.cpp"
        src.write_text(fixture.replace("@DRAW@", draw).replace("@CAPTURE@", capture).replace("@POST_STATE@", state)
                       .replace("@ALLOCATION@", alloc).replace("@DESCRIPTORS@", init), encoding="utf-8")
        if os.name == "nt":
            exe = path / "test.exe"
            subprocess.run(["cl", "/nologo", "/EHsc", "/std:c++17", "/O2", "/utf-8", f"/I{render}", src, f"/Fe:{exe}"],
                           cwd=path, check=True)
        else:
            exe = path / "test"
            subprocess.run([os.environ.get("CXX", "c++"), "-std=c++17", "-Wall", "-Wextra", "-O2",
                            "-I", render, src, "-o", exe], check=True)
        subprocess.run([exe], cwd=path, check=True)


if __name__ == "__main__":
    test_post_aa_copyback()
