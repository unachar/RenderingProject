"""WARP parity fixture for the optional direct SSGI resolve.
Run from a VS x64 developer terminal: python tools/test_ssgi_direct_resolve.py
"""
from pathlib import Path
import subprocess
import tempfile
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[1]
HLSL = ROOT / "shader/hlsl"


def verify_bindings(work):
    source = (ROOT / "source/rendering/screenspaceeffects.cpp").read_text(encoding="utf-8")
    assert "g_SsgiDirectPso.Reset();" in source
    assert "g_SsgiDirectPso || (g_SsgiPso && g_ResolvePso && g_DeGi)" in source
    init = source[source.index("bool ScreenSpaceEffects::Initialize"):source.index("void ScreenSpaceEffects::Shutdown")]
    assert "LoadSsgiPipeline()" in init
    allocation = source.index("    if (g_SsgiDirectPso)", source.index("bool ScreenSpaceEffects::Resize"))
    shader = source.index("        const auto giUav =", source.index("void ScreenSpaceEffects::Execute"))
    parts = {
        "@LOAD@": source[source.index("static bool LoadSsgiPipeline"):source.index("bool ScreenSpaceEffects::Initialize")],
        "@ALLOCATE@": source[allocation:source.index("    auto defaultHeap", allocation)],
        "@DISPATCH@": source[shader:source.index("\n    }\n\n    Transition(commandList, depth", shader)],
    }
    fixture = (ROOT / "tools/ssgi_direct_bindings_fixture.cpp.in").read_text(encoding="utf-8")
    for marker, body in parts.items():
        fixture = fixture.replace(marker, body)
    (work / "bindings.cpp").write_text(fixture, encoding="utf-8")
    subprocess.run(["cl", "/nologo", "/std:c++20", "/EHsc", "bindings.cpp"], cwd=work, check=True)
    subprocess.run([work / "bindings.exe"], cwd=work, check=True)


def test_ssgi_direct_resolve():
    trace = HLSL / "SsgiDeinterleavedCS.hlsl"
    direct = HLSL / "SsgiDirectCS.hlsl"
    project = ET.parse(ROOT / "DirectX12.vcxproj")
    wrapper = next(x for x in project.findall(".//{*}FxCompile") if x.get("Include", "").endswith(direct.name))
    outputs = wrapper.findall("{*}ObjectFileOutput")
    assert len(outputs) == 2 and all(x.text.endswith("%(Filename).2d.cso") for x in outputs)
    props = ET.parse(ROOT / "config/msbuild/Directory.Build.props")
    version = props.findtext(".//{*}DirectXShaderCompilerPackageVersion")
    dxc = ROOT / f"packages/Microsoft.Direct3D.DXC.{version}/build/native/bin/x64/dxc.exe"
    with tempfile.TemporaryDirectory(prefix="ssgi_fused_") as temp:
        work = Path(temp)
        verify_bindings(work)
        subprocess.run(["fxc", "/nologo", "/T", "cs_5_1", "/E", "main", "/Fo", "SsgiDirectCS.2d.cso", direct],
                       cwd=work, check=True)
        for profile in ("cs_6_0", "cs_6_6", "cs_6_10"):
            subprocess.run([dxc, "-T", profile, "-E", "main", "-O3", "-HV", "2021",
                            "-Fo", f"SsgiDirectCS.{profile}.cso", direct], cwd=work, check=True)
        subprocess.run(["cl", "/nologo", "/std:c++20", "/EHsc", "/O2", ROOT / "tools/ssgi_direct_resolve_warp_test.cpp",
                        "/link", "d3d11.lib", "d3dcompiler.lib"], cwd=work, check=True)
        subprocess.run([work / "ssgi_direct_resolve_warp_test.exe", HLSL / "RayBinningCS.hlsl", trace,
                        HLSL / "SsgiResolveCS.hlsl", direct], cwd=work, check=True)


if __name__ == "__main__":
    test_ssgi_direct_resolve()
