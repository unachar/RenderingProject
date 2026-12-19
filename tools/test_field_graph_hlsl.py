"""Compile real C++-generated field shader code and compare it to CPU FieldGraph.

DXC=/path/to/dxc python3 tools/test_field_graph_hlsl.py
Uses actual optimized DXIL outputs for literal queries and compiles a shader
with dynamic position loads. It does not execute a Direct3D or Slang renderer.
"""
import math
import os
from pathlib import Path
import shlex
import shutil
import struct
import tempfile

from test_unified_field_hlsl import ROOT, HLSL, UAV_STORE, run


def main():
    dxc = shutil.which(os.environ.get("DXC", "dxc"))
    if not dxc:
        raise SystemExit("Microsoft DXC not found; supply DXC=/path/to/dxc.")
    dxc = str(Path(dxc).resolve())
    cxx = shlex.split(os.environ.get("CXX", "c++"))
    with tempfile.TemporaryDirectory(prefix="field-graph-codegen-") as temp:
        build = Path(temp)
        run([*cxx, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-pedantic", "-I", ROOT / "source",
             ROOT / "tools" / "test_field_graph_hlsl.cpp", "-o", "codegen"], build)
        refs = [line.split() for line in run([build / "codegen"], build).splitlines()]
        groups = {}
        for graph, i, x, y, z, value, material, kind, quality in refs:
            groups.setdefault(int(graph), {})[int(i)] = ((x, y, z), float(value), tuple(map(int, (material, kind, quality))))
        if len(groups) != 10 or len(refs) != 90:
            raise RuntimeError("Unexpected number of CPU oracle records")
        common = [dxc, "-T", "cs_6_0", "-O3", "-WX", "-Ges", "-I", HLSL]
        dynamic = build / "dynamic.hlsl"
        dynamic.write_text(r"""
#include "graph_8.hlsli"
StructuredBuffer<float3> Query : register(t0);
RWStructuredBuffer<UnifiedFieldSample> Result : register(u0);
[numthreads(64,1,1)] void EvaluateGenerated(uint i : SV_DispatchThreadID)
{
    Result[i] = UnifiedFieldGeneratedEvaluate(Query[i]);
}
""")
        run([*common, "-E", "EvaluateGenerated", "-Fc", "dynamic.ll", "-Fo", "dynamic.dxil", dynamic], build)
        llvm = (build / "dynamic.ll").read_text()
        for operation in ("threadId", "bufferLoad", "bufferStore"):
            if f"@dx.op.{operation}" not in llvm:
                raise RuntimeError(f"Generated entry lost {operation}")
        total, invalid, error = 0, 0, 0.0
        for graph, refs in groups.items():
            literal = build / "literal.hlsl"
            cases = [
                f"    Store({i}u, UnifiedFieldGeneratedEvaluate(asfloat(uint3("
                f"0x{x}u,0x{y}u,0x{z}u))));\n"
                for i, ((x, y, z), _, _) in refs.items()
            ]
            literal.write_text(
                f'#include "graph_{graph}.hlsli"\n' + r"""
RWBuffer<uint4> Output : register(u0);
void Store(uint i, UnifiedFieldSample s) { Output[i] = uint4(asuint(s.value),s.material,s.kind,s.quality); }
[numthreads(1,1,1)] void LiteralMain()
{
""" + "".join(cases) + "}\n")
            run([*common, "-E", "LiteralMain", "-Fc", "literal.ll", "-Fo", "literal.dxil", literal], build)
            stores = UAV_STORE.findall((build / "literal.ll").read_text())
            seen = set()
            for i, bits, material, kind, quality in stores:
                index = int(i)
                if index in seen or index not in refs:
                    raise RuntimeError(f"Program {graph}: unexpected literal index {index}")
                seen.add(index)
                _, expected, metadata = refs[index]
                approx = struct.unpack("<f", struct.pack("<I", int(bits) & 0xffffffff))[0]
                actual = tuple(int(x) & 0xffffffff for x in (material, kind, quality))
                if actual != metadata or not math.isclose(approx, expected, rel_tol=3e-6, abs_tol=3e-6):
                    raise RuntimeError(f"Program {graph} query {index}: {approx} {actual}, CPU {expected} {metadata}")
                error = max(error, abs(approx-expected))
                total += 1
                invalid += actual[1] == 0xffffffff
            if len(seen) != len(refs):
                raise RuntimeError(f"Program {graph}: missing literal results {set(refs)-seen}")
        print(f"FieldGraph HLSL: {len(groups)} generated programs, {total} CPU/DXIL comparisons "
              f"({invalid} invalid), max numeric error {error:.8g}; dynamic SM6.0 compile, no GPU execution.")


if __name__ == "__main__":
    main()
