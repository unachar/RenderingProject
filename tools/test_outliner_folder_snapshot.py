"""Run DrawHierarchyWindow's folder snapshot block on portable root/name-component fixtures."""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
from tempfile import TemporaryDirectory


root = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sanitize", action="store_true", help="ASan and UBSan on GCC/Clang")
    args = parser.parse_args()
    scene = (root / "source/editor/editorscene.cpp").read_text(encoding="utf-8-sig")
    begin = scene.index("    auto addFolderPath =", scene.index("void ImGuiManager::DrawHierarchyWindow()"))
    block = scene[begin:scene.index("    string folderMoveTarget;", begin)]
    fixture = (root / "tools/outliner_folder_snapshot_fixture.cpp.in").read_text(encoding="utf-8")
    compiler = os.environ.get("CXX") or ("cl" if shutil.which("cl") else "c++")
    with TemporaryDirectory() as tmp:
        work = Path(tmp)
        (work / "test.cpp").write_text(fixture.replace("// INSERT PRODUCTION SNAPSHOT", block), encoding="utf-8")
        if Path(compiler).stem.lower() == "cl":
            if args.sanitize:
                parser.error("--sanitize requires GCC or Clang")
            flags = ["/nologo", "/std:c++20", "/utf-8", "/EHsc", "/O2", "/Fetest.exe"]
        else:
            flags = ["-std=c++20", "-Wall", "-Wextra", "-Werror", "-O2", "-o", "test.exe"]
            if args.sanitize:
                flags += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-O1", "-g"]
        subprocess.run([compiler, *flags, "test.cpp"], cwd=work, check=True)
        subprocess.run([str(work / "test.exe")], cwd=work, check=True, timeout=45)


if __name__ == "__main__":
    main()
