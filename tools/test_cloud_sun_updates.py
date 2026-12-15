"""Replay the actual CloudRenderer sun dispatch with a recording command list (C++20)."""
import os
from pathlib import Path
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[1]
CLOUD = ROOT / 'source/rendering/cloud'


def test_cloud_sun_updates():
    src = (CLOUD / 'cloudrenderer.cpp').read_text(encoding='utf-8-sig')

    def section(start, stop):
        first = src.index(start)
        return src[first:src.index(stop, first)]

    fixture = (ROOT / 'tools/cloud_sun_updates_fixture.cpp.in').read_text(encoding='utf-8')
    for marker, code in {
        '@CONSTANTS@': section('    struct LayerConstants', '    struct FrameResources'),
        '@STATE@': section('    constexpr UINT kSunVolumeUpdateFrames', '    ComPtr<ID3D12PipelineState> g_RaymarchPso'),
        '@DISPATCH@': section('    SunVolumeLayout MakeSunVolumeLayout', '    void FillSimulationConstants'),
    }.items():
        fixture = fixture.replace(marker, code)

    with tempfile.TemporaryDirectory(prefix='cloud_sun_') as directory:
        work = Path(directory)
        (work / 'test.cpp').write_text(fixture, encoding='utf-8')
        cxx = os.environ.get('CXX', 'cl' if os.name == 'nt' else 'c++')
        if Path(cxx).stem.lower() in ('cl', 'clang-cl'):
            args = ['/nologo', '/std:c++20', '/EHsc', '/utf-8', '/I', CLOUD, 'test.cpp']
        else:
            args = ['-std=c++20', '-O2', '-I', CLOUD, 'test.cpp', '-o', 'test.exe']
        subprocess.run([cxx, *args], cwd=work, check=True)
        subprocess.run([work / 'test.exe'], cwd=work, check=True)


if __name__ == '__main__':
    test_cloud_sun_updates()
