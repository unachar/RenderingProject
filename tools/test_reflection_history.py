"""Regression checks for reflection history capture. Run from a project checkout with DXC restored."""
from pathlib import Path
import os
import re
import subprocess
import tempfile
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[1]
SHADER = ROOT / 'shader/hlsl/RayReflectionsCS.hlsl'
VERSION = ET.parse(ROOT / 'config/msbuild/Directory.Build.props').findtext('.//{*}DirectXShaderCompilerPackageVersion')
DXC = os.environ.get('DXC') or ROOT / f'packages/Microsoft.Direct3D.DXC.{VERSION}/build/native/bin/x64/dxc.exe'


def test_mode_policy():
    # One-frame history has the opposite checkerboard parity. Choose NRD's
    # checkerboard path as configured, but skip Adaptive allocation/reuse/capture.
    source = (ROOT / 'source/rendering/rayreflections.cpp').read_text(encoding='utf-8')
    mode = re.search(r'const bool adaptive = ([^;]+);', source)
    assert mode, 'Missing Adaptive eligibility'
    assert re.search(r'!reflectionCheckerboard\s*&&.*EnsureAdaptiveHistory', mode[1], re.DOTALL), mode[1]
    assert re.search(r'const bool reuse = adaptive && g_AdaptiveValid', source)
    assert re.search(r'if \(adaptive\)\s*\{[^{}]+CopyResource\(g_AdaptiveRadiance', source)
    assert re.search(r'if \(adaptive\)\s*\{[^{}]+bind\(g_AdaptiveCapture', source)


def test_result_coverage():
    # A full-width allocation can contain packed samples, so recreating the
    # denoiser and accepting it for dispatch must use the same layout check.
    source = (ROOT / 'source/rendering/rayreflections.cpp').read_text(encoding='utf-8')
    caller = (ROOT / 'source/rendering/raytracing.cpp').read_text(encoding='utf-8')
    setup = source.index('bool RayReflections::Execute(')
    trace = source.index('traceProfile.Finish();', setup)
    gi = source.index('if (RendererSettings::GetRealtimeGiEnabled())', trace)
    resolve = source[trace:gi]
    assert 'g_ReflectionSampling = {};' in source[setup:trace]
    assert 'g_DenoiserCheckerboard == g_ReflectionCheckerboard' in resolve
    assert 'if (!matchesLayout())' in resolve
    assert 'filtered = matchesLayout() && g_Denoiser->Execute(' in resolve
    assert 'g_Denoiser->GetDispatchCount() != 0' in resolve

    # Raw full resolution is a usable fallback, but skipped columns must not
    # reach either a deferred reader or capture until composition fills them.
    raw = resolve.index('g_ReflectionSampling.ResultReady = !g_ReflectionCheckerboard;')
    compose = resolve.index('bind(g_Compose.Get());')
    assert raw < resolve.index('if (filtered)') < compose < resolve.index('g_ReflectionSampling.ResultReady = true;')
    assert 'return g_ReflectionSampling.ResultReady ? g_Frames[g_LastFrame].Result.Get() : nullptr;' in source
    assert re.search(r'g_ReflectionsActive = radianceReady && ReflectionsRequested\(\) &&\s*'
                     r'RayReflections::GetReflectionSamplingLayout\(\).ResultReady;', caller)
    assert 'g_GiActive = radianceReady && RendererSettings::GetRealtimeGiEnabled() && RayReflections::IsGiActive();' in caller


def test_raw_capture():
    # Both dispatch paths must finish before capturing RGB and signed hit distance.
    # OptiX and NRD overwrite the result with display radiance.
    source = (ROOT / 'source/rendering/rayreflections.cpp').read_text(encoding='utf-8')
    copy = 'commands->CopyResource(g_AdaptiveRadiance.Get(), frame.Result.Get());'
    assert source.count(copy) == 1
    capture = source.index(copy)
    assert max(source.index('rayCommands->DispatchRays(&rays)'),
               source.index('commands->Dispatch((traceWidth + 7)')) < capture
    assert capture < min(source.index('g_OptixReflections->Execute'), source.index('bind(g_Compose.Get())'))
    assert source.index('bind(g_AdaptiveCapture.Get())') < source.index('g_AdaptiveValid = true;')


