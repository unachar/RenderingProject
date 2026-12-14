"""DXC-fold Lumen world-cache probing, including holes left by ResolveRadianceCache."""
import os
from pathlib import Path
import re
import subprocess
import tempfile
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[1]
VERSION = ET.parse(ROOT / 'config/msbuild/Directory.Build.props').findtext('.//{*}DirectXShaderCompilerPackageVersion')
DXC = os.environ.get('DXC') or ROOT / f'packages/Microsoft.Direct3D.DXC.{VERSION}/build/native/bin/x64/dxc.exe'


def fixture():
    src = (ROOT / 'shader/hlsl/LumenPasses.hlsli').read_text(encoding='utf-8')
    common = (ROOT / 'shader/hlsl/RayReflectionsCS.hlsl').read_text(encoding='utf-8')
    probes = re.search(r'static const uint kCacheProbes = \d+;', common)[0]
    shared = common[common.index('static const uint kCacheTombstone'):common.index('bool CacheLookupSignal(')]
    find = src[src.index('struct LumenWorldAddress'):src.index('bool LumenWorldLookup(')]
    claim = src[src.index('int LumenWorldClaim('):src.index('void LumenWorldInsert(')]
    # One lookup and one write per test. Inject competing claims between
    # them; no need to model subsequent reads after the first successful CAS.
    return probes + """
static const float4 CacheParameters = float4(1,1,16,8);
static uint busy, same, expired;
struct Keys {
    uint Load(uint offset) {
        uint bit = 1u << (offset / 4);
        return (same & bit) ? 3u : ((busy & bit) ? 5u : ((expired & bit) ? 2u : 0u));
    }
    void InterlockedCompareExchange(uint offset, uint compare, uint key, out uint previous) {
        previous = Load(offset);
        if (previous == compare && key == 3u)
            same |= 1u << (offset / 4);
    }
};
static Keys CacheKeys;
""" + shared + (find + claim).replace('[loop]', '[unroll(kCacheProbes)]') + """
uint Pick(uint bucket, uint occupied, uint existing, uint vacant, uint raced, uint inserted, bool refresh) {
    busy = occupied;
    same = existing;
    expired = vacant;
    LumenWorldAddress address = (LumenWorldAddress)0;
    address.Key = 3u;
    address.Bucket = bucket;
    LumenWorldFind(address, refresh);
    busy |= raced;
    same |= inserted;
    int claimed = LumenWorldClaim(address);
    if (claimed >= 0 && CacheKeys.Load(uint(claimed) * 4) != address.Key)
        return 0xffffu;
    // Encode both slots plus one, reserving zero for a miss.
    return 32u * (address.Slot + 1) + (claimed + 1);
}
RWTexture2D<uint> Output;
[numthreads(1,1,1)] void main() {
"""


def cases():
    for start in (0, 13, 15):
        slots = [(start + i) % 16 for i in range(8)]
        full = sum(1 << slot for slot in slots)
        for i, target in enumerate(slots):
            bit = 1 << target
            prefix = sum(1 << s for s in slots[:i])
            for refresh in (0, 1):
                # Existing entries may follow any number of expired slots.
                for expired in (0, prefix, prefix & (1 << start)):
                    yield (start, full ^ expired, bit, expired, 0, 0, refresh), (target, target)
                # Virgin slots terminate the search. A forced update can claim
                # the very first one immediately, after shading succeeds.
                read = target if refresh and i == 0 else -1
                yield (start, prefix, 0, 0, 0, 0, refresh), (read, target)
                # Race another lane at the only expired slot.
                for raced, inserted, write in ((0, 0, target), (0, bit, target), (bit, 0, -1)):
                    yield (start, full ^ bit, 0, bit, raced, inserted, refresh), (-1, write)
            if i:
                yield (start, 0, 0, prefix, prefix, 0, 0), (-1, target)
        yield (start, full, 0, 0, 0, 0, 0), (-1, -1)


def test_world_cache():
    source = fixture()
    inputs = list(cases())
    with tempfile.TemporaryDirectory(prefix='lumen_world_') as tmp:
        src, asm = Path(tmp) / 'cache.hlsl', Path(tmp) / 'cache.ll'
        for start in range(0, len(inputs), 24):
            batch = inputs[start:start + 24]
            stores = ''.join(f'Output[uint2({i},0)] = Pick{args};\n' for i, (args, _) in enumerate(batch))
            src.write_text(source + stores + '}\n', encoding='utf-8')
            subprocess.run([DXC, '-T', 'cs_6_5', '-E', 'main', '-HV', '2021', '-O3',
                            '-Fo', Path(tmp) / 'cache.cso', '-Fc', asm, src], check=True)
            written = re.findall(r'call void @dx.op.textureStore.i32\([^,]*,[^,]*, i32 (\d+), i32 0,[^,]*, i32 (\d+),',
                                 asm.read_text())
            actual = {int(i): divmod(int(value), 32) for i, value in written}
            for i, (args, (read, write)) in enumerate(batch):
                assert actual.get(i) == (read + 1, write + 1), (args, read, write, actual.get(i))
    print(f'{len(inputs)} Lumen world-cache cases passed')


if __name__ == '__main__':
    test_world_cache()
