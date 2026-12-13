"""Capture the actual DXR local shadow rays by constant-folding their HLSL. Set DXC or add dxc to PATH; no GPU needed."""
import math
import os
from pathlib import Path
import re
import struct
import subprocess
import tempfile


def capture():
    hlsl = Path(__file__).resolve().parents[1] / 'shader/hlsl'
    source = (hlsl / 'SceneRayShadow.hlsli').read_text(encoding='utf-8')
    # Replace only the traversal with a recorder. Unroll the constant eight-tap disk
    # so DXC resolves every ray and buffer address without an acceleration structure.
    builder = source[source.index('float SceneShadowScalar'):source.index('float TraceSceneShadow(')]
    local = source[source.index('static const uint kLocalShadowTaps'):source.index('float TraceSceneLocalShadow(')]
    probe = '''
RWStructuredBuffer<uint4> Result : register(u0);
static uint index;
static float4 SceneRayParameters, SceneRayFlags, SceneRayMaterialFlags;
#include "NeuralRaySampling.hlsli"
float3 TraceSceneShadowRayColor(RayDesc ray) {
    Result[index++] = asuint(float4(ray.Origin, ray.TMin));
    Result[index++] = asuint(float4(ray.Direction, ray.TMax));
    return float3(.25, .5, .75);
}
''' + builder + local.replace('[loop]', '[unroll]') + '''
[numthreads(1,1,1)] void main() {
    const float3 P = float3(0, 0, 0), N = float3(0, 1, 0), light = float3(1, .25, 0);
    const float3 L = normalize(light);
    SceneRayParameters = float4(100, .015, 0, 0);
    SceneRayFlags = 1;
    TraceSceneLocalShadowColor(P, N, L, light, 0);
    TraceSceneLocalShadowColor(float3(0, 0, .03), N, L, light, 0); // POM receiver, unshifted BRDF direction
    SceneRayMaterialFlags.yz = 1; // Colored transmittance must preserve all taps.
    float3 disk = TraceSceneLocalShadowColor(P, N, L, light, .08);
    TraceSceneLocalShadowColor(P, N, N, N * .3, 0);
    TraceSceneLocalShadowColor(P, P, L, light, 0); // Legacy caller without a normal.
    SceneRayParameters.x = 1;
    TraceSceneLocalShadowColor(P, N, L, light * 10, 0);
    TraceSceneShadowColor(P, N, L, 1); // Directional shadows keep their original direction.
    float3 visibility = TraceSceneLocalShadowColor(P, N, N, N * .015, 0);
    visibility += TraceSceneLocalShadowColor(P, N, N, N * .025, 0);
    SceneRayFlags.y = 0;
    visibility += TraceSceneLocalShadowColor(P, N, L, light, 0);
    SceneRayFlags.yz = float2(1, 0);
    visibility += TraceSceneLocalShadowColor(P, N, L, light, .08);
    Result[index++] = asuint(float4(visibility, 0));
    Result[index] = asuint(float4(disk, 0));
}
'''
    with tempfile.TemporaryDirectory() as folder:
        tmp = Path(folder)
        shader = tmp / 'probe.hlsl'
        shader.write_text(probe, encoding='utf-8')
        subprocess.run([os.environ.get('DXC', 'dxc'), '-T', 'cs_6_5', '-E', 'main', '-HV', '2021',
                        '-O3', '-I', hlsl, '-Fo', tmp / 'probe.dxil', '-Fc', tmp / 'probe.ll', shader], check=True)
        asm = (tmp / 'probe.ll').read_text(encoding='utf-8')
    stores = re.findall(r'@dx.op.rawBufferStore.i32\(.*?i32 (\d+), i32 0, (.*?), i8 15,', asm)
    assert sorted(int(i) for i, _ in stores) == list(range(len(stores))) and stores, stores
    rows = {}
    for i, values in stores:
        words = [int(s) & 0xffffffff for s in re.findall(r'i32 (-?\d+)', values)]
        rows[int(i)] = struct.unpack('4f', struct.pack('4I', *words))
    return rows


def test_local_shadow_segments():
    rows = capture()
    # A small blocker at x=.9 on the true connection should cast a shadow,
    # but one on the old parallel offset line should not.
    origin, direction = rows[0][:3], rows[1][:3]
    y = origin[1] + .9 * direction[1] / direction[0]
    assert abs(y - .2265) < .002 and abs(y - .24) > .002, y
    assert len(rows) == 30 and rows[28] == (4, 4, 4, 0), rows
    assert rows[29] == (.25, .5, .75, 0), rows[29]
    # The emitter disk remains perpendicular to the unshifted receiver-to-light vector.
    norm = math.hypot(1, .25)
    targets = [(1, .25, 0)] * 2
    for tap in range(8):
        angle = tap * 2.39996323
        radius = .08 * math.sqrt((tap + .5) / 8)
        side = radius * math.sin(angle) / norm
        targets.append((1 - .25 * side, .25 + side, -radius * math.cos(angle)))
    targets += [(0, .3, 0), (1, .25, 0), (10, 2.5, 0), (1, .265, 0)]
    origins = [(0, .015, 0)] * len(targets)
    origins[1] = (0, .015, .03)
    origins[11] = (.015 / norm, .015 * .25 / norm, 0)
    for i, target in enumerate(targets):
        ox, oy, oz, tmin = rows[2 * i]
        dx, dy, dz, tmax = rows[2 * i + 1]
        assert math.dist((ox, oy, oz), origins[i]) < 1e-6
        length = math.dist((ox, oy, oz), target)
        endpoint = (ox + length * dx, oy + length * dy, oz + length * dz)
        assert math.dist(endpoint, target) < 3e-6, (i, endpoint, target)
        limit = 1 if i >= 12 else 100
        assert abs(tmin - .015 / 4) < 1e-6 and abs(tmax - (min(length, limit) - .015)) < 1e-6
        assert 0 < tmin < tmax < length
    print('PASS: point, displaced receiver, eight disk taps, range cap, directional, disabled and short rays')


if __name__ == '__main__':
    test_local_shadow_segments()
