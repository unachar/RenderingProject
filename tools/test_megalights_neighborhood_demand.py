"""Differential dispatch of the actual MegaLights temporal shader. See test_megalights_temporal_reprojection.py.
Set MEGALIGHTS_TEMPORAL_REFERENCE to a file for comparison with an exact older revision.
"""
import os
import re
import subprocess
import tempfile
from pathlib import Path
from test_megalights_temporal_reprojection import FILE, run_ab


def eager_reference(src):
    # Restore the eager center/neighbor reads for a checkout without its original Git history.
    src = src.replace('[branch] if (needNeighborhood)', 'if (true)')
    return src.replace('(x == 0 && y == 0) ? raw : InputColor[PixelIndex(uint2(q))]',
                       'InputColor[PixelIndex(uint2(q))]')


def count_neighbors(src):
    access = 'InputColor[PixelIndex(uint2(q))]'
    assert access in src
    # Other entry points do not participate. Instrument only the 3x3 block, not the center input.
    t = src.index('void Temporal(')
    e = src.index('void ATrous(', t)
    body = src[t:e].replace(access, 'ReadRawNeighbor(PixelIndex(uint2(q)), x != 0 || y != 0)')
    func = '''
static uint RawReads;
RWStructuredBuffer<uint> Counts : register(u3);
// The compiler already reuses the center value in both variants; count the eight true neighbors.
float4 ReadRawNeighbor(uint i, bool offCenter) { RawReads += offCenter ? 1u : 0u; return InputColor[i]; }
'''
    src = src[:t]+body+src[e:]
    src = src.replace('#define ML_DENOISE_FIREFLY', func+'#define ML_DENOISE_FIREFLY')
    return src+'''
[numthreads(8,8,1)] void CountReads(uint3 id : SV_DispatchThreadID) {
  RawReads=0;
  Temporal(id);
  if(all(id.xy < MLScreen.xy)) Counts[PixelIndex(id.xy)]=RawReads;
}
'''


def check_production_dxil():
    with tempfile.TemporaryDirectory() as tmp:
        ll = Path(tmp)/'temporal.ll'
        subprocess.run([os.environ.get('DXC','dxc'), '-T','cs_6_5','-E','Temporal','-WX','-Ges','-O3',
                        str(FILE), '-Fo',str(Path(tmp)/'temporal.dxil'), '-Fc',str(ll)], check=True)
        asm = ll.read_text()
    handle = re.search(r'(%\d+) = call .*?@dx\.op\.createHandle\(i32 57, i8 0, i32 \d+, i32 0, i1 false\)', asm)
    assert handle, 'missing t0'
    guard = re.search(r'fcmp fast olt float %\d+, 4\.000000e\+00.*?br i1 %\d+, label %\d+, label %(\d+), !dx.controlflow.hints', asm, re.S)
    assert guard, 'no conditional history-length gate'
    fetch = r'call .*?@dx\.op\.rawBufferLoad\.f32\(i32 139, %dx.types.Handle ' + handle[1] + ','
    before = asm[:guard.start()]
    guarded, after = asm[guard.end():].split('; <label>:' + guard[1] + ' ', 1)
    assert len(re.findall(fetch,before))==1 and len(re.findall(fetch,guarded))==8 and not re.search(fetch,after), 'all 8 neighbor reads must be conditional'


if __name__ == '__main__':
    check_production_dxil()
    source = FILE.read_text()
    old = os.environ.get('MEGALIGHTS_TEMPORAL_REFERENCE')
    run_ab(Path(old).read_text() if old else eager_reference(source), source, count_neighbors,
           flags=['-DML_TEST_NEIGHBOR_DEMAND=1'])
