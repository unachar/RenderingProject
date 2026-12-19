"""Verify dynamic Shader Model 6.0 compile and literal compaction guards.

DXC=/path/to/dxc python3 tools/test_unified_field_mesh_compact.py
For runtime coverage against host-bound buffers, use the independent software
Vulkan test in test_unified_field_software_vulkan.cpp.
"""
import os
from pathlib import Path
import shutil
import tempfile

from test_unified_field_hlsl import HLSL, UAV_STORE, run


SHADER = HLSL / "UnifiedFieldMeshCompactCS.hlsl"
MAX_CELLS = 64 ** 3


def layout(cells, source, packed):
    return 0 < cells <= MAX_CELLS and 0 <= packed <= source <= 12 * cells


def slice_ok(copied, flags, source_open, source_close, source_total,
             packed_open, packed_close, packed_total, first):
    return (flags == 0
            and 0 <= source_open <= source_close <= source_total <= 12 * MAX_CELLS
            and 0 <= packed_open <= packed_close <= packed_total <= 12 * MAX_CELLS
            and 0 <= copied <= source_close - source_open <= 12
            and packed_close - packed_open == copied
            and (not first or (source_open == 0 and packed_open == 0)))


def literal_cases():
    for cells, source, packed in (
            (0, 0, 0), (1, 0, 0), (1, 12, 0), (1, 12, 12), (1, 1, 2),
            (1, 13, 12), (4097, 123, 23), (MAX_CELLS, 12 * MAX_CELLS, 1),
            (MAX_CELLS, 12 * MAX_CELLS + 1, 1), (MAX_CELLS + 1, 0, 0),
            (0xffffffff, 1, 1), (1, 0xffffffff, 1), (1, 12, 0xffffffff)):
        yield f"UnifiedFieldMeshCompactLayout({cells}u,{source}u,{packed}u)", layout(cells, source, packed)
    cells = []
    for width in range(14):
        for copied in range(14):
            cells.append((copied, 0, 7, 7+width, 20, 13, 13+copied, 26, False))
    cells.extend((
        (0, 0, 0, 0, 0, 0, 0, 0, True),
        (1, 0, 1, 3, 3, 0, 1, 1, True),
        (1, 0, 0, 3, 3, 1, 2, 2, True),
        (2, 0, 2, 7, 7, 1, 2, 3, False),   # destination overlap
        (1, 0, 2, 7, 7, 1, 3, 3, False),   # destination gap
        (1, 1, 2, 7, 7, 1, 2, 2, False),   # upstream error, otherwise valid
        (1, 0, 13, 12, 20, 0, 1, 1, False),
        (1, 0, 7, 9, 8, 0, 1, 1, False),
        (1, 0, 7, 9, 9, 2, 3, 2, False),
        (0, 0, 0xffffffff, 0xffffffff, 0xffffffff, 0, 0, 0, False),
        (0, 0, 0, 0, 0, 0xffffffff, 0xffffffff, 0xffffffff, False),
    ))
    for case in cells:
        count, flags, *bounds, first = case
        args = ','.join([f'uint2({count}u,{flags}u)', *[f'{v}u' for v in bounds],
                         str(first).lower()])
        yield f"UnifiedFieldMeshCompactCell({args})", slice_ok(*case)


def main():
    dxc = shutil.which(os.environ.get("DXC", "dxc"))
    if not dxc:
        raise SystemExit("Microsoft DXC not found; supply DXC=/path/to/dxc.")
    dxc = str(Path(dxc).resolve())
    cases = tuple(literal_cases())
    with tempfile.TemporaryDirectory(prefix="field-compact-") as temporary:
        build = Path(temporary)
        common = [dxc, "-T", "cs_6_0", "-O3", "-WX", "-Ges", "-I", HLSL]
        for entry, operations in {
                "ValidateCompaction": ("getDimensions", "bufferLoad", "atomicBinOp"),
                "CompactMesh": ("getDimensions", "bufferLoad", "bufferStore", "barrier", "atomicBinOp")}.items():
            run([*common, "-E", entry, "-Fc", f"{entry}.ll", "-Fo", f"{entry}.dxil", SHADER], build)
            llvm = (build / f"{entry}.ll").read_text()
            if any(f"@dx.op.{op}" not in llvm for op in operations) or "@dx.op.wave" in llvm:
                raise RuntimeError(f"{entry} lost a required operation or the non-Wave fallback")
        fixture = build / "literal.hlsl"
        fixture.write_text(r"""
#define UNIFIED_FIELD_MESH_COMPACT_LIBRARY
#include "UnifiedFieldMeshCompactCS.hlsl"
RWBuffer<uint4> Output : register(u0);
[numthreads(1,1,1)] void LiteralMain()
{
""" + "".join(f"    Output[{i}] = uint4(({expr}) ? 1u : 0u, 12u, 0u, 44u);\n"
              for i, (expr, _) in enumerate(cases)) + "}\n")
        run([*common, "-E", "LiteralMain", "-Fc", "literal.ll", "-Fo", "literal.dxil", fixture], build)
        out = UAV_STORE.findall((build / "literal.ll").read_text())
        seen = set()
        for place, observed, a, b, c in out:
            index = int(place)
            if index in seen or index >= len(cases):
                raise RuntimeError(f"Bad output index {index}")
            seen.add(index)
            expr, reference = cases[index]
            if (int(observed), a, b, c) != (int(reference), "12", "0", "44"):
                raise RuntimeError(f"{expr} expected {reference}, got {observed}")
        if len(seen) != len(cases):
            raise RuntimeError(f"Expected {len(cases)} folded outputs, got {len(seen)}")
        print(f"Compaction DXC: {len(seen)} bound/reservation checks; two dynamic scalar entries.")


if __name__ == "__main__":
    main()
