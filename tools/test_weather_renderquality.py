"""Exercise real renderer weather settings, legacy compatibility and packed values without DX12."""
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def test_weather_renderquality():
    with tempfile.TemporaryDirectory() as d:
        tmp = Path(d)
        # Only unrelated platform and vector types are mocked; production state and packing are real.
        (tmp / 'DirectXMath.h').write_text('''#pragma once
#include <cstring>
namespace DirectX {
struct XMFLOAT3 { float x,y,z; };
struct XMFLOAT4 { float x,y,z,w; };
}
inline unsigned GetEnvironmentVariableA(const char*, char*, unsigned) { return 0; }
''')
        editor = (ROOT / 'source/editor/editorsettings.cpp').read_text(encoding='utf-8-sig')
        keys = [line.strip() for line in editor.splitlines() if line.strip().startswith('field("weather.')]
        assert len(keys) == 11, keys
        (tmp / 'weather_config_fields.inl').write_text('\n'.join(keys))
        exe = tmp / ('weather.exe' if os.name == 'nt' else 'weather')
        src = ROOT / 'tools/weather_renderquality_fixture.cpp'
        if os.name == 'nt':
            cmd = [os.environ.get('CXX','cl'), '/nologo','/std:c++20','/EHsc',f'/I{tmp}',f'/I{ROOT / "source"}',str(src),f'/Fe:{exe}']
        else:
            cmd = [os.environ.get('CXX','c++'), '-std=c++20','-Wall','-Wextra','-Werror','-O2','-I',str(tmp),'-I',str(ROOT/'source'),str(src),'-o',str(exe)]
        subprocess.run(cmd, cwd=tmp, check=True)
        subprocess.run([str(exe)], cwd=tmp, check=True)

if __name__ == '__main__':
    test_weather_renderquality()
