"""Compile a material graph test shader to SPIR-V with glslang (tests only; the engine uses DXC).

  compile_material_shader.py input.hlsl output.spv

glslang cannot copy textures into locals or read a program texture as a buffer, so those few expressions are
rewritten. The node formulas themselves are compiled as they are in shader/hlsl.
"""
import re
import sys
import tempfile
from pathlib import Path

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'geometry_nodes'))
import compile_shaders


def rewrite(text):
    text = re.sub(r'^\s*#line .*$', '', text, flags=re.M)
    text = re.sub(r'Texture2D<float4> program = MG_VM_PROGRAM_TEXTURE;', '', text)
    text = text.replace('program.Load(', 'LoadProgram(')
    text = re.sub(r'\bLoadMaterialTexture\((?:\([^()]*\)|[^()])*\)', 'AssetTexture', text)
    text = re.sub(r'Texture2D(<float4>)? source = AssetTexture;', '', text)
    text = re.sub(r'\bsource\b', 'AssetTexture', text)
    # HLSL fmod keeps the sign of the dividend; glslang emits OpFMod, which does not.
    text = re.sub(r'\bfmod\(', 'TruncatedMod(', text)
    # The preprocessor of glslang rejects stringised includes that are never reached.
    return re.sub(r'^\s*#include MG_\w+\s*$', '', text, flags=re.M)


def main(source, output):
    text = rewrite(compile_shaders.expand(source, set()))
    with tempfile.TemporaryDirectory() as folder:
        flat = Path(folder) / 'flat.hlsl'
        flat.write_text(text, encoding='utf-8')
        output.with_suffix('.flat.hlsl').write_text(text, encoding='utf-8')
        error = compile_shaders.compile_one(flat, 'comp', 'main', output, Path(folder))
    if error:
        print(error)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main(Path(sys.argv[1]), Path(sys.argv[2])))
