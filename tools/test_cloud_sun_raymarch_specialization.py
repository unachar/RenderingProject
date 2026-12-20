"""DXC proof for the raymarch-only sun-cache and direct light marching loop.

For every reachable density input (texture data, interpolation, layers, rays all stay
dynamic), compare optimized entry-point instructions against the generic sampler once
the host's actual mode is imposed. No framebuffer or hardware timing is inferred.
"""
import os
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SHADERS = ROOT / 'shader/hlsl'
DEPTH = '''#define CLOUD_MEDIUM_NO_SCENE_LIGHTS
#include "CloudMedium.hlsli"
float main(float4 p:SV_Position):SV_Target {
    return CloudMarchOpticalDepth(p.xyz, normalize(CloudSunLight.xyz), CloudTrace.x);
}
'''


def test_cloud_sun_raymarch_specialization():
    medium = (SHADERS / 'CloudMedium.hlsli').read_text(encoding='utf-8-sig')
    cache = (SHADERS / 'CloudSunVolumeCS.hlsl').read_text(encoding='utf-8-sig')
    # This is the actual runtime contract: Gaussian mode never writes a cached column.
    host = (ROOT / 'source/rendering/cloud/cloudrenderer.cpp').read_text(encoding='utf-8-sig')
    start = host.index('SunConstants PrepareSunVolume(')
    assert 'if (g_GaussianActive ||' in host[start:host.index('const auto direction', start)]

    def canonical_stack(ir):
        # LLVM gives identical local interval arrays different temporary names
        # when inlining changes. Only rename alloca IDs by first use; do not
        # drop, reorder or simplify any executed instructions or their operands.
        pattern = r'^  (%\d+) = alloca (.*)$'
        slots = dict(re.findall(pattern, ir, flags=re.M))
        if not slots:
            return ir
        rest = re.sub(pattern, '', ir, flags=re.M)
        names = {}
        for ident in re.findall(r'%\d+\b', rest):
            if ident in slots and ident not in names:
                names[ident] = '%slot' + str(len(names))
        assert len(names) == len(slots)
        return '\n'.join(names[k] + ' = alloca ' + slots[k] for k in names) + '\n' + re.sub(
            r'%\d+\b', lambda m: names.get(m[0], m[0]), rest)

    def compile_entry(tmp, kind, generic, mode):
        header, entry = medium, cache if kind == 'cache' else DEPTH
        if generic:
            # Restore the mode-dispatching sampler at the two raymarch call sites.
            header = header.replace('opticalDepth += CloudRaymarchLayerDensity(',
                                    'opticalDepth += CloudLayerDensity(')
            entry = entry.replace('float rho = CloudRaymarchLayerDensity(', 'float rho = CloudLayerDensity(')
        if mode != 'dynamic':
            # Fix *only* the proven dispatch mode; keep all other authored data and
            # texture fetches dynamic. Gaussian-only rays also require a non-simulation.
            prefix, rest = header.split('#include "CloudGaussianNoiseIntegral.hlsli"', 1)
            prefix = prefix.replace('float4 CloudGaussian;', 'float4 TestCloudGaussian;')
            prefix += '#define CloudGaussian float4(' + ('1' if mode == 'gaussian' else '0') + ', TestCloudGaussian.yzw)\n'
            if mode == 'gaussian':
                prefix = prefix.replace('float4 CloudSimulation;', 'float4 TestCloudSimulation;')
                prefix += '#define CloudSimulation float4(TestCloudSimulation.xyz,0)\n'
            header = prefix + '#include "CloudGaussianNoiseIntegral.hlsli"' + rest
        (tmp / 'CloudMedium.hlsli').write_text(header, encoding='utf-8')
        (tmp / 'entry.hlsl').write_text(entry, encoding='utf-8')
        subprocess.run([os.environ.get('DXC', 'dxc'), '-T', ('cs' if kind == 'cache' else 'ps') + '_6_0',
                        '-E', 'main', '-WX', '-HV', '2018', '-O3', '-I', SHADERS,
                        '-Fc', tmp / 'out.ll', '-Fo', tmp / 'out.dxil', tmp / 'entry.hlsl'], check=True)
        ir = (tmp / 'out.ll').read_text().split('define void @main() {', 1)[1].split('\n}', 1)[0]
        instructions = sum(bool(line.strip()) and not line.lstrip().startswith(';') for line in ir.splitlines())
        return canonical_stack(ir), (tmp / 'out.dxil').stat().st_size, instructions

    with tempfile.TemporaryDirectory() as folder:
        tmp = Path(folder)
        for kind in ('cache', 'direct'):
            # Dynamic generic path is the unspecialized cost baseline.
            generic, size_before, before = compile_entry(tmp, kind, True, 'dynamic')
            concrete, size_after, after = compile_entry(tmp, kind, False, 'dynamic')
            assert len(concrete) < len(generic) and size_after < size_before
            for mode in (('raymarch',) if kind == 'cache' else ('raymarch', 'gaussian')):
                ref, _, _ = compile_entry(tmp, kind, True, mode)
                observed, _, _ = compile_entry(tmp, kind, False, mode)
                assert observed == ref, (kind, mode, 'different reachable DXIL instructions')
                if kind == 'cache':
                    assert concrete == ref, 'cache still depends on unreachable Gaussian code'
            print(f'{kind}: generic -> specialized: {before} -> {after} DXIL instructions, '
                  f'{size_before} -> {size_after} bytes')
    print('PASS: cache and direct-path reachable DXIL identical, including analytic Gaussian rays')


if __name__ == '__main__':
    test_cloud_sun_raymarch_specialization()
