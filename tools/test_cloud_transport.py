"""Compare cloud diffuse transport to solid-angle moments of the single-scatter phase (DXC)."""

import math
import os
from pathlib import Path
import re
import struct
import subprocess
import tempfile

from test_cloud_phase import SHADERS, hg, optics, quadrature


def phase_moment(diameter, g):
    """Integrate the intrinsic phase; source-disc convolution isn't part of the medium."""
    if diameter:
        peak, body, alpha, body_weight = optics(diameter)

        def phase(mu):
            draine = hg(mu, body) * (1 + alpha * mu * mu) / (1 + alpha * (1 + 2 * body**2) / 3)
            return (1 - body_weight) * hg(mu, peak) + body_weight * draine
    else:
        back = -.25 * max(0, min(1, g / .85))

        def phase(mu):
            return .75 * hg(mu, g) + .25 * hg(mu, back)

    # Resolve the narrowest measured droplet peak, including the near-forward solid angle.
    edges = [0, .0005, .001, .002, .004, .008, .016, .032, .064, .128, .256, .5, .9,
             1.5, 2.2, 2.7, 2.95, 3.05, math.pi]
    energy = moment = 0
    for left, right in zip(edges, edges[1:]):
        for angle, weight in quadrature(left, right):
            mu = math.cos(angle)
            mass = 2 * math.pi * math.sin(angle) * phase(mu) * weight
            energy += mass
            moment += mass * mu
    assert abs(energy - 1) < 2e-7, (diameter, g, energy)
    return moment


def test_cloud_transport():
    cases = [(0, g) for g in (-.9, -.3, 0, .3, .65, .9)]
    cases += [(d, g) for d in (5, 10, 20, 35, 50) for g in (-.9, .65, .9)]
    # Keep the real march wiring in the regression, not just a detached helper.
    common = (SHADERS / "CloudCommon.hlsli").read_text(encoding="utf-8-sig")
    assert re.search(r"const\s+float\s+diffuseG\s*=\s*CloudTransportAsymmetry\(\)", common)
    medium = (SHADERS / "CloudMedium.hlsli").read_text(encoding="utf-8-sig")
    for name in ("CloudSimulation", "CloudOptics", "CloudLighting"):
        medium = f"static float4 {name};\n" + medium.replace(f"float4 {name};", f"float4 Unused{name};")
    lines = ['#include "CloudCommon.hlsli"', 'RWStructuredBuffer<uint4> Out : register(u0);',
             '[numthreads(1,1,1)] void main() {']
    for i, (d, g) in enumerate(cases):
        lines += ["{", f"CloudSimulation.w={int(bool(d))}; CloudLighting.x={g};",
                  f"CloudOptics=float4{optics(d or 5)};", "float mean=CloudTransportAsymmetry();",
                  f"Out[{i}] = asuint(float4(mean, CloudDiffuseTransmittance(10,mean), "
                  "CloudLightScattering(0.25,0,mean,1), CloudLightScattering(0.25,1,mean,0)));", "}"]
    with tempfile.TemporaryDirectory() as folder:
        tmp = Path(folder)
        (tmp / "CloudMedium.hlsli").write_text(medium, encoding="utf-8")
        (tmp / "CloudCommon.hlsli").write_text(common, encoding="utf-8")
        (tmp / "probe.hlsl").write_text("\n".join(lines + ["}"]), encoding="utf-8")
        subprocess.run([os.environ.get("DXC", "dxc"), "-T", "cs_6_0", "-E", "main", "-O3", "-WX", "-HV", "2021",
                        "-I", SHADERS, "-Fo", tmp / "probe.dxil", "-Fc", tmp / "probe.ll", tmp / "probe.hlsl"],
                       check=True)
        asm = (tmp / "probe.ll").read_text(encoding="utf-8")
    rows = re.findall(r"@dx.op.bufferStore.i32\(.*?i32 (\d+), i32 0, (.*?), i8 15\)", asm)
    assert sorted(int(i) for i, _ in rows) == list(range(len(cases)))
    errors = []
    for index, fields in rows:
        d, g = cases[int(index)]
        words = [int(value) & 0xffffffff for value in re.findall(r"i32 (-?\d+)", fields)]
        mean, transmission, no_depth, no_multiple = struct.unpack("4f", struct.pack("4I", *words))
        ref = phase_moment(d, g)
        errors.append(abs(ref - mean))
        assert abs(ref - mean) < 2e-6 and abs(transmission - 1/(1 + 7.5*(1-ref))) < 2e-6, (d, g)
        assert no_depth == .25 and abs(no_multiple - .25/math.e) < 1e-7
    print(f"{len(cases)} phase/flux cases passed; worst |first moment error| = {max(errors):.3g}")


if __name__ == "__main__":
    test_cloud_transport()
