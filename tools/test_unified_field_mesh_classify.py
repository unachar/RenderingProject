"""Verify the SM 6.0 field work classifier without running a GPU.

DXC=/path/to/dxc CXX=c++ python3 tools/test_unified_field_mesh_classify.py
This tests actual optimized DXIL stores for fixed inputs and compiles the
real buffer-driven kernel. CPU FieldSurface::Extract is the topology oracle.
"""

import itertools
import os
import re
import shlex
import shutil
import tempfile
from pathlib import Path

from test_unified_field_hlsl import HLSL, ROOT, UAV_STORE, run


CPU_REFERENCE = r"""
#include "rendering/field/fieldsurface.h"
#include <array>
#include <cstdio>
#include <cstdlib>

namespace F = FieldSurface;

static unsigned Triangles(const std::array<double, 8>& f)
{
    const auto lerp = [](double a, double b, double t) { return a + (b-a)*t; };
    const auto sample = [&](F::Vec3 p) {
        const double low = lerp(lerp(f[0],f[1],p.x), lerp(f[2],f[3],p.x), p.y);
        const double high = lerp(lerp(f[4],f[5],p.x), lerp(f[6],f[7],p.x), p.y);
        return lerp(low, high, p.z);
    };
    F::Mesh mesh;
    if (F::Extract({{0,0,0},{1,1,1},1,1,1}, sample, mesh) != F::Status::Ok)
        std::abort();
    return static_cast<unsigned>(mesh.indices.size() / 3);
}

int main()
{
    std::array<double, 8> f{};
    for (unsigned mask=0; mask<256; ++mask) {
        for (unsigned corner=0; corner<8; ++corner)
            f[corner] = (mask & (1u << corner)) ? -1 : 1;
        std::printf("%u %u\n", mask, Triangles(f));
    }
    // 3^8 incl. every exact-zero corner configuration.
    for (unsigned code=0; code<6561; ++code) {
        unsigned rest=code, mask=0;
        for (unsigned corner=0; corner<8; ++corner) {
            f[corner] = static_cast<int>(rest % 3) - 1;
            if (f[corner] < 0) mask |= 1u << corner;
            rest /= 3;
        }
        std::printf("%u %u\n", mask, Triangles(f));
    }
}
"""

LITERAL_HEADER = r"""
#define UNIFIED_FIELD_MESH_CLASSIFY_LIBRARY
#include "UnifiedFieldMeshClassifyCS.hlsl"
RWBuffer<uint4> Readout : register(u0);
void Emit(uint i, uint2 value) { Readout[i] = uint4(value, 0, 0); }
[numthreads(1, 1, 1)]
void LiteralMain()
{
"""

NEG, ZERO, POS, NEGZERO = (0xBF800000, 0, 0x3F800000, 0x80000000)
# Same mathematical masks with ±0, finite denormals and extreme finite values.
# Inf and NaN in any corner must invalidate the entire cell before counting.
EXTRA = [
    (ZERO,) * 8, (NEGZERO,) * 8, (POS,) * 8, (NEG,) * 8,
    (NEG,) * 7 + (NEGZERO,), (ZERO,) * 7 + (NEG,),
    (0x80000001,) + (0x00000001,) * 7,
    (0xFF7FFFFF, 0x7F7FFFFF, NEGZERO, NEG, POS, POS, POS, POS),
] + [tuple(ZERO if i == j else NEG if i % 2 else POS for i in range(8)) for j in range(8)]
NONFINITE = (0x7F800000, 0xFF800000, 0x7FC00000, 0xFFD12345)
EXTRA += [tuple(invalid if corner == i else NEG for corner in range(8))
          for i, invalid in itertools.product(range(8), NONFINITE)]
LAYOUTS = [
    ((1, 1, 1), (1, 2, 4, 8)),
    ((3, 2, 5), (30, 4, 12, 72)),
    ((64, 64, 64), (262144, 65, 4225, 274625)),
    ((1, 1, 262144), (262144, 2, 4, 1048580)),
    ((64, 64, 65), (0, 0, 0, 0)),
    ((0, 1, 1), (0, 0, 0, 0)),
    ((262145, 1, 1), (0, 0, 0, 0)),
    ((0xffffffff, 1, 1), (0, 0, 0, 0)),
    ((65536, 65536, 65536), (0, 0, 0, 0)),
]


NODE_OFFSETS = [
    ((3, 2, 5), 0, (0, 4, 12, 17)),
    ((3, 2, 5), 17, (30, 34, 42, 47)),
    ((3, 2, 5), 29, (54, 58, 66, 71)),
    ((1, 5, 1), 4, (8, 10, 20, 23)),
    ((8, 1, 2), 8, (18, 27, 36, 46)),
]

def shader_bits(values):
    return ", ".join(f"0x{v:08x}u" for v in values)


