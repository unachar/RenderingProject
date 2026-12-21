"""Differentially run production Lumen carry/flip bodies and the real scheduler against a CPU D3D12 recorder."""
from pathlib import Path
import os
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
CACHE = ROOT / 'source/rendering/lumensurfacecache.cpp'
REFERENCE = os.environ.get('LUMEN_CARRY_REFERENCE')


def method(src, name):
    begin = src.index('void LumenSurfaceCache::' + name + '(')
    return src[begin:src.index('\n}', begin) + 2]


def shader_contracts():
    text = (ROOT / 'shader/hlsl/LumenPasses.hlsli').read_text(encoding='utf-8-sig')
    capture = text.split('void LumenCapture(', 1)[1].split('float3 LumenCosineDirection', 1)[0]
    update = text.split('void LumenUpdateLighting(', 1)[1].split('// 64', 1)[0]
    assert '[numthreads(8, 8, 1)] void LumenCapture' in text
    assert '[numthreads(8, 8, 1)] void LumenUpdateLighting' in text
    # A change in these production coverage/early-exit contracts invalidates carry elision.
    for body, count in ((capture, 'y'), (update, 'z')):
        assert f'if (any(id.xy >= 16) || id.z >= LumenCounts.{count} * 6)' in body
        assert 'work.y * 16' in body and '6' in body
    assert capture.count('LumenTotalWrite[') == capture.count('LumenIndirectWrite[') == 1
    for prefix in ('LumenTotal', 'LumenIndirect'):
        assert capture.index(f'{prefix}Read[texel] = {prefix}Write[texel] = 0;') < capture.index('TraceRayInline(')
        assert update.count(prefix+'Write[') == 1
        assert f'{prefix}Write[texel] = float4(' in update
    assert update.count('return;') == 2 and 'if (surface.w == 0)' in update
    assert 'LumenWork[LumenCounts.y + id.z / 6]' in update
    host = (ROOT / 'source/rendering/rayreflections.cpp').read_text(encoding='utf-8-sig')
    events = ('commands->Dispatch(2, 2, parameters.Counts.y * 6);', 'g_Lumen.CaptureBarrier(commands);',
              'g_Lumen.BeginLighting(commands);', 'commands->Dispatch(2, 2, parameters.Counts.z * 6);',
              'g_Lumen.EndLighting(commands);')
    positions = [host.index(event) for event in events]
    assert positions == sorted(positions)
    assert 'append(m_Schedule.Captures);\n    append(m_Schedule.Updates);' in CACHE.read_text(encoding='utf-8-sig')


def main():
    shader_contracts()
    source = CACHE.read_text(encoding='utf-8-sig')
    reference = Path(REFERENCE).read_text(encoding='utf-8-sig') if REFERENCE else None
    with tempfile.TemporaryDirectory() as td:
        work = Path(td)
        methods = [method(source, name) for name in ('ClearBarrier', 'CaptureBarrier', 'BeginLighting', 'EndLighting')]
        if reference:
            methods.append(method(reference, 'BeginLighting').replace('::BeginLighting', '::OldBegin'))
        else:
            methods.append('void LumenSurfaceCache::OldBegin(ID3D12GraphicsCommandList* c){ OracleCarry(c); }')
        (work/'methods.inc').write_text('\n'.join(methods))
        exe = work/'test.exe'
        src = str(ROOT/'tools/lumen_atlas_carry_recorder.cpp')
        includes = [str(work), str(ROOT/'source/rendering')]
        if os.name == 'nt':
            args = ['cl', '/nologo', '/EHsc', '/O2', '/std:c++17', *['/I'+x for x in includes], src, '/Fe:'+str(exe)]
        else:
            args = [os.getenv('CXX','c++'), '-std=c++17', '-O2', '-Wall', '-Wextra', '-Werror',
                    *['-I'+x for x in includes], src, '-o', str(exe), *os.getenv('LUMEN_TEST_CXXFLAGS','').split()]
        subprocess.run(args, cwd=work, check=True)
        subprocess.run([exe], cwd=work, check=True)


if __name__ == '__main__':
    main()