def test_guide_capture():
    # A zero guide must be rejected before the paired history sample can be read.
    code = SHADER.read_text(encoding='utf-8')
    assert code.index('historyNormalAgreement >= .995') < code.index('signal = AdaptiveRadiance.Load')
    with tempfile.TemporaryDirectory(prefix='reflection_history_') as tmp:
        for nrd in (0, 1):
            subprocess.run([DXC, '-T', 'cs_6_5', '-E', 'CaptureAdaptiveGuide', '-D', f'USE_NRD={nrd}',
                            '-I', ROOT / 'External/RTXDI/Include', '-HV', '2021', '-O3',
                            '-Fo', Path(tmp) / 'guide.cso', SHADER], check=True)
            print(f'CaptureAdaptiveGuide USE_NRD={nrd} OK')


def test_roughness_boundary():
    # Same plane, same normal. Reprojection across the roughness cutoff must
    # reject both object -> sky and sky -> object, even within the depth tolerance.
    code = SHADER.read_text(encoding='utf-8')
    policy = code[code.index('bool ReflectionSkyOnly('):code.index('bool AdaptiveReflection(')]
    accept = code[code.index('    const float previousDepth = AdaptiveSignedDepth('):
                  code.index('    [branch] if (neural)', code.index('bool AdaptiveReflection('))]
    capture = code[code.index('uint ReflectionColumnParity'):code.index('#if !defined(REFLECTION_SER)')]
    capture = capture.replace('ReflectionMaterial.Load(int3(id.xy, 0))', 'material')
    capture = capture.replace('ReflectionNormal.Load(int3(id.xy, 0))', 'float4(.5, .5, 1, 0)')
    capture = capture.replace('ReflectionDepth.Load(int3(id.xy, 0))', 'sourceDepth')
    capture = capture.replace('AdaptiveGuideOut[id.xy]', 'guide')
    with tempfile.TemporaryDirectory(prefix='reflection_cutoff_') as tmp:
        src = Path(tmp) / 'cutoff.hlsl'
        src.write_text('''
static uint4 ReflectionExtent = uint4(4, 4, 0, 0), ReSTIRState;
static float4 material, guide, AdaptiveSampling;
static float sourceDepth;
''' + policy + capture + '''
bool Reuse(float sourceR, float roughness, uint prevLimit, uint currLimit, float z) {
    ReSTIRState.w = prevLimit;
    material.y = sourceR;
    sourceDepth = z;
    CaptureAdaptiveGuide(uint3(0, 0, 0));
    ReSTIRState.w = currLimit;
    float3 ndc = float3(0, 0, z), normal = float3(0, 0, 1);
    float tolerance = max(2e-5, abs(z) * .005);
''' + accept + '''
    return true;
}
RWTexture2D<uint> Errors;
[numthreads(1,1,1)] void Probe() {
    AdaptiveSampling.z = .2;
    uint errors = Reuse(.25, .8, 500, 500, .1) + Reuse(.8, .25, 500, 500, .1);
    errors += Reuse(.8, .8, 500, 800, 1e-5) + Reuse(.8, .8, 800, 500, 1e-5);
    errors += !Reuse(.5, .5, 500, 500, .1) + !Reuse(.8, .8, 500, 500, .1);
    errors += Reuse(.8, .8, 500, 500, 0) + !Reuse(1, 1, 999, 1000, .1);
    errors += Reuse(1, 1, 998, 999, .1) + Reuse(1, 1, 999, 998, .1);
    // Reproject a polished stripe onto a rough one without changing the sky mode.
    // Check both lower bounds, including when the sky approximation is disabled.
    errors += Reuse(.02, .4921875, 500, 500, .1) + Reuse(.1875, .375, 1000, 1000, 1e-5);
    errors += !Reuse(.2, .25, 500, 500, .1) + !Reuse(.375, .4921875, 500, 500, .1);
    AdaptiveSampling.z = .38;
    errors += Reuse(.375, .4921875, 500, 500, .1) + Reuse(.02, .75, 1000, 1000, .1);
    errors += !Reuse(.38, .5, 500, 500, .1) + !Reuse(.75, .75, 1000, 1000, .1);
    Errors[uint2(0, 0)] = errors;
}
''', encoding='utf-8')
        asm = src.with_suffix('.ll')
        subprocess.run([DXC, '-T', 'cs_6_5', '-E', 'Probe', '-HV', '2021', '-O3',
                        '-Fo', src.with_suffix('.cso'), '-Fc', asm, src], check=True)
        store, = [s for s in asm.read_text().splitlines() if 'call void @dx.op.textureStore' in s]
        assert 'i32 undef, i32 0,' in store, store
        print('Adaptive reflection roughness boundary OK')


