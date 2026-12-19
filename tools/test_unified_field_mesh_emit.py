"""Check SM 6.0 emission and reservation validation against CPU geometry.

DXC=/path/to/dxc CXX=c++ python3 tools/test_unified_field_mesh_emit.py
Uses actual optimized DXIL stores from fixed inputs, not GPU readback.
"""

import math
import os
from pathlib import Path
import re
import shlex
import shutil
import struct
import tempfile

from test_unified_field_hlsl import HLSL, ROOT, UAV_STORE, run
from test_unified_field_mesh_classify import NEG, NEGZERO, POS, ZERO, shader_bits


SHADER = HLSL / "UnifiedFieldMeshEmitCS.hlsl"
WIDTH = 40

CPU_REFERENCE = r"""
#include "rendering/field/fieldsurface.h"
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

static double FromBits(std::uint32_t word)
{
    float value;
    static_assert(sizeof(value) == sizeof(word));
    std::memcpy(&value, &word, sizeof(value));
    return value;
}

static void Emit(const std::array<std::uint32_t, 8>& bits, FieldSurface::Vec3 origin)
{
    using namespace FieldSurface;
    std::array<double, 8> v{};
    for (unsigned i = 0; i < 8; ++i)
        v[i] = FromBits(bits[i]);
    const auto lerp = [](double a, double b, double t) { return t == 0 ? a : t == 1 ? b : a+(b-a)*t; };
    const auto sample = [&](Vec3 p) {
        p = {p.x-origin.x, p.y-origin.y, p.z-origin.z};
        const auto low = lerp(lerp(v[0],v[1],p.x), lerp(v[2],v[3],p.x), p.y);
        const auto high = lerp(lerp(v[4],v[5],p.x), lerp(v[6],v[7],p.x), p.y);
        return lerp(low, high, p.z);
    };
    Mesh mesh;
    if (Extract({origin,{origin.x+1,origin.y+1,origin.z+1},1,1,1}, sample, mesh) != Status::Ok)
    {
        std::printf("invalid\n");
        return;
    }
    std::printf("%zu", mesh.indices.size()/3);
    for (const auto vertex : mesh.indices)
    {
        const auto p = mesh.vertices[vertex].position;
        std::printf(" %.17g %.17g %.17g", p.x, p.y, p.z);
    }
    std::puts("");
}

int main()
{
"""

HLSL_LITERAL = r"""
#define UNIFIED_FIELD_MESH_EMIT_LIBRARY
#include "UnifiedFieldMeshEmitCS.hlsl"
RWBuffer<uint4> Readout : register(u0);

void RecordFace(uint slot, UnifiedFieldMeshTriangle geometry)
{
    Readout[slot] = asuint(geometry.a);
    Readout[slot+1u] = asuint(geometry.b);
    Readout[slot+2u] = asuint(geometry.c);
}

void Observe(uint slot, uint bits[8], uint3 cell)
{
    const uint2 candidate = UnifiedFieldMeshClassifyCorners(bits);
    uint written = 0u;
    if (candidate.y == 0u)
    {
        [unroll] for (uint i = 0; i < 6u; ++i)
        {
            UnifiedFieldMeshTriangle a,b;
            const uint emitted = UnifiedFieldMeshEmitTet(bits, cell, UnifiedFieldMeshTets[i], a, b);
            if (emitted >= 1u) RecordFace(slot + 1u + written*3u, a);
            if (emitted == 2u) RecordFace(slot + 4u + written*3u, b);
            written += emitted;
        }
    }
    Readout[slot] = uint4(written, candidate.x, candidate.y, 0u);
}

[numthreads(1, 1, 1)]
void LiteralMain()
{
"""

REGULAR = (0, 1, 2, 3, 4, 5, 15, 21, 26, 33, 42, 60, 85, 95, 105, 126,
           127, 128, 129, 150, 162, 170, 195, 213, 229, 240, 250, 252, 254, 255)
