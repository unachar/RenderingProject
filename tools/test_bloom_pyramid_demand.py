"""Validate actual bloom pyramid recording; optionally verify all shader resource dependencies with --dxc PATH."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[1]
effects = (root / 'source/rendering/advancedeffects.h').read_text(encoding='utf-8-sig')
parser = argparse.ArgumentParser()
parser.add_argument('--dxc')
args = parser.parse_args()

def section(a, b):
    start = effects.index(a)
    return effects[start:effects.index(b, start)]

with tempfile.TemporaryDirectory() as temp:
    folder = Path(temp)
    (folder/'constants.inl').write_text(section('    struct BloomConstants', '    static constexpr float kSunAngularRadius'), encoding='utf-8')
    (folder/'record.inl').write_text(section('    static UINT BloomMipSize', '    static D3D12_CPU_DESCRIPTOR_HANDLE Cpu('), encoding='utf-8')
    test = root/'tools/bloom_pyramid_record_test.cpp'
    if sys.platform == 'win32':
        subprocess.run(['cl', '/nologo', '/utf-8', '/std:c++20', '/EHsc', '/O2', '/I'+temp, str(test), '/Fetest.exe'], cwd=temp, check=True)
    else:
        subprocess.run([os.environ.get('CXX','c++'), '-std=c++20', '-O2', '-Wall', '-Werror', '-I',temp, str(test), '-o','test.exe'], cwd=temp, check=True)
    subprocess.run([folder/'test.exe'], check=True)

    if args.dxc:
        shader_dir = root/'shader/hlsl'
        shader = (shader_dir/'BloomCS.hlsl').read_text(encoding='utf-8-sig')
        # Specialize after all cbuffer definitions but before any use (including helpers).
        at = shader.index('Texture2D<float4> Source0')
        def check(flags):
            path = folder/f'shader{flags}.hlsl'
            path.write_text(shader[:at]+f'\n#define Flags ({flags}u)\n'+shader[at:], encoding='utf-8')
            out = folder/f'{flags}.ll'
            subprocess.run([args.dxc, '-I', str(shader_dir), '-E', 'BloomCombine', '-T', 'cs_6_0', '-HV', '2021', '-O3', '-WX',
                            '-Fo', str(folder/f'{flags}.dxil'), '-Fc', str(out), str(path)], check=True)
            asm = out.read_text()
            for name,bit in [('Source1',1),('Source2',2)]:
                bound = re.search(r'^; '+name+r'\s+texture\s', asm, re.M) is not None
                if bound != bool(flags & bit):
                    raise AssertionError((flags, name, bound))
            if flags & 768:
                assert re.search(r'^; SceneDepth\s+texture\s',asm,re.M), flags
                assert re.search(r'WeatherWorldConstants;\s+; Offset:\s+0 Size:\s+784',asm), flags
        with ThreadPoolExecutor(max_workers=min(4, os.cpu_count() or 1)) as pool:
            checks = list(range(256)) + [base | extra for base in (0,1,2,4,32,128,255) for extra in (256,512,768)]
            list(pool.map(check, checks))
        print(f'DXIL reflection: {len(checks)} flag combinations use the planned pyramid inputs and verified weather CB layout.')
