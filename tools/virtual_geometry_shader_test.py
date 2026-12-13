"""Exercise the real shader loader + DXC against missing and stale VG blobs.
Run from a VS x64 developer terminal: python tools/virtual_geometry_shader_test.py
"""
from pathlib import Path, PureWindowsPath
import os
import shlex
import shutil
import subprocess
import tempfile
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[1]


def variants():
    targets = ET.parse(ROOT / "config/msbuild/Directory.Build.targets")
    for node in targets.findall(".//{*}Exec"):
        args = [arg.strip('"') for arg in shlex.split(node.get("Command", ""), posix=False)]
        if not args or PureWindowsPath(args[-1]).name not in (
                "VirtualGeometryTraversalCS.hlsl", "VirtualGeometryBinningCS.hlsl"):
            continue
        output = PureWindowsPath(args[args.index("-Fo") + 1]).name
        if output == "VirtualGeometryBinsResetIndirectCS.cso":
            continue  # Optional versioned PSO deliberately uses only its baked blob.
        yield (output, PureWindowsPath(args[-1]).name, args[args.index("-E") + 1], args[args.index("-T") + 1])


def test_virtual_geometry_shaders():
    props = ET.parse(ROOT / "config/msbuild/Directory.Build.props")
    version = props.findtext(".//{*}DirectXShaderCompilerPackageVersion")
    dxc = ROOT / "packages" / f"Microsoft.Direct3D.DXC.{version}" / "build/native"
    pipelines = (ROOT / "source/rendering/shaderpipelines.cpp").read_text(encoding="utf-8")
    helpers = pipelines[pipelines.index("unordered_map<string, ComPtr<ID3DBlob>> g_ShaderBlobCache"):
                        pipelines.index("bool ShaderPipelines::CreateModelPipeline(")]
    loader = pipelines[pipelines.index("bool ShaderPipelines::LoadShaderBlob("):
                       pipelines.index("bool ShaderPipelines::CreateVertexShader(")]
    cases = list(variants())
    assert len(cases) == 10, cases
    commands = "\n".join('        check("' + '", "'.join(case) + '");' for case in cases)
    fixture = FIXTURE.replace("@LOADER@", helpers + loader).replace("@VARIANTS@", commands)
    with tempfile.TemporaryDirectory(prefix="vg_shader_") as temp:
        work = Path(temp)
        hlsl = work / "shader/hlsl"
        (hlsl / "build").mkdir(parents=True)
        for name in {row[1] for row in cases} | {"GpuSceneCommon.hlsli", "VirtualGeometryCommon.hlsli"}:
            shutil.copyfile(ROOT / "shader/hlsl" / name, hlsl / name)
        (work / "test.cpp").write_text(fixture, encoding="utf-8")
        subprocess.run(["cl", "/nologo", "/std:c++20", "/EHsc", "/utf-8", "/DNOMINMAX",
                        "/DRENDERINGPROJECT_USE_DXC=1", f"/I{ROOT / 'source'}", f"/I{dxc / 'include'}",
                        "test.cpp", ROOT / "External/zstd/zstd.c", "/link", "d3dcompiler.lib",
                        f"/LIBPATH:{dxc / 'lib/x64'}"], cwd=work, check=True)
        env = dict(os.environ, PATH=str(dxc / "bin/x64") + os.pathsep + os.environ["PATH"])
        subprocess.run([work / "test.exe"], cwd=work, check=True, env=env)


