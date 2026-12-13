"""Cross-check reflection sample ownership against the restored NRD SDK.

Run with 'python tools/test_nrd_specular_parity.py' after restoring NRD and DXC.
This checks input correspondence, not denoising quality.
"""
from pathlib import Path
import re
import subprocess
import tempfile
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[1]
SDK = ROOT / 'External/NRD/sdk'


def specular_phase():
    source = (ROOT / 'source/rendering/nrddenoiser.cpp').read_text(encoding='utf-8')
    assert 'common.frameIndex = frame.Sequence;' in source
    spec = source.split('if (Signal == NrdSignal::SpecularCheckerboard)', 1)[1]
    mode = re.search(r'settings\.checkerboardMode\s*=\s*nrd::CheckerboardMode::(\w+);',
                     spec.split('nrd::SetDenoiserSettings', 1)[0])
    assert mode, 'Missing explicit specular checkerboard mode'

    # Unlike the diffuse lobe, specular uses the opposite color, including
    # standalone REBLUR_SPECULAR in 4.17.3. Read the actual SDK mapping.
    reblur = (SDK / 'Source/Reblur.cpp').read_text(encoding='utf-8')
    branch = reblur.split('case CheckerboardMode::' + mode[1] + ':', 1)[1].split('break;', 1)[0]
    phase = int(re.search(r'specCheckerboard\s*=\s*([01]);', branch)[1])
    assert 'gSpecCheckerboard = specCheckerboard;' in reblur
    return mode[1], phase


def test_specular_checkerboard():
    mode, phase = specular_phase()
    shader = (ROOT / 'shader/hlsl/RayReflectionsCS.hlsl').read_text(encoding='utf-8')
    assert 'pixel.x = 2 * pixel.x + ReflectionColumnParity(pixel.y);' in shader
    parity = re.search(r'uint ReflectionColumnParity\([^}]+}', shader)[0]
    math_lib = (SDK / 'Dependencies/MathLib/ml.hlsli').read_text(encoding='utf-8')
    checker = re.search(r'uint CheckerBoard\([^}]+}', math_lib)[0]
    # Constant-fold the producer and the SDK decoder together. A moving bright
    # blocker is a near hit; when gone it must decode as sky in the same column.
    probe = '''
static uint4 ReflectionExtent;
RWTexture2D<uint> Errors;
''' + parity + checker + '''
[numthreads(1,1,1)] void Validate() {
    uint errors = 0;
    [unroll] for (uint t = 0; t < 4; ++t) {
        [unroll] for (uint y = 0; y < 2; ++y) {
            ReflectionExtent = uint4(7, 2, t, 0);
            [unroll] for (uint i = 0; i < 4; ++i) {
                uint x = i * 2 + ReflectionColumnParity(y);
                uint dst = i * 2 + uint(CheckerBoard(uint2(i * 2, y), t) != SPEC_PHASE);
                uint hit = t < 3 && x == t + 2;
                uint expectedHit = t < 3 && dst == t + 2;
                errors += uint(dst != x) + uint(hit != expectedHit);
            }
        }
    }
    Errors[uint2(0,0)] = errors;
}
'''
    props = ET.parse(ROOT / 'config/msbuild/Directory.Build.props')
    version = props.findtext('.//{*}DirectXShaderCompilerPackageVersion')
    dxc = ROOT / f'packages/Microsoft.Direct3D.DXC.{version}/build/native/bin/x64/dxc.exe'
    with tempfile.TemporaryDirectory(prefix='spec_checkerboard_') as folder:
        src = Path(folder) / 'probe.hlsl'
        src.write_text(probe, encoding='utf-8')
        asm = src.with_suffix('.ll')
        subprocess.run([dxc, '-T', 'cs_6_5', '-E', 'Validate', '-D', f'SPEC_PHASE={phase}',
                        '-HV', '2021', '-O3', '-Fo', src.with_suffix('.cso'), '-Fc', asm, src], check=True)
        write = next(row for row in asm.read_text(encoding='utf-8').splitlines() if 'call void @dx.op.textureStore' in row)
        assert 'i32 undef, i32 0,' in write, f'Wrong packing: {mode}, gSpecCheckerboard={phase}: {write}'
    print(f'Packed reflection columns match NRD: {mode}, gSpecCheckerboard={phase}')


if __name__ == '__main__':
    test_specular_checkerboard()
