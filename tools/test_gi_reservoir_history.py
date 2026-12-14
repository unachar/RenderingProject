"""Run the ReSTIR GI history gate and command recording on a stub command list (VS or c++)."""
import os
from pathlib import Path
import subprocess
import tempfile

SOURCE = Path(__file__).resolve().parents[1] / 'source/rendering/rayreflections.cpp'


def fixture(source):
    def block(a, b, after=0):
        i = source.index(a, after)
        return source[i:source.index(b, i)]

    # Use the same history state, constant packing, ping-pong and dispatch code as Execute.
    return r'''
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <string>
using UINT = uint32_t;
''' + block('    bool g_ReSTIRHistoryValid', '    RadianceCache g_Cache;') + r'''
UINT g_ReservoirCurrent = 0;
struct Handle { char id; char Get() const { return id; } };
Handle g_Reservoirs[2]{{'0'}, {'1'}}, g_ReSTIRTemporal{'T'}, g_ReSTIRSpatial{'S'}, g_ReSTIRSpatialTelemetry{'P'};
struct CD3DX12_RESOURCE_BARRIER { static char UAV(char resource) { return resource; } };
using D3D12_RESOURCE_BARRIER = char;
struct Recorder {
    UINT width, height;
    std::string events;
    void ResourceBarrier(UINT n, const char* resources) { events.append(resources, n); }
    void SetPipelineState(char id) { events += id; }
    void Dispatch(UINT x, UINT y, UINT z) {
        assert(x == (width + 7) / 8 && y == (height + 7) / 8 && z == 1);
        events += '!';
    }
};
namespace RenderProfiler { struct ScopedEvent { ScopedEvent(const char*, Recorder*) {} void Finish() {} }; }
namespace RenderCulling {
    struct Settings { float ReflectionRoughnessCutoff = .5f; };
    Settings GetSettings() { return {}; }
}
void step(UINT seq, float giDistance, bool expected, bool reset = false, bool restir = true, bool abortFrame = false)
{
    struct { UINT Sequence; bool ResetHistory; } nrdFrame{seq, reset};
    struct { bool ReSTIRSpatialVisibility = true; } quality;
    struct { struct { UINT x, y, z, w; } ReSTIRState; } constants{};
    struct { UINT Height = 1079; Handle GiNoisy{'G'}; } frame;
    const bool instrumented = (seq & 1) != 0;
    const float resamplingMode = (seq & 2) ? 2.f : 1.f;
    const bool reflectionCheckerboard = false;
    const UINT reservoirWidth = 959;
    Recorder log{reservoirWidth, frame.Height, {}};
    auto* commands = &log;
    const UINT slot = g_ReservoirCurrent;
''' + block('    if (!restir || nrdFrame.ResetHistory', '    float resamplingMode =') + block(
        '    constants.ReSTIRState = {', '    constants.CacheParameters =') + r'''
    if (abortFrame) return; // resource preparation failed after setup but before dispatch
''' + block('        if (restir)', '        if (cacheEnabled)', source.index('        g_NeuralGiSequence =')) + r'''
    assert(constants.ReSTIRState.x == UINT(expected));
    assert(g_ReservoirCurrent == (slot ^ UINT(restir)));
    // Trace always orders both UAVs before Spatial. Only a Temporal write needs another barrier.
    const std::string reservoir(1, g_Reservoirs[slot].Get());
    std::string events;
    if (restir) {
        events = reservoir + "G";
        if (expected) events += "T!" + reservoir;
        events += instrumented ? "P!" : "S!";
    }
    assert(log.events == events);
}
int main()
{
    step(1, 40, false);
    step(2, 40, true);
    step(3, 10, false); // old hit may now be out of range
    step(4, 10, true);
    step(5, 40, false); // old sky miss may now hit
    step(6, 32, false); // consecutive distance changes
    step(7, 32, true);
    step(8, 32, false, /*reset=*/true);
    step(9, 32, true);
    step(10, 32, false, false, /*restir=*/false);
    step(11, 32, false);
    step(12, 32, true, false, true, /*abortFrame=*/true);
    step(13, 32, false); // global camera history advanced, but GI did not
    step(14, 32, true);
    step(14, 32, false); // repeated sequence is not the previous frame
    step(UINT32_MAX, 32, false);
    step(0, 32, true); // unsigned sequence wrap is continuous
}
'''


def test_reservoir_history():
    with tempfile.TemporaryDirectory(prefix='gi_history_') as tmp:
        path = Path(tmp) / 'history.cpp'
        path.write_text(fixture(SOURCE.read_text(encoding='utf-8')), encoding='utf-8')
        exe = path.with_suffix('.exe')
        cmd = (['cl', '/nologo', '/EHsc', '/std:c++20', '/utf-8', path, f'/Fe:{exe}']
               if os.name == 'nt' else ['c++', '-std=c++20', path, '-o', exe])
        subprocess.run(cmd, cwd=tmp, check=True)
        subprocess.run([exe], cwd=tmp, check=True)
    print('PASS: ReSTIR GI trace distance, gaps, reset, dispatch and barrier order')


if __name__ == '__main__':
    test_reservoir_history()
