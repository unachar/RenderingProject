"""DXC + CPU Vulkan A/B of the MegaLights temporal denoiser (not an RTX benchmark).

DXC=/path/to/dxc VULKAN_INCLUDE=/path/to/include python3 tools/test_megalights_temporal_reprojection.py
Set MEGALIGHTS_TEMPORAL_REFERENCE=/path/to/old/MegaLightsDenoiseCS.hlsl to compare a saved baseline.
The unchanged production shaders compile to DXIL. Vulkan uses linear buffers for the three G-buffer
texel Load operations, preserving the texel values, both real constant blocks and dispatch dimensions.
"""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SHADERS = ROOT / 'shader/hlsl'
FILE = SHADERS / 'MegaLightsDenoiseCS.hlsl'


def scalar_reference(src):
    """Undo the lazy reprojection loads without relying on local Git history."""
    a = src.index('        const float3 worldPos =')
    b = src.index('        const int2 base =', a)
    body = ''.join(line[4:] for line in src[a:b].splitlines(keepends=True))
    body = body.replace('mul(float4(MLViewPositionFromViewZ(pixel, viewZ), 1.0f), MLViewToWorld).xyz',
                        'MLWorldPositionFromDepth(pixel, depth)')
    src = src[:a] + src[b:]
    before = src.index('    float3 historyColor =')
    return src[:before] + body + src[before:]


def buffer_gbuffer(src):
    for name, t in [('GBufferDepth', 'float'), ('GBufferVelocity', 'float4'), ('GBufferNormal', 'float4')]:
        src = src.replace(f'Texture2D<{t}> {name}', f'StructuredBuffer<{t}> {name}')
        for coord in ['q', 'pixel']:
            src = src.replace(f'{name}.Load(int3({coord}, 0))', f'{name}[PixelIndex({coord})]')
    return src


def motion_counter(instrumented):
    marker = '#define ML_DENOISE_FIREFLY'
    instrumented = instrumented.replace('GBufferVelocity[PixelIndex(pixel)]',
                                        'ReadMotion(PixelIndex(pixel))')
    instrumented = instrumented.replace(marker, '''
static uint MotionReads;
RWStructuredBuffer<uint> Counts : register(u3);
float4 ReadMotion(uint i) { ++MotionReads; return GBufferVelocity[i]; }
''' + marker)
    instrumented += '''
[numthreads(8,8,1)] void CountReads(uint3 id : SV_DispatchThreadID) {
  MotionReads=0;
  Temporal(id);
  if(all(id.xy < MLScreen.xy)) Counts[PixelIndex(id.xy)]=MotionReads;
}
'''
    return instrumented


def run_ab(ref, source, instrument, flags=()):
    dxc = shutil.which(os.environ.get('DXC', 'dxc'))
    if not dxc:
        raise RuntimeError('set DXC to a SPIR-V capable compiler')
    with tempfile.TemporaryDirectory(prefix='ml-temporal-') as tmp:
        wd = Path(tmp)
        def run(args):
            subprocess.run(args, cwd=wd, env={**os.environ, 'XDG_CACHE_HOME': str(wd/'cache')}, check=True)
        # The unmodified runtime source must also compile in its actual resource layout.
        for entry in ['Temporal', 'ATrous']:
            run([dxc, '-T', 'cs_6_5', '-E', entry, '-WX', '-Ges', '-O3', str(FILE), '-Fo', entry+'.dxil'])
        args = [dxc, '-T', 'cs_6_5', '-E', 'Temporal', '-O3', '-WX', '-Ges', '-spirv',
                '-fvk-use-dx-layout', '-fspv-target-env=vulkan1.2', '-I', str(SHADERS)]
        registers = ['b0', 'b1', 't0', 't1', 't2', 't9', 't10', 't15', 'u0', 'u1', 'u2']
        for i, reg in enumerate(registers):
            args += ['-fvk-bind-register', reg, '0', str(i), '0']
        for variant, src in [('ref', ref), ('lazy', source)]:
            (wd/(variant+'.hlsl')).write_text(buffer_gbuffer(src))
            run(args+[variant+'.hlsl', '-Fo', variant+'.spv'])
            # Count the actual velocity access site in separate shaders. Timings use uninstrumented code.
            instrumented = instrument(buffer_gbuffer(src))
            arg_count = args.copy()
            arg_count[arg_count.index('Temporal')] = 'CountReads'
            (wd/'count.hlsl').write_text(instrumented)
            run(arg_count+['-fvk-bind-register','u3','0','11','0','count.hlsl','-Fo',variant+'-count.spv'])
        # Adapt only the generic harness's descriptor layout and 2D dispatch.
        harness = (ROOT/'tools/test_unified_field_software_vulkan.cpp').read_text().split('using V3 =')[0]
        edits = {'LayoutBinding, 7>':'LayoutBinding, 12>', 'binding == 0 ?':'binding < 2 ?',
                 '{{Kind(0), 1}, {Kind(1), 6}}':'{{Kind(0), 2}, {Kind(2), 10}}',
                 '>> passes) {':'>> passes, unsigned groupsY) {',
                 'vkCmdDispatch(command, groups, 1, 1);':'vkCmdDispatch(command, groups, groupsY, 1);'}
        for before, after in edits.items():
            assert harness.count(before) == 1, before
            harness = harness.replace(before, after)
        (wd/'harness.inc').write_text(harness)
        run([os.environ.get('CXX','c++'), '-std=c++17', '-Wall', '-Wextra', '-Werror', '-pedantic', '-O2', *flags,
             '-I'+os.environ.get('VULKAN_INCLUDE','/usr/include'), '-I'+str(wd), '-I'+str(ROOT/'source'),
             str(ROOT/'tools/megalights_temporal_reprojection_vulkan.cpp'), '-l:libvulkan.so.1', '-o', 'run'])
        run([str(wd/'run')])


def main():
    source = FILE.read_text()
    old = os.environ.get('MEGALIGHTS_TEMPORAL_REFERENCE')
    run_ab(Path(old).read_text() if old else scalar_reference(source), source, motion_counter)


if __name__ == '__main__':
    main()
