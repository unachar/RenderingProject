#!/usr/bin/env python3
"""Validate the portable binding contract against the MSBuild assets and real DXIL.

Run with Python, a C++17 compiler, and DXC (DXC=/absolute/path if needed).
This does not create a D3D12 device, root signature, or native PSO.
"""

from pathlib import Path
import os
import re
import shlex
import shutil
import subprocess
import tempfile
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[1]
MSBUILD = {"ms": "http://schemas.microsoft.com/developer/msbuild/2003"}

HOST = r"""
#include "rendering/field/fieldmeshgpupipeline.h"
#include <cstdio>
namespace P = UnifiedField::FieldMeshGpuPipeline;
int main() {
    for (unsigned i = 0; i < static_cast<unsigned>(P::Pass::Count); ++i) {
        const auto* spec = P::Describe(static_cast<P::Pass>(i));
        const auto* family = P::Describe(spec->family);
        std::printf("P %s %s %s %u %u %u %u\n", spec->entry, spec->source, spec->cso,
                    spec->threadsX, P::ConstantsRegister, P::ConstantsDwords, family->viewCount);
        for (unsigned j = 0; j < family->viewCount; ++j) {
            const auto v = family->views[j];
            std::printf("V %u %u %u %u %u\n", static_cast<unsigned>(v.kind),
                        v.shaderRegister, v.rootSlot, v.strideBytes, v.rawMinBytes);
        }
    }
    if (P::Describe(P::Pass::Count) || P::Describe(P::Family::Count)) return 1;
}
"""


def run(args, cwd):
    return subprocess.run([str(a) for a in args], cwd=cwd, check=True, text=True, stdout=subprocess.PIPE).stdout


def manifest():
    items = ET.parse(ROOT / "DirectX12.vcxproj").findall(".//ms:DxcShader", MSBUILD)
    found = {}
    for item in items:
        source = item.attrib["Include"].replace("\\", "/")
        if not Path(source).name.startswith("UnifiedFieldMesh"):
            continue
        text = lambda name, default: item.findtext(f"ms:{name}", default, MSBUILD)
        entry = text("EntryPointName", "main")
        output = text("OutputName", Path(source).stem)
        if output in found:
            raise AssertionError(f"Two shader entries share the output {output}")
        found[output] = (source, entry, text("ShaderModel", "6_0"), text("ShaderType", ""))
    return found


def verify_dxil(ir, entry, threads, dimensions, views):
    if f"EntryFunctionName: {entry}" not in ir or f"NumThreads=({threads},1,1)" not in ir:
        raise AssertionError(f"{entry}: incorrect export or group size")
    if "target triple = \"dxil-ms-dx\"" not in ir or "@dx.op.wave" in ir:
        raise AssertionError(f"{entry}: not the scalar DirectX shader")
    if "@dx.op.getDimensions" not in ir:
        raise AssertionError(f"{entry}: the shader no longer validates descriptor dimensions")
    definitions, reflected = ir.split("; Resource Bindings:", 1)
    reflected = reflected.split("target datalayout", 1)[0]
    resources = {}
    for line in reflected.splitlines():
        fields = line.lstrip("; ").split()
        if len(fields) != 7 or not fields[-1].isdigit():
            continue
        name, typ, fmt, dim, _, register, count = fields
        if int(count) != 1 or register in resources:
            raise AssertionError(f"{entry}: non-scalar descriptor range {line}")
        resources[register] = (name, typ, fmt, dim)
    constant_register, dwords = dimensions
    name, typ, *_ = resources.pop(f"cb{constant_register}")
    if typ != "cbuffer" or not re.search(rf"\}} {re.escape(name)};[^\n]*Size:\s*{dwords*4}\b", definitions):
        raise AssertionError(f"{entry}: constants do not match b{constant_register} {dwords} DWORD binding")
    if len(resources) != len(views):
        raise AssertionError(f"{entry}: binding count differs from the root signature")
    for i, (kind, register, slot, stride, raw_min) in enumerate(views, start=1):
        if slot != i:
            raise AssertionError(f"{entry}: non-sequential root table slot {slot}")
        prefix = "t" if kind == 0 else "u"
        name, typ, fmt, dim = resources.pop(f"{prefix}{register}")
        expected = ("texture", "r/o") if kind == 0 else ("UAV", "r/w")
        if kind not in (0, 1, 2) or (typ, dim) != expected or fmt != ("byte" if kind == 2 else "struct"):
            raise AssertionError(f"{entry}: binding type differs at {prefix}{register}")
        if kind == 2:
            value = 20 if "Scan" in name else 16 if "Compact" in name else 8
            if (stride, raw_min) != (0, value):
                raise AssertionError(f"{entry}: raw status ABI differs at {name}")
        else:
            section = f"; Resource bind info for {name}"
            block = definitions.split(section, 1)[1].split("; }\n;", 1)[0]
            if raw_min or not re.search(rf"Size:\s*{stride}\b", block):
                raise AssertionError(f"{entry}: structured stride differs at {name}")


def main():
    chosen = os.environ.get("DXC", "dxc")
    compiler = shutil.which(chosen)
    if not compiler:
        raise SystemExit("Microsoft DXC not found; supply DXC=/path/to/dxc.")
    compiler = str(Path(compiler).resolve())
    cxx = shlex.split(os.environ.get("CXX", "c++"))
    expected = manifest()
    if len(expected) != 8:
        raise AssertionError("Expected eight compiled shader assets")
    with tempfile.TemporaryDirectory(prefix="field-gpu-pipeline-") as work:
        temporary = Path(work)
        cpp = temporary / "contract.cpp"
        cpp.write_text(HOST, encoding="utf-8")
        exe = temporary / "contract"
        run([*cxx, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-pedantic", "-I", ROOT / "source", cpp, "-o", exe], temporary)
        rows = iter(run([exe], temporary).splitlines())
        count = 0
        while (line := next(rows, None)) is not None:
            role, entry, source, cso, threads, cb, dw, n = line.split()
            if role != "P" or Path(cso).parent.as_posix() != "shader/hlsl/build":
                raise AssertionError(f"Unexpected shader contract path: {line}")
            leaf = Path(cso).stem
            if leaf == Path(source).stem or leaf != f"{Path(source).stem}.{entry}":
                raise AssertionError(f"The loader would try to compile an unintended source: {cso}")
            registration = expected.pop(leaf)
            if registration != (source, entry, "6_0", "Compute"):
                raise AssertionError(f"{entry}: differs from MSBuild {registration}")
            bindings = []
            for _ in range(int(n)):
                v, *data = next(rows).split()
                if v != "V":
                    raise AssertionError("Missing descriptor row")
                bindings.append(tuple(map(int, data)))
            asm = temporary / (leaf + ".txt")
            blob = temporary / (leaf + ".cso")
            run([compiler, "-T", "cs_6_0", "-E", entry, "-HV", "2021", "-O3", "-WX", "-Ges",
                 "-Fc", asm, "-Fo", blob, ROOT / source], temporary)
            if blob.read_bytes()[:4] != b"DXBC":
                raise AssertionError(f"{entry}: compilation did not write a DXIL container")
            verify_dxil(asm.read_text(), entry, int(threads), (int(cb), int(dw)), bindings)
            count += 1
        if expected or count != 8:
            raise AssertionError(f"Unverified MSBuild outputs: {expected}")
    print(f"Field mesh GPU pipeline: {count} real DXIL exports match constants, registers, strides and table slots (no native PSO execution).")


if __name__ == "__main__":
    main()
