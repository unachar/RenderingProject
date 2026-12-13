"""Compile DXR composition variants and verify their actual resource access contracts with DXC."""
from pathlib import Path
import re
import subprocess
import tempfile
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[1]
SHADER = ROOT / 'shader/hlsl/RaytracingCS.hlsl'
BUILD = ROOT / 'config/msbuild'
VERSION = ET.parse(BUILD / 'Directory.Build.props').findtext('.//{*}DirectXShaderCompilerPackageVersion')
DXC = ROOT / f'packages/Microsoft.Direct3D.DXC.{VERSION}/build/native/bin/x64/dxc.exe'


def test_composition():
    # Use the project's compiler and flags. Compilation outputs are isolated from the live build.
    with tempfile.TemporaryDirectory(prefix='nrd_composition_') as tmp:
        for entry, shadow, ambient in (
            ('ComposeShadow', True, False),
            ('ComposeAmbient', False, True),
            ('ComposeVisibility', True, True),
        ):
            disassembly = Path(tmp) / f'{entry}.ll'
            output = Path(tmp) / f'Nrd{entry}CS.cso'
            subprocess.run([DXC, '-T', 'cs_6_5', '-E', entry, '-D', 'USE_NRD=1',
                            '-HV', '2021', '-O3', '-Fo', output, '-Fc', disassembly, SHADER],
                           check=True)
            dxil = disassembly.read_text(encoding='utf-8')
            # The single-output kernels read the untouched channel. The fused kernel
            # overwrites both components and must neither read the UAV nor fetch depth twice.
            srv_reads = 1 + int(shadow) + int(ambient)
            uav_reads = int(not (shadow and ambient))
            assert dxil.count('call %dx.types.ResRet.f32 @dx.op.textureLoad') == srv_reads + uav_reads, entry
            assert dxil.count('call void @dx.op.textureStore') == 1, entry
            for name, reg, used in [('Depth', 't1', True), ('DenoisedShadow', 't5', shadow),
                                    ('DenoisedAmbient', 't6', ambient), ('Visibility', 'u0', True)]:
                bound = re.search(rf'^;\s+{name}\s+.*\s{reg}\s+1\s*$', dxil, re.MULTILINE)
                assert bool(bound) == used, (entry, name)
            print(entry, 'OK')
    targets = ET.parse(BUILD / 'Directory.Build.targets')
    assert any('NrdComposeVisibilityCS.cso' in t.get('Outputs', '') and
               any('-E ComposeVisibility ' in e.get('Command', '') for e in t.findall('{*}Exec'))
               for t in targets.findall('{*}Target'))


if __name__ == '__main__':
    test_composition()