REGULAR_INPUT = [((3, 2, 5), tuple(NEG if i & (1 << j) else POS for j in range(8))) for i in REGULAR]
ZERO_INPUT = [
    ((0, 0, 0), (ZERO,) * 8),
    ((0, 0, 0), (NEGZERO,) * 8),
    ((0, 0, 0), (NEG,) * 7 + (NEGZERO,)),
    ((0, 0, 0), (NEG,) * 7 + (ZERO,)),
    ((0, 0, 0), (NEG, ZERO, NEG, ZERO, NEG, ZERO, NEG, ZERO)),  # full plane at +X
    ((0, 0, 0), (NEGZERO, NEG, NEGZERO, NEG, ZERO, NEG, ZERO, NEG)),
    ((0, 0, 0), (NEG, NEGZERO, POS, POS, ZERO, POS, NEG, ZERO)),
    ((0, 0, 0), (NEG, ZERO, ZERO, ZERO, ZERO, ZERO, NEG, ZERO)),
]
UNEVEN = [
    ((12, 25, 13), (0xC0800000, 0x3F000000, NEG, POS, 0xBF000000, 0x3F400000, POS, NEG)),
    ((64, 1, 128), (0x80000001, 0x00000001, 0x80000003, 0x00000004,
                    0x80000002, 0x00000002, 0x00000005, 0x80000006)),
    ((0, 0, 0), (0xFF7FFFFF, 0x7F7FFFFF) * 4),
]
# Mixing min-subnormal and ordinary floats can collapse additional faces in
# the rounded GPU lattice. Survivors must be the outward CPU subset.
COLLAPSED = [((64, 1, 128), (0x80000001, 0x00000001, 0x80000003, 0x00000004, NEG, POS, POS, NEG))]
INVALID = [((0, 0, 0), (NEG,) * 7 + (f,)) for f in (0x7F800000, 0xFF800000, 0x7FC00000)]
CASES = REGULAR_INPUT + ZERO_INPUT + UNEVEN + COLLAPSED + INVALID

RESERVATIONS = [
    ((0, 12, 12, 23, True), True),
    ((12, 11, 23, 23, False), True),
    ((23, 0, 23, 23, False), True),
    ((0, 0, 0, 0, True), True),
    ((3, 2, 5, 5, True), False),        # first is not zero
    ((12, 11, 22, 23, False), False),  # overlap in global prefix
    ((12, 11, 24, 24, False), False),  # gap in global prefix
    ((19, 12, 31, 30, False), False),  # capacity overrun
    ((0, 13, 13, 13, True), False),    # more than six tet cases permit
    ((27, 0, 27, 26, False), False),   # invalid even if no triangles
    ((0xFFFFFFFF, 2, 1, 2, False), False),  # offset+count would wrap
    ((1, 0xFFFFFFFF, 0, 2, False), False),  # count+offset would wrap
    ((0, 12, 12, 0xFFFFFFFF, True), False),
]
APPROVAL = [
    ((0, 10, 10), True), ((0, 0, 10), False), ((0, 9, 10), False),
    ((0, 11, 10), False), ((4, 10, 10), False), ((0, 0, 0), False),
]


def fmt(nums):
    return ",".join(str(n) for n in nums)


def float_value(word):
    return struct.unpack("<f", struct.pack("<I", word))[0]


def length2(v):
    return sum(x * x for x in v)


def subtract(a, b):
    return tuple(x-y for x, y in zip(a, b))


def normal(vertices):
    u, v = subtract(vertices[1], vertices[0]), subtract(vertices[2], vertices[0])
    return (u[1]*v[2]-u[2]*v[1], u[2]*v[0]-u[0]*v[2], u[0]*v[1]-u[1]*v[0])


