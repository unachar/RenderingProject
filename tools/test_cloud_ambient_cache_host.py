"""Check the real cloud ambient cache key, queue policy and static bindings.

Set CXX to a C++17 compiler or use a VS developer prompt on Windows.
The test does not create a D3D12 device.
"""
import os
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
RENDERING = ROOT / 'source/rendering'


def source(path):
    return re.sub(r'/\*.*?\*/|//[^\n]*', '', path.read_text(encoding='utf-8-sig'), flags=re.S)


def compact(text):
    return re.sub(r'\s+', '', text)


def between(text, first, last):
    start = text.index(first)
    return text[start:text.index(last, start)]


def test_cloud_ambient_cache_host():
    host = source(RENDERING / 'atmospherelut.h')
    cloud = compact(source(RENDERING / 'cloud/cloudrenderer.cpp'))
    state = compact(source(RENDERING / 'rendererstate.h'))
    reader = compact(source(ROOT / 'shader/hlsl/CloudCommon.hlsli'))
    producer = compact(source(ROOT / 'shader/hlsl/AtmosphereLutCS.hlsl'))
    key = re.search(r'const\s+uint64_t\s+ambientSignature\s*=\s*(.*?);', host, re.S)
    assert key, 'Cloud ambient must have a separate signature'
    shared_key = between(host, 'auto hashFloat', 'uint64_t skySignature')

    # Do not move the existing sky tables or alias the new slots with sun/quality.
    assert 'g_kATMOSPHERE_LUT_DESCRIPTOR_COUNT=3*g_kFRAME_COUNT+3;' in state
    assert 'g_kCLOUD_SKY_AMBIENT_SRV=g_kCLOUD_SUN_UAV+1;' in state
    assert 'g_kCLOUD_SKY_AMBIENT_NULL_SRV=g_kCLOUD_SKY_AMBIENT_SRV+1;' in state
    assert 'static_assert(g_kCLOUD_SKY_AMBIENT_NULL_SRV<g_kQUALITY_DESCRIPTOR_START)' in state
    assert 'CloudSkyAmbientLut:register(t41,space1);' in reader
    assert '[numthreads(16,1,1)]voidBuildCloudSkyAmbient(' in producer
    assert 'Output0:register(u0);' in producer
    assert 'ranges[10].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV,1,41,1);' in cloud
    assert 'params[12].InitAsDescriptorTable(1,&ranges[10],D3D12_SHADER_VISIBILITY_PIXEL);' in cloud
    assert 'GetCloudSkyAmbientSrv()' in cloud
    assert '12,skyAmbient.ptr?skyAmbient:Gpu(RendererState::g_kCLOUD_SKY_AMBIENT_NULL_SRV)' in cloud
    assert 'CreateShaderResourceView(nullptr,&nullSkyAmbient,Cpu(RendererState::g_kCLOUD_SKY_AMBIENT_NULL_SRV))' in cloud
    assert cloud.index('12,skyAmbient.ptr?') < cloud.index('commands->SetPipelineState(g_RaymarchPso')

    normalized = compact(host)
    update = between(normalized, 'staticvoidUpdate(', 'staticD3D12_GPU_DESCRIPTOR_HANDLEGetCloudSkyAmbientSrv(')
    record = between(update, 'autorecordCloudSkyAmbient=', 'if(reuseSky)')
    assert 'kCloudSkyAmbientWidth=16,kCloudSkyAmbientHeight=2;' in normalized
    assert 'WriteRegion(kCloudSkyAmbientRegion,s_TransmittanceLut.Get(),s_MultiScatterLut.Get(),s_CloudSkyAmbientLut.Get(),' in normalized
    assert record.index('D3D12_RESOURCE_STATE_UNORDERED_ACCESS') < record.index('graphicsList->Dispatch(1,kCloudSkyAmbientHeight,1)')
    assert record.index('graphicsList->Dispatch(1,kCloudSkyAmbientHeight,1)') < record.index('D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE')
    assert 's_QueueState.RecordGraphicsBuild(false,submission)' in record
    assert record.index('s_QueueState.RecordGraphicsBuild(false,submission)') < record.index('s_LastCloudSkyAmbientSignature=ambientSignature')
    assert 'if(reuseSky&&!buildCloudSkyAmbient)' in update
    assert 'if(reuseSky){recordCloudSkyAmbient();' in update
    for last_sky_step, end in [('s_GraphExecutor->Execute(graph,slot)', 'ID3D12GraphicsCommandList*list=allowAsync'),
                               ('AsyncCompute::Submit(graphicsQueue)', None)]:
        after = update if end is None else update[:update.index(end)]
        assert 'recordCloudSkyAmbient();' in after[after.index(last_sky_step):]

    # Compile the exact production hash expressions and exact cross-queue guard,
    # with unrelated D3D state replaced by plain scalars.
    fixture = r'''
#include "atmospherelutqueuestate.h"
#include <cassert>
#include <cstdint>
#include <cstring>
using std::uint64_t;
using std::memcpy;
struct Vec { float x, y, z, w; };
struct Constants { Vec SunDirection, Coefficients, Parameters; };
uint64_t Key(Constants constants) {
    const Vec sun = constants.SunDirection;
    @SHARED_KEY@
    return @AMBIENT_KEY@;
}
int main() {
    const Constants initial{{1,.05,0,0}, {.42,.075,.36,.65}, {2,1,.1,0}};
    const auto key = Key(initial);
    auto c = initial; c.Parameters.x = 10000; assert(Key(c) == key);
    c = initial; c.SunDirection.x = 0; c.SunDirection.z = 1; assert(Key(c) == key);
    c = initial; c.SunDirection.y = .049f; assert(Key(c) != key);
    c = initial; c.Coefficients.x *= 2; assert(Key(c) != key);
    c = initial; c.Coefficients.y *= 2; assert(Key(c) != key);
    c = initial; c.Coefficients.z *= 2; assert(Key(c) != key);
    c = initial; c.Coefficients.w *= .5f; assert(Key(c) != key);
    c = initial; c.Parameters.y = 0; assert(Key(c) != key);
    c = initial; c.Parameters.z *= .5f; assert(Key(c) != key);

    AtmosphereLutQueueState<3> q;
    q.RecordGraphicsBuild(false, 10); // Ambient still reads the shared sources.
    assert(!q.CanBuildAsync(1, true, 9));
    assert(q.CanBuildAsync(1, false, 9));
    assert(q.CanBuildAsync(1, true, 10));
    q.RecordGraphicsBuild(true, 11);  // Sky main pass writes; ambient reads in same submission.
    q.RecordGraphicsBuild(false, 11);
    assert(!q.CanBuildAsync(2, false, 10));
    assert(q.CanBuildAsync(2, true, 11));
    q.RecordSkySample(0, 12);        // A later frame reused a displayed sky slot.
    assert(!q.CanBuildAsync(0, false, 11));
    assert(q.CanBuildAsync(1, false, 11));
}
'''.replace('@SHARED_KEY@', shared_key).replace('@AMBIENT_KEY@', key[1])
    with tempfile.TemporaryDirectory(prefix='cloud_ambient_host_') as directory:
        work = Path(directory)
        (work / 'test.cpp').write_text(fixture, encoding='utf-8')
        cxx = os.environ.get('CXX', 'cl' if os.name == 'nt' else 'c++')
        if Path(cxx).stem.lower() in ('cl', 'clang-cl'):
            args = ['/nologo', '/std:c++17', '/EHsc', '/utf-8', '/I', str(RENDERING), 'test.cpp']
        else:
            args = ['-std=c++17', '-O2', '-I', str(RENDERING), 'test.cpp', '-o', 'test.exe']
        subprocess.run([cxx, *args], cwd=work, check=True)
        subprocess.run([work / 'test.exe'], cwd=work, check=True)
    print('PASS: cloud ambient bindings, 9 cache-key checks, and 7 queue-order checks')


if __name__ == '__main__':
    test_cloud_ambient_cache_host()
