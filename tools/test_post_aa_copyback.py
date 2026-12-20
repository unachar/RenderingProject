"""Exercise the production AA routing and post-draw D3D12 copy sequence without a GPU."""
from pathlib import Path
import os
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def test_post_aa_copyback():
    post = (ROOT / "source/rendering/postprocesspass.cpp").read_text(encoding="utf-8-sig")
    draw = post.split("void PostProcessPass::ApplyAntiAliasing()", 1)[1].split("\n}\n", 1)[0]
    # Omit the draw itself: this verifies post-draw bytes/states, not shader output.
    route = draw[draw.index("if (TemporalUpscaler::IsRequested())"):draw.index("RenderFrame::SetDescriptorHeap();")]
    after_draw = draw.split("m_CommandList->DrawInstanced(3, 1, 0, 0);", 1)[1]
    fixture = (ROOT / "tools/post_aa_copyback_fixture.cpp.in").read_text()
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp)
        src = path / "fixture.cpp"
        src.write_text(fixture.replace("@ROUTE@", route).replace("@AFTER_DRAW@", after_draw), encoding="utf-8")
        if os.name == "nt":
            exe = path / "test.exe"
            subprocess.run(["cl", "/nologo", "/EHsc", "/std:c++17", "/O2", "/utf-8", src, f"/Fe:{exe}"],
                           cwd=path, check=True)
        else:
            exe = path / "test"
            subprocess.run([os.environ.get("CXX", "c++"), "-std=c++17", "-Wall", "-Wextra", "-O2",
                            src, "-o", exe], check=True)
        subprocess.run([exe], cwd=path, check=True)


if __name__ == "__main__":
    test_post_aa_copyback()
