"""Run from a VS x64 dev prompt: python tools/test_skinning_upload.py."""
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory
import xml.etree.ElementTree as ET

root = Path(__file__).resolve().parents[1]
models = root / "source/models"
header = (models / "skinningwork.h").read_text(encoding="utf-8-sig")
source = (models / "animationskinning.cpp").read_text(encoding="utf-8-sig")
if "inline constexpr unsigned UploadMatrixCount(" in header:
    start = header.index("inline constexpr unsigned UploadMatrixCount(")
    end = header.index("\n    }", start) + len("\n    }")
    policy = header[start:end]
    assert "srvDesc.Buffer.NumElements = boneCount;" in source
    assert "boneBufferSize = sizeof(XMFLOAT4X4) * boneCount;" in source
else:
    assert "srvDesc.Buffer.NumElements = m_kMAX_BONES;" in source
    policy = "unsigned UploadMatrixCount(size_t, bool, unsigned limit) { return limit; }"
props = ET.parse(root / "config/msbuild/Directory.Build.props")
version = props.findtext(".//{*}DirectXShaderCompilerPackageVersion")
dxc = root / f"packages/Microsoft.Direct3D.DXC.{version}/build/native/bin/x64/dxc.exe"
build = root / "build/obj"
build.mkdir(parents=True, exist_ok=True)
with TemporaryDirectory(prefix="skin-upload-", dir=build) as directory:
    tmp = Path(directory)
    (tmp / "skinning_upload_policy.inl").write_text(
        "#include <cstddef>\nnamespace AnimationSkinning {\n" + policy + "\n}\n", encoding="utf-8")
    shader = root / "shader/hlsl/skinning_cs.hlsl"
    subprocess.run([dxc, "-T", "cs_6_0", "-E", "main", "-O3", "-Fo", "skinning.cso", shader], cwd=tmp, check=True)
    subprocess.run(["cl", "/nologo", "/utf-8", "/O2", "/EHsc", "/std:c++20", f"/I{tmp}",
                    root / "tools/skinning_upload_warp.cpp", "/link", "d3d12.lib", "dxgi.lib"], cwd=tmp, check=True)
    subprocess.run([tmp / "skinning_upload_warp.exe"], cwd=tmp, check=True)

