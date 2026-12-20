"""Compare actual physics runtime reconciliation against the pre-change implementation.
python3 tools/test_physics_backend_mask.py [--sanitize] [--bench]
"""
from pathlib import Path
import os, subprocess, sys, tempfile

root = Path(__file__).resolve().parents[1]
path = "source/systems/physicssystem.cpp"
before = "5fbe791230360dd2e6efe982203a7267c5b7cb65"
old = subprocess.check_output(["git", "show", before + ":" + path], cwd=root).decode("utf-8-sig")
new = (root/path).read_text(encoding="utf-8-sig")

def definition(src, signature):
    start = src.index(signature)
    opening = src.index("{", start)
    depth = 1
    for i in range(opening+1, len(src)):
        depth += (src[i] == "{") - (src[i] == "}")
        if not depth:
            return src[start:i+1]
    raise ValueError(signature)

sig = "void PhysicsSystem::SynchronizeRuntimeObjects()"
shared = "\n".join(definition(new, s) for s in ["size_t EngineIndex", "void HashCombine", "void HashFloat(",
                                             "void HashFloat3(", "uint64_t GetSettingsHash"])
production = definition(new, sig) + "\n" + definition(old, sig).replace(sig, "void PhysicsSystem::Baseline()")
component = (root/"source/physics/physicscomponent.h").read_text(encoding="utf-8-sig")
cpp = (root/"tools/physics_backend_mask_fixture.cpp.in").read_text().replace("@COMPONENT@", component[component.index("enum class PhysicsEngine"):]).replace("@HASH@", shared).replace("@SYNC@", production)
with tempfile.TemporaryDirectory() as td:
    src = Path(td) / "physics.cpp"
    src.write_text(cpp)
    cmd = [os.environ.get("CXX", "g++"), "-std=c++20", "-Wall", "-Wextra", "-Werror"]
    cmd += (["-O1","-g","-fsanitize=address,undefined","-fno-omit-frame-pointer","-no-pie"]
            if "--sanitize" in sys.argv else ["-O2"])
    binary = str(Path(td)/"physics")
    subprocess.run(cmd + [str(src), "-o", binary], check=True)
    subprocess.run([binary] + (["--bench"] if "--bench" in sys.argv else []), check=True)
