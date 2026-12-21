"""Inspect real LumenCapture DXIL control-flow paths, bindings, store payloads and hit/miss demand."""
from collections import deque
from pathlib import Path
import os
import re
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SHADERS = ROOT / 'shader/hlsl'
PASSES = SHADERS / 'LumenPasses.hlsli'
OUTPUTS = ('Position', 'Normal', 'Diffuse', 'Emission', 'TotalRead', 'TotalWrite', 'IndirectRead', 'IndirectWrite')
DXC = os.getenv('DXC') or shutil.which('dxc') or 'dxc.exe'


def capture(src):
    return src.split('void LumenCapture(', 1)[1].split('float3 LumenCosineDirection(', 1)[0]


def reference(source):
    zeroes = ''.join('    Lumen'+x+'[texel] = 0;\n' for x in OUTPUTS[:4])
    before = source.replace(''.join('    '+line for line in zeroes.splitlines(keepends=True)), '', 1)
    i = before.index('    LumenTotalRead[texel] =')
    before = before[:i] + zeroes + before[i:]
    path = os.getenv('LUMEN_CAPTURE_REFERENCE')
    if path:
        ref = Path(path).read_text(encoding='utf-8-sig')
        # Identical hit math, work scheduling, indexing and inputs, apart from the proven moved stores.
        squash = lambda t: re.sub(r'\s+', '', re.sub(r'//[^\n]*', '', capture(t)))
        assert squash(before) == squash(ref)
        return ref
    return before


def analyse(text, previous):
    body = text.split('define void @LumenCapture() {', 1)[1].split('\n}', 1)[0]
    bindings = {}
    for n, name in enumerate(OUTPUTS):
        row = re.search(r'^; Lumen'+name+r'\s+UAV\s+f32\s+2d\s+U(\d+)\s+u(\d+),space11\s+1$', text, re.M)
        assert row and int(row[2]) == n
        handle = re.search(r'(%\d+) = call %dx.types.Handle @dx.op.createHandle\(i32 57, i8 1, i32 '+row[1]+',', body)
        assert handle
        bindings[handle[1]] = n
    sections = re.split(r'^; <label>:(\d+)[^\n]*', body, flags=re.M)
    blocks = dict(zip(['entry']+sections[1::2], sections[::2]))
    transitions, writes, branch = {}, {}, {}
    pixels = set()
    for key, code in blocks.items():
        transitions[key] = re.findall(r'label %(\d+)', code)
        writes[key] = []
        for line in code.splitlines():
            if '@dx.op.' not in line:
                continue
            attrib = re.search(r'%dx.types.Handle (%\d+),', line)
            if not attrib or attrib[1] not in bindings:
                continue
            # No atlas reads anywhere (the four irradiance resources are UAVs despite their names).
            assert '@dx.op.textureStore.' in line and line.strip().startswith('call void ')
            dest = bindings[attrib[1]]
            xy = re.search(r'i32 (%\d+), i32 (%\d+), i32 undef, float ', line)
            assert xy and 'i8 15)' in line
            pixels.add(xy.group(0))
            vals = re.findall(r'float ([%\w.+-]+)', line)
            assert len(vals) == 4
            if all(x == '0.000000e+00' for x in vals):
                writes[key].append((dest, '0'))
            else:
                assert dest < 4 and vals[-1] == '1.000000e+00'
                writes[key].append((dest, '1'))
        if 'RayQuery_CommittedStatus(' in code:
            status = re.search(r'(%\d+) = call i32 @dx.op.rayQuery_StateScalar.i32\(i32 184,', code)[1]
            comp = re.search(r'(%\d+) = icmp (eq|ne) i32 '+status+r', 0', code)
            assert comp
            cond = re.search(r'br i1 '+comp[1]+r', label %(\d+), label %(\d+)', code)
            assert cond
            for nxt, signal in zip(cond.groups(), ('miss','hit') if comp[2]=='eq' else ('hit','miss')):
                branch[key, nxt] = signal
    assert len(pixels) == 1 and len(branch) == 2
    pending = deque([('entry', 'skip', '--------', 0)])
    seen, returned = set(), set()
    while pending:
        cursor = pending.pop()
        if cursor in seen:
            continue
        seen.add(cursor)
        key, signal, state, count = cursor
        for i, val in writes[key]:
            state = state[:i]+val+state[i+1:]
            count += 1
        assert count <= 12
        for nxt in transitions[key]:
            pending.append((nxt, branch.get((key,nxt),signal), state, count))
        if not transitions[key]:
            assert 'ret void' in blocks[key]
            returned.add((signal, state, count))
    assert returned == {('skip','--------',0), ('miss','00000000',8), ('hit','11110000',12 if previous else 8)}, returned
    return len(blocks), len(seen)


def main():
    source = PASSES.read_text(encoding='utf-8-sig')
    ref = reference(source)
    root = (SHADERS/'RayReflectionsCS.hlsl').read_text(encoding='utf-8-sig')
    with tempfile.TemporaryDirectory() as td:
        work = Path(td)
        shader = work/'capture.hlsl'
        shader.write_text(root, encoding='utf-8')
        for variant, passes, previous in (('before',ref,True),('after',source,False)):
            (work/'LumenPasses.hlsli').write_text(passes, encoding='utf-8')
            for t in (0,1):
                asm = work/'shader.asm'
                subprocess.run([DXC, '-WX', '-O3', '-T', 'cs_6_5', '-E', 'LumenCapture',
                                '-I',str(SHADERS), '-I',str(ROOT/'External/RTXDI/Include'),
                                '-D','USE_NRD=0', '-D',f'ENABLE_RAY_TELEMETRY={t}', '-D','USE_SM610_RT_POSITIONS=0',
                                '-Fo',str(work/'shader.dxil'), '-Fc',str(asm), str(shader)], check=True, cwd=work)
                n, states = analyse(asm.read_text(encoding='utf-8'), previous)
                print(f'{variant} telemetry={t}: {n} DXIL blocks, {states} reachable store states')
    print('All hit/miss/out-of-range exit payloads agree. Hit 12 -> 8 atlas writes (112 -> 72 B), miss 8 -> 8 (72 B).')


if __name__ == '__main__':
    main()
