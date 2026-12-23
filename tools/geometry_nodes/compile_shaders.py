"""Geometry Nodes の HLSL を glslang で SPIR-V にする（Vulkan での検証専用。製品のビルドは DXC）。

レジスターは t0.. → 0..、u0.. → 16..、b0 → 32 の binding に写す。
noise.hlsl は glslang が解釈できない名前空間だけを機械的に外す（式は変えない）。
"""
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
HLSL = ROOT / 'shader/hlsl'


def flatten_noise(text):
    out = []
    for name in ('NoiseHashConstants', 'TextureNoise'):
        start = text.index('namespace ' + name)
        first = text.index('{', start)
        depth, end = 1, first
        while depth:
            end += 1
            depth += {'{': 1, '}': -1}.get(text[end], 0)
        out.append(text[first + 1:end])
    prefix = text[:text.index('namespace NoiseHashConstants')]
    body = re.sub(r'\b(NoiseHashConstants|TextureNoise)::', '', '\n'.join(out))
    return prefix + body + '\n#endif\n'


def expand(path, seen):
    if path.name in seen:
        return ''
    seen.add(path.name)
    text = path.read_text(encoding='utf-8-sig')
    if path.name == 'noise.hlsl':
        text = flatten_noise(text)
    text = re.sub(r'\b(NoiseHashConstants|TextureNoise)::', '', text)
    return re.sub(r'^\s*#include "([^"]+)"', lambda m: expand(path.parent / m.group(1), seen), text, flags=re.M)


def compile_one(path, stage, entry, output, work):
    text = expand(path, set())
    text = re.sub(r'register\(u(\d+)\)', lambda m: f'register(u{int(m[1]) + 16})', text)
    text = re.sub(r'register\(b(\d+)\)', lambda m: f'register(b{int(m[1]) + 32})', text)
    source = work / f'{output.stem}.hlsl'
    source.write_text(text, encoding='utf-8')
    result = subprocess.run(['glslangValidator', '-D', '-V', '--target-env', 'vulkan1.2', '-S', stage, '-e', entry, '--source-entrypoint', entry,
                             str(source), '-o', str(output)], capture_output=True, text=True)
    if result.returncode:
        return f'{path.name} {entry}\n{result.stdout}{result.stderr}'
    check = subprocess.run(['spirv-val', '--target-env', 'vulkan1.2', '--scalar-block-layout', str(output)], capture_output=True, text=True)
    return f'{path.name} {entry} (spirv-val)\n{check.stdout}{check.stderr}' if check.returncode else ''


def main(output):
    from concurrent.futures import ThreadPoolExecutor
    output.mkdir(parents=True, exist_ok=True)
    jobs = [(p, 'comp', 'main', output / f'{p.stem}.spv') for p in sorted(HLSL.glob('GeometryNodes*CS.hlsl'))]
    tool = Path(__file__).parent / 'preview.hlsl'
    if tool.exists():
        for entry in re.findall(r'^\S+ ((?:VS|PS)_\w+)\(', tool.read_text(encoding='utf-8'), flags=re.M):
            jobs.append((tool, 'vert' if entry.startswith('VS') else 'frag', entry, output / f'{entry}.spv'))
    with ThreadPoolExecutor() as pool:
        errors = [e for e in pool.map(lambda j: compile_one(*j, output), jobs) if e]
    for e in errors:
        print(e)
    print(f'{len(jobs) - len(errors)} / {len(jobs)} shaders compiled')
    return 1 if errors else 0


if __name__ == '__main__':
    sys.exit(main(Path(sys.argv[1])))