FIXTURE = r"""
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <mutex>
#include <unordered_map>
#include <windows.h>
#include <d3dcompiler.h>
#include <dxcapi.h>
#include <wrl.h>
using namespace std;
#include "dxccompiler.h"

struct ShaderDescription { const char* csoPath; ID3DBlob** ppBlob; };
namespace ShaderPipelines { bool LoadShaderBlob(const ShaderDescription&, bool = false); }
namespace Raytracing { bool IsAvailable() { return false; } }
namespace MaterialGraphSpecialization { bool LoadVirtualShader(const char*, ID3DBlob**) { return false; } }
namespace Debug { void Log(const char*, ...) {} }
bool IsStartupTimingEnabled() { return false; }
int failures = 0;
void WriteGraphicsLog(const char* format, ...) {
    if (strstr(format, "compile failed")) {
        ++failures;
        va_list args;
        va_start(args, format);
        vfprintf(stderr, format, args);
        va_end(args);
    }
}
vector<wstring> lastArgs;
namespace DxcShaderWarmup {
    uint64_t RequestKey(const vector<wstring>&) { return 0; }
    void RecordRequest(uint64_t, const vector<wstring>& args) { lastArgs = args; }
    bool TryTakeResult(uint64_t, ID3DBlob**, ID3DBlob**, HRESULT&) { return false; }
    void BeginCompile() {}
    void EndCompile() {}
}
@LOADER@

void check(const char* name, const char* source, const char* entry, const char* target) {
    string path = string("shader/hlsl/build/") + name;
    ComPtr<ID3DBlob> shader;
    lastArgs.clear();
    if (!ShaderPipelines::LoadShaderBlob({path.c_str(), shader.GetAddressOf()})) {
        fprintf(stderr, "Failed: %s -> %s (%s)\n", name, source, entry);
        exit(1);
    }
    assert(shader && shader->GetBufferSize() > 32 && !memcmp(shader->GetBufferPointer(), "DXBC", 4));
    assert(!lastArgs.empty() && filesystem::path(lastArgs.front()).filename() == source);
    assert(DxcArgumentValue(lastArgs, L"-E") == ToWide(entry));
    assert(DxcArgumentValue(lastArgs, L"-T") == (g_BindlessShaderSettings.Enabled ? L"cs_6_6" : ToWide(target)));
}

int main() {
    const char* path = "shader/hlsl/build/VirtualGeometryTraversalCS.cso";
    ComPtr<ID3DBlob> shader;
    ofstream(path) << "old";
    filesystem::last_write_time(path, filesystem::file_time_type::clock::now() + chrono::hours(1));
    assert(ShaderPipelines::LoadShaderBlob({path, shader.GetAddressOf()}));
    assert(shader->GetBufferSize() == 3 && lastArgs.empty());
    shader.Reset();
    g_ShaderBlobCache.clear();
    filesystem::last_write_time(path, filesystem::file_time_type::clock::now() - chrono::hours(1));
    check("VirtualGeometryTraversalCS.cso", "VirtualGeometryTraversalCS.hlsl", "Traverse", "cs_6_5");
    lastArgs.clear();
    assert(ShaderPipelines::LoadShaderBlob({path, shader.GetAddressOf()}));
    assert(shader->GetBufferSize() > 32 && lastArgs.empty());
    shader.Reset();
    g_ShaderBlobCache.clear();
    filesystem::remove(path);
    for (bool bindless : {false, true}) {
        g_BindlessShaderSettings.Enabled = bindless;
@VARIANTS@
    }
    g_BindlessShaderSettings.Enabled = false;
    ofstream("shader/hlsl/ExampleCS.hlsl") << "[numthreads(1,1,1)] void main() {}";
    check("ExampleCS.cso", "ExampleCS.hlsl", "main", "cs_6_5");
    assert(!failures);

    // Genuine wrong-entry error must be reported. With an old blob, recover; without one, fail.
    g_ShaderBlobCache.clear();
    ofstream("shader/hlsl/VirtualGeometryTraversalCS.hlsl") << "[numthreads(1,1,1)] void Wrong() {}";
    ofstream(path) << "old";
    filesystem::last_write_time(path, filesystem::file_time_type::clock::now() - chrono::hours(1));
    fputs("Expected diagnostic for two intentionally broken shaders:\n", stderr);
    assert(ShaderPipelines::LoadShaderBlob({path, shader.GetAddressOf()}));
    assert(failures == 1 && shader->GetBufferSize() == 3);
    g_ShaderBlobCache.clear();
    shader.Reset();
    filesystem::remove(path);
    assert(!ShaderPipelines::LoadShaderBlob({path, shader.GetAddressOf()}));
    assert(failures == 2 && !shader);
    puts("PASS: 10 VG DXIL entries x 2 bindless modes, fresh/stale/missing CSO, cache, main, 2 expected errors");
}
"""

if __name__ == "__main__":
    test_virtual_geometry_shaders()
