"""Differential UNA compiler/VM coroutine test. No graphics, Windows runtime or JIT required.
Run python3 tools/test_una_sleeping_coroutines.py [--sanitize] [--bench].
"""
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[1]
src = root / "source/scripting"
path = "source/scripting/unavm.cpp"
baseline = "c1b43e0c291d6e32f1c37706b0f22e5d5dea1f00"
reference = subprocess.check_output(["git", "show", f"{baseline}:{path}"], cwd=root).decode()
current = (root / path).read_text()


def between(s, start, end):
    return s[s.index(start):s.index(end, s.index(start))]


def update(s):
    return between(s, "bool VirtualMachine::InvokeOnUpdate", "bool VirtualMachine::InvokeOnDestroy")


# Keep the VM prologue, dispatch loop, actual script operations and return path; fail on
# any unsupported opcode. The omitted renderer/component/builtin entry points need Windows.
vm = current[current.index("static Value* GrowStack"):]
vm = (vm[:vm.index("case OpCode::PushSelf:")] +
      between(vm, "case OpCode::IntToFloat:", "case OpCode::ToBool:") +
      between(vm, "case OpCode::NegateInt:", "case OpCode::NegateVector:") +
      between(vm, "case OpCode::AddInt:", "case OpCode::AddVec:") +
      between(vm, "case OpCode::EqInt:", "case OpCode::EqHandle:") +
      between(vm, "case OpCode::Jump:", "case OpCode::CallBuiltinStatic:") +
      'default: std::fprintf(stderr, "unsupported opcode %u\\n", unsigned(inst.Op)); std::abort();\n' +
      vm[vm.rindex("            }\n        }\n\n        return true;"):])
vm = vm.rstrip()[:-1]  # already inside namespace Una in the fixture

fixture = Path(__file__).with_name("una_sleeping_coroutines_fixture.cpp.in").read_text()
helpers = between(current, "const std::string& GetStringFromPool", "void SyncTransformMutation")
functions = helpers + update(current) + update(reference).replace("::InvokeOnUpdate", "::LegacyUpdate") + vm
with tempfile.TemporaryDirectory() as d:
    tmp = Path(d)
    # Test-only counting wrapper; the storage, iterators and element type remain the real deque.
    header = (src / "unavm.h").read_text().replace("struct ScriptRuntimeInstance", """
    struct CountTasks : std::deque<SuspendedExecution> {
        inline static size_t pops = 0, requeues = 0;
        void pop_front() { ++pops; std::deque<SuspendedExecution>::pop_front(); }
        void push_back(SuspendedExecution&& e) {
            ++requeues; std::deque<SuspendedExecution>::push_back(std::move(e));
        }
    };
    struct ScriptRuntimeInstance""").replace("std::deque<SuspendedExecution> Tasks;", "CountTasks Tasks;")
    header = header.replace("static bool InvokeOnStart", """
        static bool LegacyUpdate(ScriptRuntimeInstance&, EntityID, float);
        static bool InvokeOnStart""")
    (tmp / "countedvm.h").write_text(header)
    (tmp / "ecs.h").write_text("#include <cstdint>\nusing EntityID=uint32_t; namespace Registry {struct EntityRef {};}")
    (tmp / "DirectXMath.h").write_text("#pragma once\nnamespace DirectX {struct XMFLOAT3 {float x,y,z;}; struct XMFLOAT4 {float x,y,z,w;};}")
    # Adapt the compiler stack-bound probe to Linux on the thread running this test.
    (tmp / "windows.h").write_text("""
#pragma once
#include <cstdint>
#include <cstdlib>
#include <pthread.h>
using ULONG_PTR=uintptr_t;
#define __declspec(x) __attribute__((x))
inline void GetCurrentThreadStackLimits(ULONG_PTR* low, ULONG_PTR* high) {
    pthread_attr_t a; void* stack; size_t size;
    if(pthread_getattr_np(pthread_self(),&a) || pthread_attr_getstack(&a,&stack,&size)) std::abort();
    pthread_attr_destroy(&a); *low=reinterpret_cast<uintptr_t>(stack); *high=*low+size;
}
""")
    (tmp / "intrin.h").write_text("#define _AddressOfReturnAddress() __builtin_frame_address(0)")
    # Key constants are only linked to compile the full API catalog, not used by these scripts.
    keys = sorted(set(re.findall(r"\bVK_[A-Z0-9]+", (src / "unaapi.cpp").read_text())))
    (tmp / "pch.h").write_text("#include <algorithm>\n#include <limits>\n#include <cmath>\n" +
                              "\n".join(f"#define {k} {i+1}" for i,k in enumerate(keys)))
    # Strings and arrays are portable, but must see the counting instance type.
    for name in ("unavalues.h", "unavalues.cpp"):
        (tmp / name).write_text((src / name).read_text().replace('"unavm.h"', '"countedvm.h"'))
    functions += """
std::string VirtualMachine::FormatValueToString(const ScriptRuntimeInstance&, const Value&) { std::abort(); }
"""
    (tmp / "test.cpp").write_text(fixture.replace("@PRODUCTION@", functions))
    files = [src / n for n in ("unacompiler.cpp", "unalexer.cpp", "unaapi.cpp")] + [tmp / "unavalues.cpp"]
    flags = ["-std=c++20", "-I" + str(tmp), "-I" + str(src), "-O2"]
    if "--sanitize" in sys.argv:
        flags += ["-O1", "-g1", "-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-no-pie"]
    subprocess.run([os.environ.get("CXX", "g++"), *flags, tmp/"test.cpp", *files, "-o", tmp/"test"], check=True)
    subprocess.run([tmp/"test", *(["--bench"] if "--bench" in sys.argv else [])], check=True)
