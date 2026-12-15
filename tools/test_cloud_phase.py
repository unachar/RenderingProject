"""Check the HLSL cloud phase against a spherical-disc integral. Set DXC or add dxc to PATH."""

import math
import os
from pathlib import Path
import re
import struct
import subprocess
import tempfile

SHADERS = Path(__file__).resolve().parents[1] / "shader/hlsl"
RADIUS = .00465
# Eight-point Gauss-Legendre on [lo, hi]. Sample tightly around the sun and the backscatter peak.
GL = ((.18343464249565, .36268378337836), (.52553240991633, .31370664587789),
      (.79666647741363, .22238103445337), (.96028985649754, .10122853629038))


def quadrature(lo, hi):
    for x, w in GL:
        for sign in (-1, 1):
            yield (lo + hi + sign * x * (hi - lo)) / 2, w * (hi - lo) / 2


def hg(mu, g):
    return (1 - g*g) / (4*math.pi * (1 + g*g - 2*g*mu)**1.5)


def optics(d):
    # CloudRenderer::MiePhaseParameters, micrometers. Feed the same FP32 values to both sides.
    values = (math.exp(-.0990567 / (d - 1.67154)), math.exp(-2.20679 / (d + 3.91029) - .428934),
              math.exp(3.62489 - 8.29288 / (d + 5.52825)), math.exp(-.599085 / (d - .641583) - .665888))
    return struct.unpack("4f", struct.pack("4f", *values))


def reference(theta, diameter, phase_g):
    mu = math.cos(theta)
    if not diameter:
        # Artist-defined dual HG: negative G deliberately keeps the secondary lobe isotropic.
        other = -.25 * max(0, min(1, phase_g / .85))
        return .75 * hg(mu, phase_g) + .25 * hg(mu, other)
    g, h, alpha, weight = optics(diameter)
    # Independent 2-D integration with uniform solid angle, not the shader's boundary quadrature.
    area = 1 - math.cos(RADIUS)
    peak = 0
    for c, w in quadrature(1 - area, 1):
        s = math.sin(theta) * math.sqrt(1 - c*c)
        peak += w * sum(hg(mu*c + s*math.cos((j + .5)*math.pi/24), g) for j in range(24)) / (24*area)
    body = hg(mu, h) * (1 + alpha * mu*mu) / (1 + alpha * (1 + 2*h*h) / 3)
    return (1 - weight)*peak + weight*body


def evaluate(angles, cases):
    # Shadow just the three cbuffer inputs with per-case constants so DXC folds the production code.
    medium = (SHADERS / "CloudMedium.hlsli").read_text(encoding="utf-8-sig")
    for name in ("CloudSimulation", "CloudOptics", "CloudLighting"):
        medium = f"static float4 {name};\n" + medium.replace(f"float4 {name};", f"float4 Unused{name};")
    lines = ['#include "CloudCommon.hlsli"', """
RWStructuredBuffer<uint4> Results : register(u0);
uint4 measure(float3 ray)
{
    float p = CloudDiscPhase(ray, float3(0,0,1));
    float3 hdr = p * float3(3, 20, 80);
    float4 target = CloudTargetColor(float4(hdr, 0.375));
    return asuint(float4(target.a == 0.375 ? p : 0, target.rgb));
}
[numthreads(1,1,1)] void main() {
"""]
    index = 0
    for diameter, g in cases:
        lines.append(f"CloudSimulation.w={int(bool(diameter))}; CloudLighting.x={g};")
        lines.append(f"CloudOptics=float4{optics(diameter or 5)};")
        for angle, _ in angles:
            lines.append(f"Results[{index}]=measure(float3({math.sin(angle)},0,{math.cos(angle)}));")
            index += 1
    with tempfile.TemporaryDirectory() as folder:
        tmp = Path(folder)
        (tmp / "CloudMedium.hlsli").write_text(medium, encoding="utf-8")
        (tmp / "CloudCommon.hlsli").write_bytes((SHADERS / "CloudCommon.hlsli").read_bytes())
        (tmp / "probe.hlsl").write_text("\n".join(lines + ["}"]), encoding="utf-8")
        subprocess.run([os.environ.get("DXC", "dxc"), "-T", "cs_6_0", "-E", "main", "-HV", "2021", "-WX", "-O3",
                        "-I", SHADERS, "-Fo", tmp / "probe.dxil", "-Fc", tmp / "probe.ll", tmp / "probe.hlsl"],
                       check=True)
        asm = (tmp / "probe.ll").read_text(encoding="utf-8")
    stores = re.findall(r"@dx.op.bufferStore.i32\(.*?i32 (\d+), i32 0, (.*?), i8 15\)", asm)
    assert sorted(int(i) for i, _ in stores) == list(range(index))
    for _, values in sorted(stores, key=lambda item: int(item[0])):
        bits = [int(v) for v in re.findall(r"i32 (\d+)", values)]
        yield struct.unpack("4f", struct.pack("4I", *bits))


def test_cloud_phase():
    edges = [0, RADIUS, 2*RADIUS, 4*RADIUS, 8*RADIUS, 32*RADIUS, 128*RADIUS, math.pi/2, math.pi-.2, math.pi]
    angles = [(theta, 2*math.pi*math.sin(theta)*w)
              for a, b in zip(edges, edges[1:]) for theta, w in quadrature(a, b)]
    angles += [(a, 0) for a in (0, RADIUS, 1.25*RADIUS, 1.75*RADIUS, 8*RADIUS, math.pi/2, math.pi)]
    cases = [(0, g) for g in (-.9, 0, .65, .9)] + [(d, .65) for d in (5, 10, 20, 35, 50)]
    results = evaluate(angles, cases)
    failures = []
    for diameter, g in cases:
        integral = error = 0
        for angle, w in angles:
            p, *rgb = next(results)
            assert 0 < p < math.inf, (diameter, g, angle, p)
            integral += p*w
            error = max(error, abs(p / reference(angle, diameter, g) - 1))
            assert all(math.isclose(v, min(p*gain, 65504), rel_tol=1e-6) for v, gain in zip(rgb, (3, 20, 80)))
        label = f"{diameter} um" if diameter else f"G={g}"
        print(f"{label}: integral={integral:.7f} worst relative error={error:.6g}")
        if abs(integral - 1) > 1e-4 or error > (5e-4 if diameter else 2e-5):
            failures.append(label)
    assert not failures, failures


if __name__ == "__main__":
    test_cloud_phase()
