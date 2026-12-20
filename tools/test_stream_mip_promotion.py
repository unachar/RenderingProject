"""Exercise TextureManager's ordered mip-promotion loop and the actual bundled D3DX12 copy helpers.

Portable device/command mocks, not a GPU or timing test. Set CXXFLAGS to enable sanitizers.
"""
import os
from pathlib import Path
import shlex
import shutil
import subprocess
from tempfile import TemporaryDirectory


def test_stream_mip_promotion():
    tools = Path(__file__).resolve().parent
    src = (tools.parent / "source/assets/texturemanager.cpp").read_text(encoding="utf-8-sig")
    helper = (tools.parent / "source/d3dx12.h").read_text(encoding="utf-8-sig")
    start = src.index("    if (options.Enabled && (stats.TextureBytes >=")
    end = src.index("\n}\n\nbool TextureManager::IsReservedResourceStreamingSupported", start)
    helpers = helper[helper.index("inline void MemcpySubresource("):helper.index("template <UINT MaxSubresources>", helper.index("inline void MemcpySubresource("))]
    test = (tools / "stream_mip_promotion_fixture.cpp.in").read_text(encoding="utf-8")
    test = test.replace("// INSERT_HELPERS", helpers).replace("// INSERT_PROMOTION", src[start:end])
    with TemporaryDirectory() as tmp:
        directory = Path(tmp)
        (directory / "test.cpp").write_text(test, encoding="utf-8")
        cc = os.environ.get("CXX") or ("cl" if shutil.which("cl") else "c++")
        flags = ["/nologo", "/EHsc", "/std:c++20", "/O2"] if Path(cc).stem.lower() == "cl" else [
            "-std=c++20", "-O2", "-o", "test.exe"]
        subprocess.run([cc, *flags, *shlex.split(os.environ.get("CXXFLAGS", "")), "test.cpp"], cwd=tmp, check=True)
        subprocess.run([directory / "test.exe"], cwd=tmp, check=True)


if __name__ == "__main__":
    test_stream_mip_promotion()
