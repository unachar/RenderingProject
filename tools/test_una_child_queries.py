"""Exercise actual UNA child dispatch and services against the pre-change implementation.
Run: python3 tools/test_una_child_queries.py [--sanitize] [--bench]
"""
import os
from pathlib import Path
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[1]
base = "c1b43e0c291d6e32f1c37706b0f22e5d5dea1f00"

def read(path, old):
    if old:
        return subprocess.check_output(["git", "show", f"{base}:{path}"], cwd=root).decode("utf-8-sig")
    return (root / path).read_text(encoding="utf-8-sig")

def body(text, sig):
    start = text.index(sig)
    opening = text.index("{", start)
    depth = 1
    for i in range(opening + 1, len(text)):
        depth += (text[i] == "{") - (text[i] == "}")
        if not depth:
            return text[start:i + 1]
    raise ValueError(sig)

def production(old):
    src = read("source/scripting/unagameservices.cpp", old)
    vm = read("source/scripting/unavm.cpp", old)
    block = src[src.index("std::vector<EntityID> GetChildren(EntityID"):src.index("// Physics\n", src.index("std::vector<EntityID> GetChildren(EntityID"))]
    if "void ForEachDirectChild(" in src:
        a = src.index("template <typename Visitor>")  # file-local enumeration walker
        block = src[a:src.index("std::vector<EntityID> GetChildren(EntityID")] + block
    cases = vm[vm.index("case BuiltinMethodId::Entity_GetChildCount:"):vm.index("case BuiltinMethodId::Entity_Destroy:", vm.index("case BuiltinMethodId::Entity_GetChildCount:"))]
    dispatch = """
    int64_t Dispatch(BuiltinMethodId op, EntityID id, int arg, const std::string& name) {
        Value receiver = Value::MakeEntity(id), stack[1]{}, ret{};
        int argBase=0; bool hasRet=false; stack[0].IntValue=arg;
        const auto& instance=name;
        switch(op) { %s }
        assert(hasRet);
        return op==BuiltinMethodId::Entity_GetChildCount ? static_cast<int64_t>(ret.IntValue) : ret.EntityValue;
    }
    """ % cases
    return "namespace GameServices {\n" + block + "\n}\n" + dispatch

scene = read("source/ecs/scenehierarchy.h", False)
common = "\n".join(body(scene, sig) for sig in ("inline bool HasTransform(", "inline EntityID Parent(", "inline std::vector<EntityID> Entities()"))
f = (root / "tools/una_child_queries_fixture.cpp.in").read_text()
f = f.replace("@SCENE@", common).replace("@OLD@", production(True)).replace("@NEW@", production(False))
with tempfile.TemporaryDirectory() as tmp:
    path = Path(tmp) / "test.cpp"
    path.write_text(f)
    args = [os.getenv("CXX", "g++"), "-std=c++20", "-Wall", "-Wextra", "-Werror"]
    args += (["-O1", "-g", "-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-no-pie"] if "--sanitize" in sys.argv else ["-O2"])
    subprocess.run(args + [str(path), "-o", tmp + "/test"], check=True)
    subprocess.run([tmp + "/test"] + (["bench"] if "--bench" in sys.argv else []), check=True,
                   env={**os.environ, "ASAN_OPTIONS": "detect_leaks=0"})
