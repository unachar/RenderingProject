"""DXC shader compilation/constant-fold parity against the engine CPU optics.

This exercises both static and runtime-input DXIL paths. It does not dispatch
DXIL, measure GPU performance or validate hardware denormal handling.
"""
import math
import os
from pathlib import Path
import random
import re
import struct
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SHADERS = ROOT / "shader/hlsl"
DXC = os.environ.get("DXC", "dxc")

CPU_PROBE = r"""
#include "source/rendering/field/volumeoptics.h"
#include <cstdio>
#include <vector>
int main()
{
    unsigned count;
    double bg;
    while (std::scanf("%u %lf", &count, &bg) == 2)
    {
        std::vector<VolumeOptics::Segment> ray(count);
        for (auto& s : ray)
            if (std::scanf("%lf %lf %lf %lf %lf %lf %lf %lf", &s.lengthMetres, &s.absorptionPerMetre,
                           &s.scatteringPerMetre, &s.emissionPerMetre, &s.incident, &s.lightThroughput,
                           &s.cosTheta, &s.asymmetry) != 8)
                return 1;
        VolumeOptics::Result r;
        const auto status = VolumeOptics::Integrate(ray.data(), ray.size(), bg, r);
        std::printf("%d %.17g %.17g %.17g\n", status == VolumeOptics::Status::Ok,
                    r.transmittance, r.mediumRadiance, r.radiance);
    }
}
"""


def f32(x):
    return struct.unpack("<f", struct.pack("<f", x))[0]


def literal(x):
    return f"{x:.18e}f"


def fixtures():
    for g in (-.999, -.95, -.6, 0, .4, .9, .999):
        for mu in (-1, -.9999, -.8, 0, .67, .9999, 1):
            yield 4., [(3, .1, .25, .4, 9, .5, mu, g)]
    for tau in (0, 1e-12, 1e-7, .0001, .025, .124999, .125, .125001, .4, 1., 6., 40., 70., 110.):
        length = 1.1
        yield 0., [(length, tau / length, 0, .7, 0, 1, 0, 0)]
        yield 0., [(length, 0, tau / length, 0, 6., .8, .55, -.3)]
    # Dim background, clear path, smoke, absorption-only, and bright emitters
    # after huge optical depth. No opaque-segment early-out is justified.
    yield 5., []
    yield 1., [(1., 110., 0., 0., 0., 0., 0., 0.), (1., 0., 0., 1e35, 0., 0., 0., 0.)]
    yield 1e35, [(1., 150., 0., 0., 0., 0., 0., 0.)]
    yield 10., [(0., 3., 5., 4., 9., 1., .9, .8)]
    yield 1., [(1., 0., 0., 1e6, 0., 0., 0., 0.)]
    yield 1., [(1., .0625, .0625, .4, 4., 1., .3, .6)] + [(1., 1e-8, 0., .2, 0., 1., 0., 0.)] * 32
    yield 1., [(1., -.1, 0., 0., 0., 1., 0., 0.)]
    yield 1., [(1., 0., 0., 0., 0., -1., 0., 0.)]
    yield 1., [(1., 0., 0., 0., 0., 1., 0., 1.)]
    rnd = random.Random(17527)
    for _ in range(64):
        ray = [
            (10 ** rnd.uniform(-4, 1), 10 ** rnd.uniform(-3.5, .5), 10 ** rnd.uniform(-3.5, .5),
             10 ** rnd.uniform(-3, 2), 10 ** rnd.uniform(-2, 1), rnd.random(),
             rnd.uniform(-1, 1), rnd.uniform(-.97, .97))
            for _ in range(rnd.randint(0, 9))
        ]
        yield rnd.uniform(0, 4), ray


# Expose a true runtime-input entry as a compile smoke test.
DYNAMIC = r"""
#include "UnifiedFieldVolume.hlsli"
StructuredBuffer<UnifiedFieldVolumeSegment> Segments;
cbuffer ProbeControls { uint Count; float Background; };
RWStructuredBuffer<float4> Output;

[numthreads(1,1,1)]
void main()
{
    UnifiedFieldVolumeState state = UnifiedFieldVolumeBegin();
    bool ok = Count <= UnifiedFieldVolumeMaxSegments;
    [loop] for(uint i = 0; ok && i < Count; ++i)
        ok = UnifiedFieldVolumeAppend(state, Segments[i]);
    float3 result = 0;
    ok = ok && UnifiedFieldVolumeFinish(state, Background, result);
    Output[0] = float4(result, ok ? 1.f : 0.f);
}
"""


def compile_shader(directory, stem, content, target="cs_6_0", strict=True):
    path = directory / f"{stem}.hlsl"
    listing = directory / f"{stem}.ll"
    path.write_text(content, encoding="utf-8")
    cmd = [DXC, "-E", "main", "-HV", "2021", "-T", target, "-O3", "-WX"]
    if strict:
        cmd.append("-Gis")
    subprocess.run(cmd + ["-I", str(SHADERS), "-Fo", str(directory / f"{stem}.dxil"),
                          "-Fc", str(listing), str(path)], check=True)
    return listing.read_text(encoding="utf-8")


