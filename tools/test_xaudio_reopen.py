"""Exercise the real WAV player without a device. Optionally compare an old header's full trace."""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import tempfile


def run_fixture(reference_header=None):
    root = Path(__file__).resolve().parents[1]
    compiler = os.environ.get("CXX") or ("cl" if shutil.which("cl") else "c++")
    with tempfile.TemporaryDirectory() as tmp:
        work = Path(tmp)

        def build(folder, header_dir):
            folder.mkdir()
            exe = folder / "check.exe"
            inc = [root / "tools/test_support/xaudio", header_dir]
            link_args = []
            if Path(compiler).stem.lower() == "cl":
                link_args = ["/link", "/NODEFAULTLIB:xaudio2.lib"]
                args = ["/nologo", "/std:c++17", "/O2", "/EHsc", *["/I" + str(p) for p in inc], "/Fe:" + str(exe)]
            else:
                args = ["-std=c++17", "-O2", *["-I" + str(p) for p in inc], "-o", str(exe)]
            subprocess.run([compiler, *args, str(root / "tools/xaudio_reopen_test.cpp"), *link_args],
                           cwd=folder, check=True, timeout=60)
            return exe

        target = build(work / "target", root / "source/audio")
        subprocess.run([target], cwd=target.parent, check=True, timeout=60)
        if reference_header:
            refdir = work / "headers"
            refdir.mkdir()
            shutil.copyfile(reference_header, refdir / "xaudiomusicplayer.h")
            reference = build(work / "ref", refdir)
            for exe in (reference, target):
                subprocess.run([exe, "--trace"], cwd=exe.parent, check=True, timeout=60)
            before = (reference.parent / "reopen.trace").read_bytes()
            assert before == (target.parent / "reopen.trace").read_bytes()
            print(f"2,048 mixed frame sequences: {len(before):,} trace bytes agree (including raw queued PCM).")


def test_xaudio_reopen():
    run_fixture()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--reference-header", type=Path)
    run_fixture(parser.parse_args().reference_header)