def evaluate_literals(dxc, build):
    source = build / "literal.hlsl"
    lines = [LITERAL_HEADER]
    all_values = [tuple(NEG if mask & (1 << corner) else POS for corner in range(8))
                  for mask in range(256)] + EXTRA
    for i, values in enumerate(all_values):
        lines.append(f"    const uint bits{i}[8] = {{{shader_bits(values)}}};\n"
                     f"    Emit({i}u, UnifiedFieldMeshClassifyCorners(bits{i}));\n")
    for i, (dims, _) in enumerate(LAYOUTS, start=len(all_values)):
        lines.append(f"    Readout[{i}u] = UnifiedFieldMeshLayout(uint3({', '.join(str(x)+'u' for x in dims)}));\n")
    for i, (dims, cell, _) in enumerate(NODE_OFFSETS, start=len(all_values) + len(LAYOUTS)):
        lines.append(f"    const uint3 dims{i} = uint3({', '.join(str(x)+'u' for x in dims)});\n"
                     f"    const uint4 layout{i} = UnifiedFieldMeshLayout(dims{i});\n"
                     f"    const uint base{i} = UnifiedFieldMeshCellNodeBase({cell}u, dims{i}, layout{i});\n"
                     f"    Readout[{i}u] = uint4(base{i}, base{i}+layout{i}.y, base{i}+layout{i}.z, "
                     f"base{i}+layout{i}.y+layout{i}.z+1u);\n")
    source.write_text("".join(lines) + "}\n", encoding="utf-8")
    run([dxc, "-T", "cs_6_0", "-E", "LiteralMain", "-O3", "-WX", "-Ges", "-I", HLSL,
         "-Fc", "literal.ll", "-Fo", "literal.dxil", source], build)
    stores = {}
    for i, *values in UAV_STORE.findall((build / "literal.ll").read_text(encoding="utf-8")):
        i = int(i)
        if i in stores:
            raise RuntimeError(f"Duplicate DXIL store for index {i}")
        stores[i] = tuple(int(v) & 0xffffffff for v in values)
    total = len(all_values) + len(LAYOUTS) + len(NODE_OFFSETS)
    if len(stores) != total:
        raise RuntimeError(f"DXIL did not fold all {total} expected stores")
    return stores


def main():
    dxc = shutil.which(os.environ.get("DXC", "dxc"))
    if dxc is None:
        raise SystemExit("Microsoft DXC not found; supply DXC=/path/to/dxc.")
    dxc = str(Path(dxc).resolve())
    with tempfile.TemporaryDirectory(prefix="field-mesh-classify-") as directory:
        build = Path(directory)
        run([dxc, "-T", "cs_6_0", "-E", "main", "-O3", "-WX", "-Ges", "-Fc", "main.ll",
             "-Fo", "main.dxil", HLSL / "UnifiedFieldMeshClassifyCS.hlsl"], build)
        ir = (build / "main.ll").read_text(encoding="utf-8")
        for instruction in ("bufferLoad", "bufferStore", "getDimensions", "threadId"):
            if not re.search(r"call [^\n]*@dx\.op\." + instruction, ir):
                raise RuntimeError(f"Dynamic DXIL is missing operation {instruction}")

        source = build / "reference.cpp"
        source.write_text(CPU_REFERENCE, encoding="utf-8")
        cxx = shlex.split(os.environ.get("CXX", "c++"))
        run([*cxx, "-std=c++17", "-O2", "-Wall", "-Wextra", "-Werror", "-pedantic", "-I",
             ROOT / "source", source, "-o", build / "reference"], build)
        reference = [tuple(map(int, row.split())) for row in run([build / "reference"], build).splitlines()]
        if len(reference) != 256 + 6561:
            raise RuntimeError("Missing CPU checks")
        stores = evaluate_literals(dxc, build)
        max_candidate = 0
        for mask, count in reference[:256]:
            if stores[mask] != (count, 0, 0, 0):
                raise RuntimeError(f"Nonzero mask 0x{mask:02x}: GPU candidate {stores[mask]}, CPU emitted {count}")
            max_candidate = max(max_candidate, count)
        if max_candidate != 12:
            raise RuntimeError("Unexpected six-tet allocation maximum")
        underfilled = 0
        for code, (mask, actual) in enumerate(reference[256:]):
            candidate = stores[mask][0]
            if actual > candidate:
                raise RuntimeError(f"Ternary case {code} would write beyond its reservation")
            underfilled += actual < candidate
        if not underfilled:
            raise RuntimeError("Missing true exact-zero degeneracy test")
        for i, values in enumerate(EXTRA, start=256):
            if any((v & 0x7f800000) == 0x7f800000 for v in values):
                expected = (0, 1, 0, 0)
            else:
                mask = sum((value > 0x80000000) << corner for corner, value in enumerate(values))
                expected = stores[mask]
            if stores[i] != expected:
                raise RuntimeError(f"Float corner bits {values}: {stores[i]} != {expected}")
        for i, (dims, expected) in enumerate(LAYOUTS, start=256 + len(EXTRA)):
            if stores[i] != expected:
                raise RuntimeError(f"Layout {dims}: {stores[i]} != {expected}")
        for i, (dims, cell, expected) in enumerate(NODE_OFFSETS, start=256 + len(EXTRA) + len(LAYOUTS)):
            if stores[i] != expected:
                raise RuntimeError(f"Layout {dims}, cell {cell}: node offsets {stores[i]} != {expected}")
        print(f"GPU classifier DXIL: 256 masks match CPU; 6561 ternary cases are bounded "
              f"({underfilled} need compaction); {len(EXTRA)} float-bit and "
              f"{len(LAYOUTS) + len(NODE_OFFSETS)} dimension/index checks. No GPU execution.")


if __name__ == "__main__":
    main()
