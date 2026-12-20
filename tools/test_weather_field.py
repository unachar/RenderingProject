"""Build the native procedural weather regression with no renderer or third-party dependencies.
Run: python tools/test_weather_field.py [--sanitize] (a VS developer shell on Windows).
"""
import os
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def test_weather_field():
    with tempfile.TemporaryDirectory() as d:
        tmp = Path(d)
        source = ROOT / "tools/weather_field_fixture.cpp"
        if os.name == "nt":
            exe = tmp / "weather.exe"
            command = [os.environ.get("CXX", "cl"), "/nologo", "/std:c++20", "/EHsc", "/W4",
                       "/permissive-", "/O2", f"/I{ROOT / 'source'}", str(source), f"/Fe:{exe}"]
        else:
            exe = tmp / "weather"
            flags = (["-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-fno-pie", "-no-pie"]
                     if "--sanitize" in sys.argv else [])
            command = [os.environ.get("CXX", "c++"), "-std=c++20", "-Wall", "-Wextra", "-Werror", "-O2",
                       *flags, "-I", str(ROOT / "source"), str(source), "-o", str(exe)]
        subprocess.run(command, cwd=tmp, check=True)
        subprocess.run([str(exe)], cwd=tmp, check=True)


if __name__ == "__main__":
    test_weather_field()
