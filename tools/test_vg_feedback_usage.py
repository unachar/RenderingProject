"""Run production CollectFeedback over CPU-mapped fake readbacks and the real residency manager."""
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def test_vg_feedback_usage():
    src = (ROOT / "source/virtualgeometry/virtualgeometrystreaming.cpp").read_text(encoding="utf-8-sig")
    start = src.index("        void CollectFeedback()")
    collect = src[start:src.index("\n    }\n", start)]
    # Count source-level accesses to the mapped usage mask, not cache misses/DRAM loads.
    original = "const auto* usage = values + 4 + RequestCapacity;"
    assert collect.count(original) == 1
    collect = collect.replace(original, "CountedMask usage{values + 4 + RequestCapacity, frame.Pages};")
    fixture = (ROOT / "tools/vg_feedback_usage_fixture.cpp.in").read_text(encoding="utf-8")
    include = ROOT / "source/virtualgeometry"
    residency = include / "virtualgeometryresidency.cpp"
    with tempfile.TemporaryDirectory(prefix="vg_feedback_") as tmp:
        work = Path(tmp)
        (work / "test.cpp").write_text(fixture.replace("@COLLECT@", collect), encoding="utf-8")
        cmd = (["cl", "/nologo", "/std:c++20", "/EHsc", "/utf-8", "/O2", f"/I{include}", "test.cpp", str(residency)]
               if os.name == "nt" else [os.environ.get("CXX", "c++"), "-std=c++20", "-O2", "-I", str(include),
                                       "test.cpp", str(residency), "-o", "test.exe"])
        subprocess.run(cmd, check=True, cwd=work)
        subprocess.run([work / "test.exe"], check=True, cwd=work)


if __name__ == "__main__":
    test_vg_feedback_usage()