def main():
    dxc = shutil.which(os.environ.get("DXC", "dxc"))
    if dxc is None:
        raise SystemExit("Microsoft DXC not found; supply DXC=/path/to/dxc.")
    dxc = str(Path(dxc).resolve())
    with tempfile.TemporaryDirectory(prefix="field-mesh-emit-") as directory:
        build = Path(directory)
        common = [dxc, "-T", "cs_6_0", "-O3", "-WX", "-Ges", "-I", HLSL]
        for entry, operations in (
            ("ValidateReservations", ("bufferLoad", "getDimensions", "atomicBinOp", "threadId")),
            ("EmitMesh", ("bufferLoad", "bufferStore", "getDimensions", "threadId")),
        ):
            run([*common, "-E", entry, "-Fc", entry + ".ll", "-Fo", entry + ".dxil", SHADER], build)
            ir = (build / (entry + ".ll")).read_text(encoding="utf-8")
            for op in operations:
                if not re.search(r"call [^\n]*@dx\.op\." + op, ir):
                    raise RuntimeError(f"{entry} DXIL missing {op}")
        scalar = (build / "ValidateReservations.ll").read_text(encoding="utf-8")
        if "@dx.op.wave" in scalar:
            raise RuntimeError("The default validator must support hardware without WaveOps")
        run([*common, "-E", "ValidateReservations", "-D", "UNIFIED_FIELD_MESH_VALIDATE_WAVE_OPS=1",
             "-Fc", "ValidateWave.ll", "-Fo", "ValidateWave.dxil", SHADER], build)
        wave = (build / "ValidateWave.ll").read_text(encoding="utf-8")
        if "@dx.op.wave" not in wave or "@dx.op.atomicBinOp" not in wave:
            raise RuntimeError("WaveOps validator did not compile the wave-reduced atomics")
        cpu, literal = build / "oracle.cpp", build / "literal.hlsl"
        cpu.write_text(CPU_REFERENCE + "".join(f"    Emit({{{shader_bits(bits)}}}, {{{fmt(origin)}}});\n"
                                             for origin, bits in CASES) + "}\n", encoding="utf-8")
        literal_tests = []
        for i, (origin, bits) in enumerate(CASES):
            literal_tests.append(f"    const uint bits{i}[8] = {{{shader_bits(bits)}}};\n"
                                 f"    Observe({i*WIDTH}u, bits{i}, uint3({fmt(origin)}));\n")
        guards = []
        for (offset, count, next_offset, total, first), accepted in RESERVATIONS:
            guards.append((f"UnifiedFieldMeshReservation({offset}u,{count}u,{next_offset}u,{total}u,"
                           f"{'true' if first else 'false'})", accepted))
        for (flag, successful, cells), accepted in APPROVAL:
            guards.append((f"UnifiedFieldMeshReservationsReady(uint2({flag}u,{successful}u),{cells}u)", accepted))
        guard_base = len(CASES)*WIDTH
        for i, (expr, _) in enumerate(guards, start=guard_base):
            literal_tests.append(f"    Readout[{i}u] = uint4({expr} ? 1u : 0u, 0u, 0u, 0u);\n")
        literal.write_text(HLSL_LITERAL + "".join(literal_tests) + "}\n", encoding="utf-8")
        cxx = shlex.split(os.environ.get("CXX", "c++"))
        run([*cxx, "-std=c++17", "-O2", "-Wall", "-Wextra", "-Werror", "-pedantic",
             "-I", ROOT / "source", cpu, "-o", build / "oracle"], build)
        reference = run([build / "oracle"], build).splitlines()
        if len(reference) != len(CASES):
            raise RuntimeError("Missing CPU reference records")
        run([*common, "-E", "LiteralMain", "-Fc", "literal.ll", "-Fo", "literal.dxil", literal], build)

        stores = {}
        for i, *values in UAV_STORE.findall((build / "literal.ll").read_text(encoding="utf-8")):
            key = int(i)
            if key in stores:
                raise RuntimeError(f"Duplicate write to literal slot {key}")
            stores[key] = tuple(int(v) & 0xffffffff for v in values)
        max_error, emitted_total, underfilled, float_collapse = 0., 0, 0, 0
        for i, record in enumerate(reference):
            base = i*WIDTH
            count, candidate, flags, unused = stores.pop(base)
            if record == "invalid":
                if (count, candidate, flags, unused) != (0, 0, 1, 0):
                    raise RuntimeError(f"Case {i} should be invalid")
                continue
            values = record.split()
            expected_count = int(values[0])
            allow_collapse = CASES[i] in COLLAPSED
            if ((count != expected_count and not (allow_collapse and 0 < count < expected_count))
                or count > candidate or candidate > 12 or flags or unused):
                raise RuntimeError(f"Case {i}: CPU count {values[0]}, DXIL {(count, candidate, flags, unused)}")
            float_collapse += expected_count - count
            underfilled += count < candidate
            emitted_total += count
            cpu_xyz = [tuple(map(float, values[k:k+3])) for k in range(1, len(values), 3)]
            gpu_xyz = []
            for vertex in range(count * 3):
                xyz = tuple(float_value(v) for v in stores.pop(base + 1 + vertex))
                if xyz[3] != 1 or not all(map(math.isfinite, xyz)):
                    raise RuntimeError(f"Case {i}, vertex {vertex}: nonfinite or invalid w {xyz}")
                gpu_xyz.append(xyz[:3])
            cursor = 0
            for j in range(0, len(gpu_xyz), 3):
                gpu = gpu_xyz[j:j+3]
                ng = normal(gpu)
                if length2(ng) == 0:
                    raise RuntimeError(f"Case {i}, triangle {j//3} is degenerate")
                while cursor < len(cpu_xyz):
                    cpu = cpu_xyz[cursor:cursor+3]
                    cursor += 3
                    error = max(abs(v-e) for p,q in zip(gpu,cpu) for v,e in zip(p,q))
                    nc = normal(cpu)
                    if error <= 2e-5 and sum(g*c for g,c in zip(ng,nc)) > 0:
                        max_error = max(max_error, error)
                        break
                    if not allow_collapse:
                        raise RuntimeError(f"Case {i}, triangle {j//3}: CPU {cpu}, DXIL {gpu}")
                else:
                    raise RuntimeError(f"Case {i}, triangle {j//3} has no oriented CPU match")
        for i, (expr, accepted) in enumerate(guards, start=guard_base):
            if stores.pop(i) != (int(accepted), 0, 0, 0):
                raise RuntimeError(f"Wrong reservation validation for {expr}")
        if stores or not underfilled or emitted_total == 0:
            raise RuntimeError("Unexpected buffer stores or missing real degeneracies")
        print(f"GPU emitter DXIL: {len(CASES)} cells, {emitted_total} triangles; "
              f"max vertex error {max_error:.3g}, {underfilled} underfilled reservations, "
              f"{float_collapse} extra float degenerates discarded, {len(guards)} guard checks; scalar + WaveOps DXIL. No GPU execution.")


if __name__ == "__main__":
    main()