def test_checkerboard_coverage():
    # Constant-fold the production capture for a three-column viewport. Rows 0/1
    # use phase 0, rows 2/3 phase 1 and rows 4/5 full-resolution sampling.
    with tempfile.TemporaryDirectory(prefix='reflection_coverage_') as tmp:
        _check_coverage(Path(tmp))


def _check_coverage(tmp):
    code = SHADER.read_text(encoding='utf-8')
    assert 'pixel.x = 2 * pixel.x + ReflectionColumnParity(pixel.y);' in code
    policy = code[code.index('bool ReflectionSkyOnly('):code.index('bool AdaptiveReflection(')]
    capture = code[code.index('uint ReflectionColumnParity'):code.index('#if !defined(REFLECTION_SER)')]
    # Traceable material: isolate the checkerboard mask from roughness rejection.
    capture = capture.replace('ReflectionMaterial.Load(int3(id.xy, 0))', 'float4(0, .5, 0, 0)')
    src = tmp / 'probe.hlsl'
    src.write_text('''
Texture2D<float4> ReflectionNormal;
Texture2D<float> ReflectionDepth;
RWTexture2D<float4> AdaptiveGuideOut;
static uint4 ReflectionExtent, ReSTIRState;
static const float4 AdaptiveSampling = float4(1, 1, .2, 0);
''' + policy + capture + '''
[numthreads(1,1,1)] void Probe() {
    [unroll] for (uint y = 0; y < 6; ++y) {
        ReflectionExtent = uint4(3, 6, (y / 2u) & 1u, 0);
        ReSTIRState = uint4(0, 0, 0, (y < 4u ? 0x10000u : 0u) | 900u);
        [unroll] for (uint x = 0; x < 3; ++x) {
            CaptureAdaptiveGuide(uint3(x, y, 0));
        }
    }
}
''', encoding='utf-8')
    asm = tmp / 'probe.ll'
    subprocess.run([DXC, '-T', 'cs_6_5', '-E', 'Probe', '-HV', '2021', '-O3',
                    '-Fo', tmp / 'probe.cso', '-Fc', asm, src], check=True)
    writes = {}
    for line in asm.read_text(encoding='utf-8').splitlines():
        if 'call void @dx.op.textureStore' in line:
            coords = re.search(r'i32 (\d+), i32 (\d+), i32 undef', line)
            assert coords, line
            xy = tuple(map(int, coords.groups()))
            writes[xy] = len(re.findall(r'float 0\.0+e\+00', line)) == 4
    expected = {(x, y): y < 4 and x % 2 != (y + y // 2) % 2 for y in range(6) for x in range(3)}
    assert writes == expected, writes
    print('Checkerboard coverage OK')


if __name__ == '__main__':
    test_mode_policy()
    test_result_coverage()
    test_raw_capture()
    test_guide_capture()
    test_roughness_boundary()
    test_checkerboard_coverage()
