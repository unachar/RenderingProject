"""Set DXC or add dxc to PATH. No GPU is required to inspect optimized DXIL."""
import os
from pathlib import Path
import re
import subprocess
import tempfile

SHADERS = Path(__file__).resolve().parents[1] / 'shader/hlsl'
PROBE = r"""
#define CLOUD_MEDIUM_NO_SCENE_LIGHTS
#include "CloudMedium.hlsli"

float main(float4 position : SV_Position) : SV_Target
{
    // Keep the cbuffer selector dynamic. Suppress billow erosion, not volume filtering.
    CloudLayerParameters layer = GetCloudLayer(0);
    layer.Shape.z = 0;
    return CloudSimulationExtinction(position.xyz, layer, false);
}
"""


def test_cloud_simulation_filter():
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp)
        probe = path / 'probe.hlsl'
        probe.write_text(PROBE, encoding='utf-8')
        asm = path / 'probe.ll'
        # Older HLSL semantics evaluate both arms of ?: even for a uniform scalar.
        subprocess.run([os.environ.get('DXC', 'dxc'), '-T', 'ps_6_0', '-E', 'main', '-HV', '2018',
                        '-O3', '-I', SHADERS, '-Fo', path / 'probe.dxil', '-Fc', asm, probe], check=True)
        code = asm.read_text(encoding='utf-8').split('define void @main()', 1)[1].split('\n}', 1)[0]

    # Count only the base volume (t31); the warp uses the detail texture (t32).
    handle = re.search(r'(%\d+) = call .*?@dx.op.createHandle\(i32 57, i8 0, i32 \d+, i32 31,', code)
    assert handle, 'Expected a t31 volume binding in the probe'
    sample = '@dx.op.sampleLevel.f32(i32 62, %dx.types.Handle ' + handle[1] + ','
    parts = re.split(r'; <label>:(\d+)', code)
    blocks = dict(zip(parts[1::2], parts[2::2]))
    branches = re.findall(r'br i1 %\d+, label %(\d+), label %(\d+)', code)
    pairs = [(blocks[a].count(sample), blocks[b].count(sample)) for a, b in branches]
    assert code.count(sample) == 9 and any(sorted(pair) == [1, 8] for pair in pairs), (
        f'Expected mutually exclusive 1-tap and 8-tap filter blocks, found {pairs}')
    print('PASS: linear and cubic simulation filters use distinct DXIL branches (1 and 8 samples)')


if __name__ == '__main__':
    test_cloud_simulation_filter()
