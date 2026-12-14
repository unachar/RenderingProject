"""Exercise static mesh uploads and the real staging pool with a CPU command recorder."""
import os
from pathlib import Path
import shutil
import subprocess
from tempfile import TemporaryDirectory


ROOT = Path(__file__).resolve().parents[1]


def section(path, start, stop):
    text = (ROOT / "source" / path).read_text(encoding="utf-8-sig")
    first = text.index(start)
    return text[first:text.index(stop, first)]


def fixture():
    code = (ROOT / "tools/static_model_upload_fixture.cpp.in").read_text(encoding="utf-8")
    for marker, body in {
        "@POOL@": section("assets/texturemanager.cpp", "struct UploadPoolEntry", "struct StreamingUploadEntry"),
        "@MANAGER@": section("assets/texturemanager.cpp", "bool TextureManager::IsBatchLoading()",
                             "bool TextureManager::ExecuteCommandListAndSync("),
        "@DECLARATIONS@": section("models/staticmodel.h", "    bool UploadBufferData(",
                                  "    bool CreateDefaultBufferAndUpload("),
        "@UPLOAD@": section("models/staticmodel.cpp", "bool StaticModelResource::UploadBufferData(",
                            "bool StaticModelResource::CreateDefaultBufferAndUpload("),
    }.items():
        code = code.replace(marker, body)
    return code


def test_static_model_upload():
    compiler = os.environ.get("CXX") or ("cl" if shutil.which("cl") else "c++")
    with TemporaryDirectory() as tmp:
        work = Path(tmp)
        (work / "test.cpp").write_text(fixture(), encoding="utf-8")
        if Path(compiler).stem.lower() == "cl":
            flags = ["/nologo", "/std:c++20", "/EHsc", "/utf-8", "/O2"]
        else:
            flags = ["-std=c++20", "-O2", "-pthread", "-o", "test.exe"]
        subprocess.run([compiler, *flags, "test.cpp"], cwd=work, check=True, timeout=60)
        subprocess.run([work / "test.exe"], cwd=work, check=True, timeout=30)


if __name__ == "__main__":
    test_static_model_upload()
