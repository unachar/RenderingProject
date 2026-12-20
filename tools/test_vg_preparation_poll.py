"""Exercise the production VG preparation poll; only the asynchronous worker body is replaced."""
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def test_vg_preparation_poll():
    source = (ROOT / "source/virtualgeometry/virtualgeometryresources.cpp").read_text(encoding="utf-8-sig")
    begin = source.index("        void PollPreparation()")
    end = source.index("\n    }\n", begin)
    poll = source[begin:end]
    start_worker = poll.index("                auto asset = pending.Owner;")
    end_worker = poll.index("                ++running;", start_worker)
    poll = poll[:start_worker] + "                Launch(id, pending);\n" + poll[end_worker:]
    fixture = (ROOT / "tools/vg_preparation_poll_fixture.cpp.in").read_text(encoding="utf-8")
    with tempfile.TemporaryDirectory(prefix="vg_poll_") as tmp:
        path = Path(tmp)
        (path / "fixture.cpp").write_text(fixture.replace("@POLL@", poll), encoding="utf-8")
        command = (["cl", "/nologo", "/std:c++17", "/EHsc", "/utf-8", "fixture.cpp"] if os.name == "nt" else
                   [os.environ.get("CXX", "c++"), "-std=c++17", "fixture.cpp", "-o", "fixture.exe"])
        subprocess.run(command, cwd=path, check=True)
        subprocess.run([path / "fixture.exe"], cwd=path, check=True)


if __name__ == "__main__":
    test_vg_preparation_poll()
