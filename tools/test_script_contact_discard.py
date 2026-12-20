"""Exercise production physics collection and script dispatch without a Windows backend or VM.
python3 tools/test_script_contact_discard.py [--sanitize] [--bench]
"""
from pathlib import Path
import os, subprocess, sys, tempfile

root = Path(__file__).resolve().parents[1]
base = "c1b43e0c291d6e32f1c37706b0f22e5d5dea1f00"
def source(path, old=False):
    return (subprocess.check_output(["git", "show", base + ":" + path], cwd=root).decode("utf-8-sig")
            if old else (root / path).read_text(encoding="utf-8-sig"))

def body(src, signature):
    a = src.index(signature)
    opening = src.index("{", a)
    depth = 1
    for i in range(opening + 1, len(src)):
        depth += (src[i] == "{") - (src[i] == "}")
        if depth == 0:
            return src[a:i+1]
    raise ValueError(signature)

physics = source("source/systems/physicssystem.cpp")
ph = source("source/systems/physicssystem.h")
scriptpath = "source/systems/scriptsystem.cpp"
script, oldscript = source(scriptpath), source(scriptpath, True)
declarations = (body(source("source/physics/physicsbackend.h"), "struct PhysicsContact\n") + ";\n"
                + body(ph, "enum class PhysicsContactPhase") + ";\n"
                + body(ph, "struct PhysicsContactEvent") + ";\n"
                + "namespace Una {" + body(source("source/scripting/unacompiler.h"),
                                           "enum class ContactCallback") + ";}\n")
production = (body(physics, "EntityID EntityFromBodyUserData") +
              body(physics, "void PhysicsSystem::CollectContactEvents()") +
              body(physics, "void PhysicsSystem::TakeContactEvents") +
              body(script, "std::shared_ptr<Una::ScriptRuntimeInstance> FindCallbackReadyRuntime") +
              body(script, "Una::ContactCallback ToContactCallback") +
              body(script, "void ScriptSystem::DispatchContactEvents()") +
              body(oldscript, "void ScriptSystem::DispatchContactEvents()").replace(
                  "void ScriptSystem::DispatchContactEvents()", "void ScriptSystem::LegacyDispatch()"))
fixture = (root / "tools/script_contact_discard_fixture.cpp.in").read_text(encoding="utf-8")
cpp = fixture.replace("@DECLARATIONS@", declarations).replace("@PRODUCTION@", production).replace(
    "@DISCARD@", body(ph, "void DiscardContactEvents()") if "void DiscardContactEvents()" in ph else "")
with tempfile.TemporaryDirectory() as tmp:
    test = Path(tmp) / "test.cpp"
    test.write_text(cpp, encoding="utf-8")
    cmd = [os.environ.get("CXX", "g++"), "-std=c++20", "-Wall", "-Wextra", "-Werror"]
    cmd += (["-O1", "-g", "-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-no-pie"]
            if "--sanitize" in sys.argv else ["-O2"])
    subprocess.run(cmd + [str(test), "-o", tmp + "/test"], check=True)
    subprocess.run([tmp + "/test"] + (["--bench"] if "--bench" in sys.argv else []), check=True)
