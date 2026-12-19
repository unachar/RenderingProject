"""Compile the portable FieldCore shader; compare DXIL-folded literals to C++.

Requires a local Microsoft DXC and a C++17 compiler:
  DXC=/path/to/dxc CXX=c++ python3 tools/test_unified_field_hlsl.py

The trace prints actual DXIL output constants, not GPU readback. The second
entry point compiles dynamic buffer reads and bounded writes. This script
does not download compilers, execute a GPU dispatch, or register a renderer.
"""

import math
import os
from pathlib import Path
import re
import shlex
import shutil
import struct
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[1]
HLSL = ROOT / "shader" / "hlsl"

# Independently evaluate the same inputs through the existing CPU primitives.
# High branch and degenerate cases are deliberate; invalid shader records use
# a reserved kind instead of exporting a float NaN to readback buffers.
CASES = (
    ("UnifiedFieldSphere(float3(0,0,0), 0, 1, 16)", "Sphere({}, {}, 1, 16)"),
    ("UnifiedFieldSphere(float3(1,2,3), 0, .75, 19)", "Sphere({1,2,3}, {}, .75, 19)"),
    ("UnifiedFieldSphere(float3(1,0,0), 0, 1, 3)", "Sphere({1,0,0}, {}, 1, 3)"),
    ("UnifiedFieldSphere(float3(1.0e20,0,0), 0, 1, 9)", "Sphere({1.0e20,0,0}, {}, 1, 9)"),
    ("UnifiedFieldSphere(0, 0, 0, 14)", "Sphere({}, {}, 0, 14)"),
    ("UnifiedFieldSphere(0, float3(asfloat(0x7f800000u),0,0), 1, 2)",
     "Sphere({}, {std::numeric_limits<double>::infinity(),0,0}, 1, 2)"),
    ("UnifiedFieldLeaf(boxNode, float3(.5,0,0))", "Box({.5,0,0}, {}, {1,2,3}, 27)"),
    ("UnifiedFieldLeaf(boxNode, float3(2,3,4))", "Box({2,3,4}, {}, {1,2,3}, 27)"),
    ("UnifiedFieldRoundedBox(float3(1.3,2.2,0), 0, float3(1,2,1), .25, 11)",
     "RoundedBox({1.3,2.2,0}, {}, {1,2,1}, .25, 11)"),
    ("UnifiedFieldRoundedBox(0, 0, 1, -.5, 4)", "RoundedBox({}, {}, {1,1,1}, -.5, 4)"),
    ("UnifiedFieldCapsule(float3(.25,0,0), float3(0,-1,0), float3(0,1,0), .5, 6)",
     "Capsule({.25,0,0}, {0,-1,0}, {0,1,0}, .5, 6)"),
    ("UnifiedFieldCapsule(float3(0,2,0), float3(0,-1,0), float3(0,1,0), .5, 7)",
     "Capsule({0,2,0}, {0,-1,0}, {0,1,0}, .5, 7)"),
    ("UnifiedFieldCapsule(float3(3,0,0), float3(1,0,0), float3(1,0,0), 1, 8)",
     "Capsule({3,0,0}, {1,0,0}, {1,0,0}, 1, 8)"),
    ("UnifiedFieldPlane(float3(3,2,0), float3(0,4,0), float3(0,1.0e20,0), 20)",
     "Plane({3,2,0}, {0,4,0}, {0,1.0e20,0}, 20)"),
    ("UnifiedFieldPlane(0, 0, 0, 20)", "Plane({}, {}, {}, 20)"),
    ("UnifiedFieldGyroid(float3(.25,.5,.75), 0, .75, 1.5, 21)", "Gyroid({.25,.5,.75}, {}, .75, 1.5, 21)"),
    ("UnifiedFieldCombine(UnifiedFieldSphere(0, 0, 1, 21), UnifiedFieldSphere(0, 0, 1, 23), false)",
     "Union(Sphere({}, {}, 1, 21), Sphere({}, {}, 1, 23))"),
    ("UnifiedFieldCombine(UnifiedFieldSphere(0, 0, 1, 31), UnifiedFieldSphere(0, 0, .25, 32), true)",
     "Difference(Sphere({}, {}, 1, 31), Sphere({}, {}, .25, 32))"),
    ("UnifiedFieldCombine(UnifiedFieldSphere(0, 0, 1, 41), UnifiedFieldGyroid(0, 0, .5, .25, 42), false)",
     "Union(Sphere({}, {}, 1, 41), Gyroid({}, {}, .5, .25, 42))"),
    ("UnifiedFieldCombine(UnifiedFieldSphere(0, 0, 1, 51), UnifiedFieldInvalid(), true)",
     "Difference(Sphere({}, {}, 1, 51), Sample{})"),
    ("UnifiedFieldLeaf(badNode, 0)", "Sample{}"),
)

DYNAMIC = r"""
#include "UnifiedFieldEvaluation.hlsli"
struct Query { float3 position; uint firstNode; uint nodeCount; };
StructuredBuffer<UnifiedFieldNode> Nodes : register(t0);
StructuredBuffer<Query> Queries : register(t1);
RWStructuredBuffer<UnifiedFieldSample> Results : register(u0);
cbuffer TestLimits : register(b0) { uint MaxResults; };

[numthreads(64, 1, 1)]
void EvaluateMain(uint3 dispatch : SV_DispatchThreadID)
{
    uint queries, queryStride, results, resultStride;
    Queries.GetDimensions(queries, queryStride);
    Results.GetDimensions(results, resultStride);
    if (queryStride != 20 || resultStride != 16 || dispatch.x >= min(MaxResults, min(queries, results)))
        return;
    const Query q = Queries[dispatch.x];
    Results[dispatch.x] = UnifiedFieldEvaluate(Nodes, q.firstNode, q.nodeCount, q.position);
}
"""