def check():
    cases = [(f32(bg), [tuple(map(f32, s)) for s in ray]) for bg, ray in fixtures()]
    with tempfile.TemporaryDirectory(prefix="field-volume-shader-") as work:
        directory = Path(work)
        compile_shader(directory, "dynamic", DYNAMIC)
        compile_shader(directory, "dynamic_default_math", DYNAMIC, target="cs_6_6", strict=False)
        executable = directory / "volume_reference"
        subprocess.run([os.environ.get("CXX", "c++"), "-std=c++17", "-O2", "-I", str(ROOT),
                        "-x", "c++", "-", "-o", str(executable)], input=CPU_PROBE, text=True, check=True)
        data = "".join(f"{len(ray)} {bg:.17g}\n" + "".join(" ".join(f"{x:.17g}" for x in s) + "\n" for s in ray)
                       for bg, ray in cases)
        raw_refs = subprocess.check_output([str(executable)], input=data, text=True).splitlines()
        assert len(raw_refs) == len(cases)
        probe = ['#include "UnifiedFieldVolume.hlsli"', 'RWStructuredBuffer<uint4> Output;',
                 '[numthreads(1,1,1)] void main() {']
        for i, (bg, ray) in enumerate(cases):
            probe.append('{ UnifiedFieldVolumeState s = UnifiedFieldVolumeBegin(); bool ok = true;')
            for seg in ray:
                init = ", ".join(map(literal, seg))
                probe.append(f"{{ UnifiedFieldVolumeSegment segment = {{{init}}}; ok = ok && UnifiedFieldVolumeAppend(s, segment); }}")
            probe.append(f"float3 result = 0.f; ok = ok && UnifiedFieldVolumeFinish(s, {literal(bg)}, result);")
            probe.append(f"Output[{i}] = uint4(asuint(result), ok ? 1u : 0u); }}")
        # Probe the hard bound without unrolling thousands of dummy segments;
        # seed a state as if exactly the allowed number had been accumulated.
        probe.append("{ UnifiedFieldVolumeState s = UnifiedFieldVolumeBegin(); "
                     "s.segments = UnifiedFieldVolumeMaxSegments; UnifiedFieldVolumeSegment segment = (UnifiedFieldVolumeSegment)0;"
                     "float3 result = 0.f;"
                     "bool ok = UnifiedFieldVolumeAppend(s, segment);"
                     f"Output[{len(cases)}] = uint4(asuint(result), ok ? 1u : 0u); }}")
        raw_refs.append("0 1 0 0")
        # Non-finite input and finite input whose float-only intermediate
        # overflows must report failure without clamping or a successful result.
        overflow_cases = (
            ("segment.lengthMetres = 2.f; segment.absorptionPerMetre = 3.e38f;", "1.f"),
            ("segment.lengthMetres = 2.f; segment.emissionPerMetre = 3.e38f;", "1.f"),
            ("segment.lengthMetres = 1.f; segment.emissionPerMetre = asfloat(0x7f800000u);", "1.f"),
            ("segment.lengthMetres = 1.f; segment.lightThroughput = asfloat(0x7fc00000u);", "1.f"),
            ("segment.lengthMetres = 1.f;", "asfloat(0x7f800000u)"),
        )
        for assignment, background in overflow_cases:
            index = len(raw_refs)
            probe.append("{ UnifiedFieldVolumeState s = UnifiedFieldVolumeBegin(); "
                         "UnifiedFieldVolumeSegment segment = (UnifiedFieldVolumeSegment)0;"
                         f"{assignment} float3 result = 0.f; "
                         "bool ok = UnifiedFieldVolumeAppend(s, segment); "
                         f"ok = ok && UnifiedFieldVolumeFinish(s, {background}, result); "
                         f"Output[{index}] = uint4(asuint(result), ok ? 1u : 0u); }}")
            raw_refs.append("0 0 0 0")
        probe.append("}")
        for strict in (True, False):
            listing = compile_shader(directory, "static" if strict else "static_default_math", "\n".join(probe),
                                     target="cs_6_0", strict=strict)
            stores = re.findall(r"@dx.op.bufferStore.i32\(.*?i32 (\d+), i32 0, (.*?), i8 15\)", listing)
            assert sorted(int(i) for i, _ in stores) == list(range(len(raw_refs))), "Incomplete DXIL folding"
            errors = [0.0] * 3
            for raw_index, fields in stores:
                index = int(raw_index)
                ints = [int(v) & 0xffffffff for v in re.findall(r"i32 (\S+?)(?:,|$)", fields)]
                t, source, total = struct.unpack("<3f", struct.pack("<3I", *ints[:3]))
                expected = raw_refs[index].split()
                assert ints[3] == int(expected[0]), (index, ints[3], expected)
                if ints[3]:
                    for channel, (a, b) in enumerate(zip((t, source, total), map(float, expected[1:]))):
                        assert math.isclose(a, b, rel_tol=1e-4, abs_tol=1.5e-38), (index, channel, a, b)
                        if abs(b) > 1e-37:
                            errors[channel] = max(errors[channel], abs(a - b) / abs(b))
            print(f"field_volume_shader: {len(cases)} CPU/DXIL cases + {len(raw_refs) - len(cases)} shader range checks; strict={strict}; max rel T/S/L {errors}")


if __name__ == "__main__":
    check()
