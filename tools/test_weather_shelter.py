"""Native shelter and engine meshlet differential tests; optionally pass --sanitize on Linux."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def test_weather_shelter():
    with tempfile.TemporaryDirectory() as d:
        tmp = Path(d)
        inputs = [str(ROOT / "tools/weather_shelter_fixture.cpp"),
                  str(ROOT / "source/rendering/meshlets/meshletbuilder.cpp")]
        if os.name == "nt":
            exe = tmp / "shelter.exe"
            cmd = [os.environ.get("CXX", "cl"), "/nologo", "/std:c++20", "/EHsc", "/W4",
                   "/permissive-", "/O2", *inputs, f"/Fe:{exe}"]
        else:
            exe = tmp / "shelter"
            flags = (["-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-fno-pie", "-no-pie"]
                     if "--sanitize" in sys.argv else [])
            cmd = [os.environ.get("CXX", "c++"), "-std=c++20", "-Wall", "-Wextra", "-Werror", "-Wno-changes-meaning", "-O2",
                   *flags, *inputs, "-o", str(exe)]
        subprocess.run(cmd, cwd=tmp, check=True)
        subprocess.run([str(exe)], cwd=tmp, check=True)


if __name__ == "__main__":
    test_weather_shelter()