LITERAL_HEADER = r"""
#include "UnifiedFieldEvaluation.hlsli"
RWBuffer<uint4> LiteralOutput : register(u0);
void Emit(uint i, UnifiedFieldSample s) { LiteralOutput[i] = uint4(asuint(s.value), s.material, s.kind, s.quality); }

[numthreads(1, 1, 1)]
void LiteralMain()
{
    const UnifiedFieldNode boxNode = {float4(0,0,0,0), float4(1,2,3,0), uint4(UnifiedFieldBoxOp,27,0,0)};
    const UnifiedFieldNode badNode = {float4(0,0,0,0), float4(0,0,0,0), uint4(255,27,0,0)};
"""

CPU_HEADER = r"""
#include "rendering/field/fieldcore.h"
#include "rendering/field/fieldshapes.h"
#include <cstdio>

using namespace UnifiedField;
using namespace UnifiedField::Shapes;

static void Emit(Sample s)
{
    if (!s.IsValid())
        std::printf("0 0 4294967295 0\n");
    else
        std::printf("%.17g %u %u %u\n", s.value, s.material,
                    (unsigned)s.kind, (unsigned)s.quality);
}

int main()
{
"""

# Typed UAV emits four i32 components as one DXIL bufferStore. Parse only
# the last five immediates; the resource handle and index type are separate.
UAV_STORE = re.compile(r"@dx\.op\.bufferStore\.i32\(i32 \d+, [^,\n]+, i32 (\d+), i32 (?:undef|0), "
                       r"i32 (-?\d+), i32 (-?\d+), i32 (-?\d+), i32 (-?\d+), i8 15\)")


def run(args, directory):
    job = subprocess.run(args, cwd=directory, text=True, capture_output=True)
    if job.returncode != 0:
        raise RuntimeError(f"{shlex.join(map(str, args))}:\n{job.stdout}{job.stderr}")
    return job.stdout


def main():
    dxc = shutil.which(os.environ.get("DXC", "dxc"))
    if dxc is None:
        raise SystemExit("Microsoft DXC not found; supply DXC=/path/to/dxc.")
    # Resolve before changing cwd for compiler invocations.
    dxc = str(Path(dxc).resolve())
    cxx = shlex.split(os.environ.get("CXX", "c++"))
    with tempfile.TemporaryDirectory(prefix="field-hlsl-") as temporary:
        build = Path(temporary)
        dynamic = build / "dynamic.hlsl"
        dynamic.write_text(DYNAMIC, encoding="utf-8")
        literals = build / "literals.hlsl"
        literals.write_text(LITERAL_HEADER + "".join(f"    Emit({i}u, {gpu});\n"
                                                      for i, (gpu, _) in enumerate(CASES)) + "}\n",
                            encoding="utf-8")
        cpu = build / "literals.cpp"
        cpu.write_text(CPU_HEADER + "".join(f"    Emit({expression});\n" for _, expression in CASES) + "}\n",
                       encoding="utf-8")
        run([*cxx, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-pedantic", "-I", ROOT / "source", cpu,
             "-o", build / "cpu"], build)
        reference = [line.split() for line in run([build / "cpu"], build).splitlines()]
        common = [dxc, "-T", "cs_6_0", "-O3", "-WX", "-Ges", "-I", HLSL]
        run([*common, "-E", "EvaluateMain", "-Fc", "dynamic.ll", "-Fo", "dynamic.dxil", dynamic], build)
        dynamic_ir = (build / "dynamic.ll").read_text(encoding="utf-8")
        for name in ("@dx.op.bufferLoad", "@dx.op.bufferStore", "@dx.op.getDimensions", "@dx.op.threadId"):
            if name not in dynamic_ir:
                raise RuntimeError(f"Dynamic DXIL lost required operation {name}")
        run([*common, "-E", "LiteralMain", "-Fc", "literals.ll", "-Fo", "literals.dxil", literals], build)
        stores = UAV_STORE.findall((build / "literals.ll").read_text(encoding="utf-8"))
        if len(stores) != len(reference) or len(reference) != len(CASES):
            raise RuntimeError(f"Expected {len(CASES)} distinct folded DXIL stores, got {len(stores)}")
        found = set()
        for key, bits, material, kind, quality in stores:
            i = int(key)
            if i in found or i >= len(CASES):
                raise RuntimeError(f"Unexpected or duplicate DXIL output index {i}")
            found.add(i)
            expected_value, expected_material, expected_kind, expected_quality = reference[i]
            numeric = struct.unpack("<f", struct.pack("<I", int(bits) & 0xffffffff))[0]
            if ((int(material) & 0xffffffff, int(kind) & 0xffffffff, int(quality) & 0xffffffff) !=
               (int(expected_material), int(expected_kind), int(expected_quality)) or
               not math.isclose(numeric, float(expected_value), rel_tol=3e-6, abs_tol=2e-6)):
                raise RuntimeError(f"Case {i}: {CASES[i][0]}\n"
                                   f"DXIL: {numeric} {material} {kind} {quality}\n"
                                   f"CPU: {' '.join(reference[i])}")
        print(f"Unified Field HLSL: {len(found)} CPU/DXIL literal cases; dynamic SM 6.0 compile; no GPU execution.")


if __name__ == "__main__":
    main()
