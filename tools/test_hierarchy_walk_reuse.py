"""C++20 A/B: execute both transform hierarchy walkers on the same mutations.

The full hierarchy headers (including their visit scratch) are production code.
Only DirectX/transform arithmetic and the ECS storage callbacks are substituted.
Use --sanitize for ASan+UBSan (in a traced sandbox set ASAN_OPTIONS=detect_leaks=0).
"""
import os
from pathlib import Path
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[1]
# The cumulative patch base contains the exact pre-R8 hierarchy header (blob ad437069).
base = "c1b43e0c291d6e32f1c37706b0f22e5d5dea1f00"
header = "source/ecs/hierarchytransforms.h"
before = subprocess.check_output(["git", "show", f"{base}:{header}"], cwd=root).decode("utf-8-sig")
after = (root / header).read_text(encoding="utf-8-sig")


def walker(text, name):
    return (text.replace('#include "entityhierarchy.h"', '')
            .replace('#include "transformmath.h"', '')
            .replace('namespace EntityHierarchy\n{', 'namespace ' + name
                     + '\n{\nusing EntityHierarchy::Entity; using EntityHierarchy::None;'))


with tempfile.TemporaryDirectory() as td:
    tmp = Path(td)
    (tmp / "baseline.h").write_text(walker(before, "Baseline"))
    (tmp / "candidate.h").write_text(walker(after, "Candidate"))
    flags = (["-O1", "-g", "-fno-omit-frame-pointer", "-fsanitize=address,undefined", "-fno-sanitize-recover=all"]
             if "--sanitize" in sys.argv else ["-O2"])
    cmd = [os.environ.get("CXX", "c++"), "-std=c++20", *flags, "-Wall", "-Wextra", "-Werror", "-I", td,
           "-I", str(root / "source/ecs"), "-x", "c++", str(root / "tools/hierarchy_walk_fixture.cpp.in"),
           "-o", str(tmp / "walk")]
    subprocess.run(cmd, check=True)
    subprocess.run([str(tmp / "walk")], check=True)
