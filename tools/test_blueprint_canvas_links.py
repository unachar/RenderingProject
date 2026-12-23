"""Actual DrawCanvas connection setup and wire calls against the frozen engine baseline.
Run: python3 tools/test_blueprint_canvas_links.py [--benchmark]
Uses real Blueprint types/owner lookup; captures Link/Flow, selection and debug time
instead of opening the Windows ImGui/DX12 UI. Timing builds have no pin counters.
"""
from pathlib import Path
import os
import shlex
import subprocess
import tempfile
import sys

root = Path(__file__).resolve().parents[1]
path = 'source/editor/unablueprintwindow.cpp'
source = (root / path).read_text(encoding='utf-8-sig')
baseline = subprocess.check_output(
    ['git', 'show', f'c1b43e0c291d6e32f1c37706b0f22e5d5dea1f00:{path}'], cwd=root).decode('utf-8-sig')
bp = (root / 'source/scripting/unablueprint.cpp').read_text(encoding='utf-8-sig')


def between(src, start, end):
    i = src.index(start)
    return src[i:src.index(end, i)]


def block(src, start):
    i = src.index(start)
    depth = 0
    for j in range(src.index('{', i), len(src)):
        depth += (src[j] == '{') - (src[j] == '}')
        if depth == 0:
            return src[i:j+1]
    raise ValueError(start)


def draw(src, name):
    canvas = block(src, 'void DrawCanvas(')
    structs = between(src, 'struct FrameContext', 'const char* PinLabel')
    # Count every candidate pin visited in the production batched scan.
    structs = structs.replace('Connected.find(pin.Id)', '(VISIT_PIN(), Connected.find(pin.Id))')
    setup = between(canvas, 'FrameContext frame', 'GraphVisuals::PushCanvasStyle')
    wires = between(canvas, 'std::unordered_set<uint32_t> selected;', '// 線をつなぐ')
    return ('namespace ' + name + ' {\n' + structs +
            '\nvoid Run(BP::Graph& graph) {\nUna::ScriptRuntimeInstance* runtime = nullptr;\n' +
            setup + '\nif (checkMembership) { for(auto id : queryIds) membership.push_back(frame.Connected.count(id)); }\n' +
            wires + '\n}\n}\n')


lookup = (block(bp, 'Node* Graph::FindPinOwner(') + '\n' + block(bp, 'const Node* Graph::FindPinOwner(')
          ).replace('if (pin.Id == pinId)', 'if ((VISIT_PIN(), pin.Id == pinId))')
# Array pins share the colour of their element type.
lookup += '\n' + '\n'.join(block(bp, start) for start in (
    'PinType FromValueType(', 'ValueType ToValueType(', 'bool IsArrayPinType(', 'PinType ArrayElementPinType('))
fixture = (root / 'tools/blueprint_canvas_links_fixture.cpp.in').read_text()
program = (fixture.replace('/* lookup */', 'namespace Una::Blueprint {\n' + lookup + '\n}')
           .replace('/* color */', block(source, 'ImVec4 PinColorVec('))
           .replace('/* draws */', draw(baseline, 'before') + draw(source, 'after')))
with tempfile.TemporaryDirectory() as temp:
    t = Path(temp)
    (t / 'canvas.cpp').write_text(program, encoding='utf-8')
    (t / 'DirectXMath.h').write_text('namespace DirectX { struct XMFLOAT4 {float x,y,z,w;}; }\n')
    for defines in ([['-DCOUNT_PIN_VISITS'], []] if '--benchmark' in sys.argv else [['-DCOUNT_PIN_VISITS']]):
        subprocess.run([os.environ.get('CXX', 'c++'), '-std=c++17', '-O2', '-Wall', '-Wextra', '-Werror',
                        *defines, *shlex.split(os.environ.get('CXXFLAGS', '')), '-I', temp, '-I', str(root / 'source/scripting'),
                        str(t / 'canvas.cpp'), '-o', str(t / 'canvas')], check=True)
        subprocess.run([str(t / 'canvas')], check=True)
