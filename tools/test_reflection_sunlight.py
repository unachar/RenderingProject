"""DXC regression for the low-sun mirror in terra.scene. No running editor required."""
from pathlib import Path
import math
import re
import subprocess
import tempfile
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[1]
HLSL = ROOT / 'shader/hlsl'
VERSION = ET.parse(ROOT / 'config/msbuild/Directory.Build.props').findtext('.//{*}DirectXShaderCompilerPackageVersion')
DXC = ROOT / f'packages/Microsoft.Direct3D.DXC.{VERSION}/build/native/bin/x64/dxc.exe'


def compile_shader(folder, source, entry):
    output = folder / (entry + '.ll')
    subprocess.run([DXC, '-T', 'cs_6_5', '-E', entry, '-D', 'USE_NRD=1', '-HV', '2021', '-O3',
                    '-I', HLSL, '-I', ROOT / 'External/RTXDI/Include', '-Fo', output.with_suffix('.cso'),
                    '-Fc', output, source], check=True)
    return output.read_text(encoding='utf-8')


def test_hit_sunlight():
    source = HLSL / 'RayReflectionsCS.hlsl'
    with tempfile.TemporaryDirectory(prefix='hit_sun_') as folder:
        folder = Path(folder)
        # Verify each production path really uses the cloud volume and height fog
        # rather than just compiling an unused helper or sampling the sky image.
        for entry in ('main', 'TraceDiffuse', 'LumenUpdateLighting'):
            asm = compile_shader(folder, source, entry)
            for name in ('CloudParameters', 'CloudBaseNoise', 'CloudDetailNoise', 'CloudWrap'):
                assert re.search(r'^; ' + name + r'\s', asm, re.M), f'{entry}: missing {name}'
            # The reflection hit must use the same optical-depth grid as the
            # deferred surface. Noise textures alone select the coarse fallback.
            assert re.search(r'^; CloudSunVolume\s+.*\bt37\b', asm, re.M), f'{entry}: missing Sun grid at t37'

        # Constant-fold the actual secondary-hit medium code with a known cloud
        # transmission. The expected value integrates the fog column analytically.
        shader = source.read_text(encoding='utf-8')
        helper = re.search(r'float ReflectionLightTransmission\([^}]+?\n}', shader)[0]
        expected = math.exp(-(3.912 / 7484) * (994.6 - 0.5003882 + 172.4) / 0.098410405)
        probe = folder / 'probe.hlsl'
        probe.write_text('''
static float4 HeightFogParams0, HeightFogParams1, HeightFogParams2, HeightFogParams3, HeightFogParams4;
#include "HeightFog.hlsli"
static float cloud;
float CloudSunVisibility(float3 position) { return cloud; }
''' + helper + '''
RWTexture2D<uint> Result;
[numthreads(1, 1, 1)] void Check() {
    const float3 hit = float3(-18.110765, 0.5003882, 0);
    const float3 sun = float3(0.9927574, 0.098410405, -0.068907715);
    HeightFogParams0 = float4(1, 3.912 / 7484, 994.6, 172.4);
    cloud = 1;
    uint errors = abs(ReflectionLightTransmission(1, hit, sun) - EXPECTED) > 1e-7;
    cloud = 0.25;
    errors += uint(abs(ReflectionLightTransmission(1, hit, sun) - EXPECTED * 0.25) > 1e-7);
    errors += uint(ReflectionLightTransmission(0, hit, sun) != 1); // parallel non-sun
    errors += uint(ReflectionLightTransmission(0, hit, -sun) != 1); // local light
    HeightFogParams0.x = 0;
    errors += uint(ReflectionLightTransmission(1, hit, sun) != 0.25);
    cloud = 1;
    errors += uint(ReflectionLightTransmission(1, hit, sun) != 1);
    Result[uint2(0, 0)] = errors;
}
'''.replace('EXPECTED', str(expected)), encoding='utf-8')
        asm = compile_shader(folder, probe, 'Check')
        store = next(row for row in asm.splitlines() if 'call void @dx.op.textureStore' in row)
        assert 'i32 undef, i32 0,' in store, store
        print(f'Reflection, GI, Lumen use Sun media; low-Sun transmission={expected:.8f}, 6 cases passed')


if __name__ == '__main__':
    test_hit_sunlight()
