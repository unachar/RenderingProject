"""Run the production material-program update/record paths on a portable recording device.
Compare ordered barriers, texel bytes, staged sizes and retry/ready state against a full-scan oracle.
"""
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import tempfile


def cut(src, a, b):
    start = src.index(a)
    return src[start:src.index(b, start)]


def test_data_texture_demand():
    tools = Path(__file__).resolve().parent
    src = (tools.parent / 'source/assets/texturemanager.cpp').read_text(encoding='utf-8-sig')
    declarations = cut(src, 'namespace\n{\n    struct DataTexture', '\n\nstruct TextureMipUploadData')
    producer = cut(src, 'void TextureManager::UpdateDataTexture(', 'bool TextureManager::IsDataTextureReady')
    update = src[src.index('void TextureManager::UpdateStreaming('):]
    record = cut(update, '    // データテクスチャ（', '    // マテリアルグラフのライブ更新')
    # Count demand checks, not GPU ops. All recording and queue mutations run unchanged.
    assert record.count('if (texture.Pending.empty()') == 1
    record = record.replace('if (texture.Pending.empty()', '++examined;\n            if (texture.Pending.empty()')
    uninit = src[src.index('void TextureManager::Uninit()'):]
    reset = cut(uninit, '    {\n        lock_guard<mutex> dataLock', '    m_DefaultTexture.Reset();')
    fixture = (tools / 'data_texture_demand_fixture.cpp.in').read_text(encoding='utf-8')
    fixture = fixture.replace('// INSERT_DATA', declarations).replace('// INSERT_PRODUCER', producer)
    fixture = fixture.replace('// INSERT_RECORD', record).replace('// INSERT_RESET', reset)
    cc = os.environ.get('CXX') or ('cl' if shutil.which('cl') else 'c++')
    flags = (['/nologo', '/std:c++20', '/EHsc', '/O2', '/utf-8', '/UNDEBUG']
             if Path(cc).stem.lower() == 'cl' else ['-std=c++20', '-O2', '-o', 'test.exe'])
    with tempfile.TemporaryDirectory() as tmp:
        directory = Path(tmp)
        (directory / 'test.cpp').write_text(fixture, encoding='utf-8')
        subprocess.run([cc, *flags, *shlex.split(os.environ.get('CXXFLAGS', '')), 'test.cpp'],
                       cwd=tmp, check=True)
        subprocess.run([directory / 'test.exe'], cwd=tmp, check=True)


if __name__ == '__main__':
    test_data_texture_demand()
