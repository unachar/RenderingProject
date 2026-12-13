"""Compare DXC-folded secondary-hit direct BRDF with the primary GGX/Smith reference."""
from pathlib import Path
import itertools
import math
import os
import re
import struct
import subprocess
import tempfile
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[1]
SHADERS = ROOT / 'shader/hlsl'
VERSION = ET.parse(ROOT / 'config/msbuild/Directory.Build.props').findtext('.//{*}DirectXShaderCompilerPackageVersion')
DXC = os.environ.get('DXC') or ROOT / f'packages/Microsoft.Direct3D.DXC.{VERSION}/build/native/bin/x64/dxc.exe'


def direct_brdf_probe():
    # Exercise the real hit path with the same normal/view/light as the primary,
    # not an image-space equality that would suppress legitimate view dependence.
    shader = (SHADERS / 'RayReflectionsCS.hlsl').read_text(encoding='utf-8')
    common = (SHADERS / 'common.hlsl').read_text(encoding='utf-8')
    norm = common.index('float3 SafeNormalizeCommon(')
    start = shader.index('    float roughness = 0.0f;', shader.index('float3 ShadeReflectionHit('))
    direct = shader.index('        float3 halfVector =', shader.index('float shadowRandom =', start))
    return common[norm:common.index('\n}', norm) + 2] + '''
#include "PbrMicrofacet.hlsli"
#include "ToonLighting.hlsli"
struct Light { uint4 Flags; };
struct Mesh { float4 Material; float4 NoiseSurface; };
float Probe(float r, float f, float metal, float3 incoming, float3 direction, uint sun, float packed) {
    Light light;
    light.Flags = uint4(1u - sun, sun, asuint(packed), 0);
    Mesh mesh = (Mesh)0;
    mesh.Material.x = r;
    mesh.NoiseSurface.y = f;
    float metallic = metal;
    float graphRoughness = -1;
    float3 albedo = float3(.72, .42, .21);
    float3 diffuse = albedo * (1 - metallic) / 3.14159265f;
    float3 normal = float3(0, 0, 1);
    float cosine = saturate(dot(normal, direction));
    bool diffuseOnly = false;
''' + shader[start:shader.index('        float oneMinusNdotV =', start)] + '''
    }
''' + shader[direct:shader.index('        float3 contribution =', direct)] + '''
    return response.r * cosine;
}
RWTexture2D<float> Output;
[numthreads(1,1,1)] void main() {
'''


def primary_reference(roughness, dielectric, metallic, view, light, sun, scale):
    # Primary EvaluatePbrLobes on an isotropic surface, excluding optional
    # multiple-scattering, custom lobes, atmospheric terms and final HDR clamp.
    no_v, no_l = math.cos(math.radians(view)), math.cos(math.radians(light))
    no_h = math.cos(math.radians(light - view) / 2)
    vo_h = math.cos(math.radians(light + view) / 2)
    alpha2 = max(.04, roughness) ** 4
    d = alpha2 / (math.pi * (1 - no_h**2 + alpha2 * no_h**2) ** 2)
    if sun:
        # The normal is +Z, the light and view lie in the XZ plane. The Sun
        # broadens the two half-vector axes differently. No screen derivatives
        # are available at a secondary hit.
        variance = .00465**2 / (16 * max(no_l, .01)**2)
        xx = alpha2 + variance * no_l**2
        yy = alpha2 + variance
        # At grazing angles the tangent components nearly cancel. Use the
        # same FP32 input directions as Probe, before normalizing L + V.
        def tangent(angle):
            return struct.unpack('f', struct.pack('f', math.sin(math.radians(angle))))[0]

        hx = tangent(light) - tangent(view)
        slope = no_h**2 + (hx / math.hypot(hx, no_l + no_v))**2 / xx
        d = 1 / (math.pi * math.sqrt(xx * yy) * slope**2)
    smith_v = math.sqrt(alpha2 + (1 - alpha2) * no_v**2)
    smith_l = math.sqrt(alpha2 + (1 - alpha2) * no_l**2)
    visibility = .5 / (no_l * smith_v + no_v * smith_l)
    f0 = dielectric * (1 - metallic) + .72 * metallic
    f = f0 + (1 - f0) * (1 - vo_h) ** 5
    return ((1 - f) * .72 * (1 - metallic) / math.pi + scale * f * d * visibility) * no_l


def test_brdf():
    angles = [(0, 0), (10, 10), (45, 45), (80, 80), (0, 80), (25, 60), (75, -20)]
    cases = [(r, f, m, v, l, False, 1., 0.) for r, f, m, (v, l) in
             itertools.product((.02, .04, .1, .5, 1.), (.01, .04, .16), (0., 1.), angles)]
    # Packed LightIesProfiles.w: zero means legacy full specular. A nonzero
    # integer removes specular only, leaving dielectric diffuse intact.
    cases += [(r, .04, m, v, l, sun, scale, packed)
              for r, m, (v, l), sun, (packed, scale) in itertools.product(
                  (.02, .5), (0., 1.), ((0, 0), (80, 80), (25, 60)), (False, True),
                  ((0., 1.), (3., 0.), (1.2475, .25), (1.99, 1.)))]
    # Move across a low-elevation Sun with the specular multiplier untouched.
    cases += [(.04, .04, 1., 84.35 + offset, 84.35, True, 1., 0.)
              for offset in (-.25, -.1, 0., .1, .25)]
    code = direct_brdf_probe()
    for i, (roughness, dielectric, metal, view, light, sun, _, packed) in enumerate(cases):
        v, l = math.radians(view), math.radians(light)
        code += (f'Output[uint2({i}, 0)] = Probe({roughness}, {dielectric}, {metal}, '
                 f'float3({math.sin(v)}, 0, {-math.cos(v)}), float3({math.sin(l)}, 0, {math.cos(l)}), '
                 f'{int(sun)}, {packed});\n')
    with tempfile.TemporaryDirectory(prefix='reflection_brdf_') as tmp:
        src, asm = Path(tmp) / 'probe.hlsl', Path(tmp) / 'probe.ll'
        src.write_text(code + '}\n', encoding='utf-8')
        subprocess.run([DXC, '-I', SHADERS, '-T', 'cs_6_5', '-E', 'main', '-HV', '2021',
                        '-O3', '-Fo', Path(tmp) / 'probe.cso', '-Fc', asm, src], check=True)
        stores = [line for line in asm.read_text().splitlines() if 'call void @dx.op.textureStore' in line]
    assert len(stores) == len(cases)
    errors = []
    for case, line in zip(cases, stores):
        value = re.search(r', float ([^,]+),', line)[1]
        actual = struct.unpack('>d', bytes.fromhex(value[2:]))[0] if value.startswith('0x') else float(value)
        expected = primary_reference(*case[:-1])
        if not math.isclose(actual, expected, rel_tol=2e-5, abs_tol=1e-6):
            errors.append((case, actual, expected))
    assert not errors, f'{len(errors)} mismatches: {errors[:4]}'
    source = (ROOT / 'source/rendering/rayreflections.cpp').read_text(encoding='utf-8')
    assert 'geometry.NoiseNormalScale, geometry.Fresnel' in source
    assert 'HashEmission(signature, &entry.Fresnel, sizeof(entry.Fresnel))' in source
    assert 'entry.Flags.z = std::bit_cast<UINT>(PackLightChannelsAndSpecular(light));' in source
    print(f'{len(cases)} secondary-hit GGX/Smith, Sun, F0 and light specular scale cases passed')


if __name__ == '__main__':
    test_brdf()
