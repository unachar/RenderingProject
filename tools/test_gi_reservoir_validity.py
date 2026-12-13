"""Run the real Trace/Temporal guard prefixes in a stand-alone D3D12 WARP compute test.

From a VS x64 developer prompt: python tools/test_gi_reservoir_validity.py
Use --compile to compile the full GI trace, spatial, temporal and SER passes instead.
"""
from pathlib import Path
import argparse
import subprocess
import tempfile
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[1]
SHADER = ROOT / 'shader/hlsl/RayReflectionsCS.hlsl'
VERSION = ET.parse(ROOT / 'config/msbuild/Directory.Build.props').findtext('.//{*}DirectXShaderCompilerPackageVersion')
DXC = ROOT / f'packages/Microsoft.Direct3D.DXC.{VERSION}/build/native/bin/x64/dxc.exe'


def section(text, start, stop):
    begin = text.index(start)
    return text[begin:text.index(stop, begin)]


def test_reservoir():
    source = SHADER.read_text(encoding='utf-8')
    trace = section(source, 'void TraceDiffusePixel(', '    float2 uv =')
    trace = trace.replace('NoisyRadiance[storage] = 0;', 'ReservoirCurrent.Store(64u, 0u);')
    temporal = section(source, '[numthreads(8, 8, 1)] void ReSTIRTemporal(', '    int2 previousPixel =')
    temporal = temporal.replace('[numthreads(8, 8, 1)] void ReSTIRTemporal(uint3 id : SV_DispatchThreadID)',
                                'void ReSTIRTemporal(uint3 id)')
    # Pull in any helper after StoreReservoir. Test the original early returns
    # even if the helper is absent, so WARP can reproduce the regression.
    packed_store = section(source, 'void StoreReservoir(', 'GiReservoir LoadReservoir(')
    data = PROBE.replace('@CLEAR@', packed_store.split('\n}\n', 1)[1])
    data = data.replace('@PIXEL@', section(source, 'uint2 ReSTIRStorageToPixel(', 'bool ReSTIRVisiblePosition('))
    data = data.replace('@TRACE@', trace).replace('@TEMPORAL@', temporal)
    with tempfile.TemporaryDirectory(prefix='gi_reservoir_') as work:
        work = Path(work)
        (work / 'probe.hlsl').write_text(data, encoding='utf-8')
        subprocess.run([DXC, '-T', 'cs_6_0', '-E', 'main', '-HV', '2021', '-O3',
                        '-Fo', 'probe.cso', work / 'probe.hlsl'], cwd=work, check=True)
        subprocess.run(['cl', '/nologo', '/std:c++20', '/EHsc', '/O2',
                        ROOT / 'tools/gi_reservoir_warp_test.cpp', '/link', 'd3d12.lib', 'dxgi.lib'],
                       cwd=work, check=True)
        subprocess.run([work / 'gi_reservoir_warp_test.exe'], cwd=work, check=True)


def compile_kernels():
    with tempfile.TemporaryDirectory(prefix='gi_reservoir_dxc_') as work:
        variants = [('cs_6_5', entry, nrd, 0)
                    for entry in ('TraceDiffuse', 'ReSTIRTemporal', 'ReSTIRSpatial') for nrd in (0, 1)]
        variants += [('lib_6_9', '', 1, 1)]
        for i, (profile, entry, nrd, ser) in enumerate(variants):
            exports = ['-E', entry] if entry else ['-default-linkage', 'internal']
            subprocess.run([DXC, '-T', profile, *exports, '-D', f'USE_NRD={nrd}',
                            '-D', f'REFLECTION_SER={ser}', '-I', ROOT / 'External/RTXDI/Include',
                            '-HV', '2021', '-O3', '-Fo', Path(work) / f'{i}.cso', SHADER], check=True)
            print(f'Compiled {entry or "SER"} {profile} NRD={nrd}', flush=True)
        print('PASS: real Trace/Temporal/Spatial SM6.5 (NRD on/off) and SER lib_6_9')


PROBE = r"""
cbuffer Test : register(b0) { uint TestCase; }
RWByteAddressBuffer ReservoirCurrent : register(u0);
static uint4 ReflectionExtent, ReSTIRState;
static float4 GiParameters, ReSTIRParameters;
static float depthValue;
static float2 velocity;
struct FakeDepth { float Load(int3 pixel) { return depthValue; } };
struct FakeVelocity { float4 Load(int3 pixel) { return float4(0, 0, velocity); } };
static FakeDepth ReflectionDepth;
static FakeVelocity GiVelocity;

@CLEAR@
@PIXEL@
@TRACE@
    ReservoirCurrent.Store(68u, 1u); // reaching the visible trace path, no ray query here
}
bool ReSTIRVisiblePoint(uint2 pixel, out float3 position, out float3 normal, out float viewDepth) {
    position = 0; normal = 0; viewDepth = 1;
    return true; // isolate the pre-load checks from geometry
}
@TEMPORAL@
    ReservoirCurrent.Store(72u, 1u); // would convert previous UV and load history
}

[numthreads(1,1,1)] void main() {
    ReflectionExtent = uint4(3, 1, TestCase == 3 ? 1 : 0, 0);
    ReSTIRParameters = float4(TestCase != 5 ? 1.0 : 0.0, 0, 0, 0);
    bool checkerboard = TestCase == 2 || TestCase == 3 || TestCase == 4 || TestCase == 10;
    GiParameters = float4(0, 0, checkerboard ? 1.0 : 0.0, 0);
    ReSTIRState = uint4(TestCase != 9, checkerboard ? 2 : 3, 0, 0);
    uint x = checkerboard ? 1u : 0u;
    if (TestCase == 4) x = 2u; // padded compute group, outside the reservoir
    if (TestCase == 10) ReflectionExtent.z = 1;
    depthValue = TestCase == 1 || TestCase == 5 || TestCase == 6 ? 0.0 : 0.5;
    if (TestCase == 6) ReSTIRState.y = 0;
    velocity = 0;
    if (TestCase == 7) velocity.x = asfloat(0x7fc00000u);
    if (TestCase == 8) velocity.y = asfloat(0x7f800000u);
    if (TestCase == 10) velocity.x = 0.25; // otherwise UV alone would reject this invalid pixel
    if (TestCase == 11) velocity.y = -1;

    [unroll] for (uint i = 0; i < 20; ++i) ReservoirCurrent.Store(i * 4, 0x3c003c00u);
    if (TestCase < 7) TraceDiffusePixel(uint3(x, 0, 0));
    else ReSTIRTemporal(uint3(x, 0, 0));
}
"""

if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--compile', action='store_true')
    if parser.parse_args().compile:
        compile_kernels()
    else:
        test_reservoir()
