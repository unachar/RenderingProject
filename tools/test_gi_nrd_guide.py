"""Check the ReSTIR GI to REBLUR distance hand-off using the project's DXC."""
from pathlib import Path
import re
import subprocess
import tempfile
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[1]
SHADER = ROOT / 'shader/hlsl/RayReflectionsCS.hlsl'
VERSION = ET.parse(ROOT / 'config/msbuild/Directory.Build.props').findtext('.//{*}DirectXShaderCompilerPackageVersion')
DXC = ROOT / f'packages/Microsoft.Direct3D.DXC.{VERSION}/build/native/bin/x64/dxc.exe'


def compile_kernel(tmp, entry, nrd):
    asm = tmp / f'{entry}.ll'
    subprocess.run([DXC, '-T', 'cs_6_5', '-E', entry, '-D', f'USE_NRD={nrd}',
                    '-I', ROOT / 'External/RTXDI/Include', '-HV', '2021', '-O3',
                    '-Fo', tmp / f'{entry}.cso', '-Fc', asm, SHADER], check=True)
    return asm.read_text(encoding='utf-8')


def test_spatial_guide():
    # A bright reused path may come from a different pixel/frame. It can change
    # irradiance, but never the current pixel's already-normalized distance.
    with tempfile.TemporaryDirectory(prefix='gi_reblur_') as tmp:
        dxil = compile_kernel(Path(tmp), 'ReSTIRSpatial', 1)
        compile_kernel(Path(tmp), 'ReSTIRSpatial', 0)
    stores = [line for line in dxil.splitlines() if 'call void @dx.op.textureStore' in line]
    assert len(stores) == 1
    handle = re.search(r'Handle (%\d+),', stores[0])[1]
    alpha = re.search(r'float (%\d+), i8 15\)', stores[0])[1]
    # Walk the output alpha value (ignoring block labels) back through NRD's
    # sanitize/pack. Only the .w load from that same UAV may feed the value.
    definitions = dict(re.findall(r'^  (%\d+) = (.+)$', dxil, re.MULTILINE))
    while True:
        op = definitions[alpha]
        if 'extractvalue' in op:
            assert op.endswith(', 3'), op
            load = definitions[re.search(r'(%\d+), 3$', op)[1]]
            assert '@dx.op.textureLoad' in load and f'Handle {handle},' in load, load
            break
        if op.startswith('phi float'):
            values = re.findall(r'\[ (%\d+),', op)
        else:
            assert 'Saturate(value)' in op, f'Unexpected guide dependency: {op}'
            values = re.findall(r'float (%\d+)', op)
        assert len(values) == 1, op
        alpha = values[0]


def test_trace_guide():
    # Both the plain and reservoir paths must normalize the unrounded first
    # bounce before the R16G16B16A16_FLOAT UAV. Neither uses the RIS weight.
    code = SHADER.read_text(encoding='utf-8')
    start = code.index('CacheInsert(position, normal, irradiance, hitDistance);')
    trace = code[start:code.index('void TraceDiffuse(', start)]
    norm = trace.index('REBLUR_FrontEnd_GetNormHitDist(hitDistance, ')
    assert norm < trace.index('NoisyRadiance[storage]'), 'Raw hitT rounded to FP16 before normalization'
    with tempfile.TemporaryDirectory(prefix='gi_trace_') as tmp:
        for nrd in (0, 1):
            compile_kernel(Path(tmp), 'TraceDiffuse', nrd)


if __name__ == '__main__':
    test_spatial_guide()
    test_trace_guide()
    print('ReSTIR GI first-bounce guide OK, USE_NRD=0/1')
