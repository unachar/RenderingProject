"""Set DXC or add dxc to PATH. Fold the real TSR animation state transitions without a GPU."""
import os
from pathlib import Path
import re
import struct
import subprocess
import tempfile

SHADERS = Path(__file__).resolve().parents[1] / 'shader/hlsl'
PROBE = """
#include "TemporalUpscaleCS.hlsl"
RWTexture2D<uint4> Cases : register(u5);

uint Next(uint state, float change)
{
    return DecodeHistoryState(EncodeAnimationMemory(UpdateAnimationMemory(state, change)));
}

void Check(uint2 index, float alpha)
{
    uint state = DecodeHistoryState(alpha);
    Cases[index] = uint4(state, Next(state, 0), Next(state, .035), Next(state, 1));
}

[numthreads(1, 1, 1)]
void Probe()
{
"""


def test_tsr_animation_memory():
    # The history uses the scene format. Feed DXC all representable state codes
    # after storage in R8G8B8A8_UNORM and R16G16B16A16_FLOAT respectively.
    calls = []
    for code in range(256):
        unorm = code / 255
        half, = struct.unpack('e', struct.pack('e', unorm))
        for mode, alpha in enumerate((unorm, half)):
            calls.append(f'    Check(uint2({code}, {mode}), {alpha}f);')

    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp)
        src, asm = path / 'probe.hlsl', path / 'probe.ll'
        src.write_text(PROBE + '\n'.join(calls) + '\n}\n', encoding='utf-8')
        subprocess.run([os.environ.get('DXC', 'dxc'), '-T', 'cs_6_5', '-E', 'Probe', '-HV', '2021',
                        '-O3', '-I', SHADERS, '-Fo', path / 'probe.dxil', '-Fc', asm, src], check=True)
        writes = {}
        for line in asm.read_text(encoding='utf-8').splitlines():
            if 'call void @dx.op.textureStore.i32' in line:
                _, code, mode, state, quiet, weak, strong = map(int, re.findall(r'i32 (\d+)', line))
                writes[code, mode] = state, quiet, weak, strong

    assert len(writes) == 512
    for (code, mode), (state, quiet, weak, strong) in writes.items():
        assert state == code, (mode, code, state)
        # Counters and material tag 159 never become animation. The lowest
        # two positive animation codes decay below the existing .02 cutoff.
        if code <= 162:
            assert quiet == 0, (mode, code, quiet)
        else:
            assert 162 <= quiet < code, (mode, code, quiet)
            if code >= 165:
                assert abs((quiet - 160) - .9 * (code - 160)) <= .5001, (mode, code, quiet)
        assert weak == max(163, quiet) and strong == 255, (mode, code, weak, strong)
    print('PASS: 256 TSR states x 2 formats; quiet decay and fresh weak/strong observations')


if __name__ == '__main__':
    test_tsr_animation_memory()
