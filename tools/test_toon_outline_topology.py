"""Compare actual four-mode static/skinned import topology with its pinned pre-sharing builder."""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
p = argparse.ArgumentParser()
p.add_argument("--baseline", action="store_true", help="exercise the original four independent builds")
p.add_argument("--sanitize", action="store_true")
p.add_argument("--reference-header", type=Path, help="pre-R14 toonoutlinebuilder.h for exported/shallow trees")
args = p.parse_args()
with tempfile.TemporaryDirectory() as folder:
    tmp = Path(folder)
    # main.h supplies PCH names and XMFLOAT3 on Windows; no D3D methods are used by the builder.
    (tmp / "main.h").write_text("""#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <unordered_map>
#include <vector>
using namespace std;
struct XMFLOAT3 {float x,y,z;};
""")
    header = "source/models/toonoutlinebuilder.h"
    (tmp / "toonoutlinemode.h").write_bytes((root / "source/models/toonoutlinemode.h").read_bytes())
    (tmp / "current.h").write_bytes((root / header).read_bytes())
    old = (args.reference_header.read_bytes() if args.reference_header else
           subprocess.check_output(["git", "cat-file", "blob", "d6d5a3366f96bb11a0cb56edeb83d96b5b3f3166"], cwd=root))
    (tmp / "legacy.h").write_bytes(old.replace(b"#pragma once", b"// oracle header", 1))
    binary = tmp / "test"
    flags = (["-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-no-pie", "-O1"]
             if args.sanitize else ["-O2"])
    if args.baseline:
        flags += ["-DTEST_BASELINE"]
    subprocess.run([os.environ.get("CXX", "c++"), "-std=c++20", *flags, "-I", str(tmp),
                    str(root / "tools/toon_outline_topology_fixture.cpp"), "-o", str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
