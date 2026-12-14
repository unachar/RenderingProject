"""MSBuild x64 Dev Prompt: verify Phase5 shader ownership without compiling.

The fixture uses the real target conditions, dependencies and child properties.
It replaces tool work with trace messages and timestamped output sentinels.
One MSBuild process dispatches the project instances; only the branch's node
count is modeled, so the test does not depend on worker-process availability.
"""
import copy
from pathlib import Path, PureWindowsPath
import re
import subprocess
from tempfile import TemporaryDirectory
import xml.etree.ElementTree as ET


ROOT = Path(__file__).resolve().parents[1]
NS = "{http://schemas.microsoft.com/developer/msbuild/2003}"
ET.register_namespace("", NS[1:-1])
BUILD = ET.parse(ROOT / "config/msbuild/Directory.Build.targets").getroot()
PARALLEL = ET.parse(ROOT / "config/msbuild/ParallelBuild.targets").getroot()
SLANG = ET.parse(ROOT / "External/slang/Slang.targets").getroot()
PROJECT = ET.parse(ROOT / "DirectX12.vcxproj").getroot()


def target(root, name):
    return root.find(f"{NS}Target[@Name='{name}']")


def add(parent, kind, **attributes):
    return ET.SubElement(parent, NS + kind, attributes)


def trace(node, event):
    add(node, "Message", Text=event + "|$(_RequestedShaderTarget)", Importance="high")


PHASE = target(BUILD, "CompilePhase5Shaders")
LEAVES = PHASE.get("DependsOnTargets").split(";")
OUTPUTS = {name: PureWindowsPath(target(BUILD, name).get("Outputs")).name for name in LEAVES}
SIBLING_PROPERTIES = [s.findtext(NS + "AdditionalProperties")
                      for s in PARALLEL.findall(f"{NS}ItemGroup/{NS}_ParallelShaderProject")]
DISPATCH = target(PARALLEL, "CompileShadersAndCppInParallel")
CPP_REQUEST = "CompileCppForOverlappedBuild"
GENERATORS = ("GenerateProceduralGradient", "GenerateRayShadowDifferentials")


def audit_ownership():
    assert len(LEAVES) == len(OUTPUTS) == len(set(OUTPUTS.values())) == 10
    dispatch = DISPATCH.find(NS + "MSBuild")
    assert "@(_ParallelShaderProject)" in dispatch.get("Projects")
    assert dispatch.get("Targets") == "CompileRequestedProjectShader"
    for name in LEAVES:
        assert SIBLING_PROPERTIES.count("_RequestedShaderTarget=" + name) == 1
        assert target(BUILD, name).get("Condition") == "'$(Platform)' == 'x64'"
    dxc_outputs = {(item.findtext(NS + "OutputName") or PureWindowsPath(item.get("Include")).stem) + ".cso"
                   for item in PROJECT.findall(f".//{NS}DxcShader")}
    assert not set(OUTPUTS.values()) & dxc_outputs


def build_fixture(folder):
    graph = ET.Element(NS + "Project", {"DefaultTargets": "Build"})
    properties = add(graph, "PropertyGroup")
    add(properties, "Platform", Condition="'$(Platform)' == ''").text = "x64"
    add(properties, "CookRuntimeShaders").text = "false"
    add(properties, "TestNodeCount", Condition="'$(TestNodeCount)' == ''").text = "1"
    add(properties, "NrdSdkRoot").text = str(folder) + "\\nrd\\"
    add(add(graph, "ItemGroup"), "SelectedFiles", Include="$(SelectedFiles)")
    for kind in ("PropertyGroup", "ItemGroup"):
        for group in PARALLEL.findall(NS + kind):
            graph.append(copy.deepcopy(group))

    graph.append(copy.deepcopy(PHASE))
    for name in GENERATORS:
        source = target(BUILD, name)
        generator = add(graph, "Target", Name=name, BeforeTargets=source.get("BeforeTargets"),
                        Condition=source.get("Condition"))
        trace(generator, "GEN|" + name)
        add(generator, "WriteLinesToFile", File=f"$(MSBuildProjectDirectory)\\{name}.inc",
            Lines="fixture generator result", Overwrite="true")

    for file in ("nrd/Shaders/SIGMA_Blur.cs.hlsl", "nrd/Dependencies/MathLib/ml.hlsli"):
        stub = folder / file
        stub.parent.mkdir(parents=True, exist_ok=True)
        stub.touch()
    nrd_wrapper = target(BUILD, "CompileNrdRaytracingShaders")
    graph.append(copy.deepcopy(nrd_wrapper))
    sigma = target(BUILD, "CompileSigmaDifferentialBlur")
    trace(add(graph, "Target", Name=sigma.get("Name"), Condition=sigma.get("Condition"),
              BeforeTargets=sigma.get("BeforeTargets"), DependsOnTargets=sigma.get("DependsOnTargets")), "SIGMA")
    nrd_leaves = set(nrd_wrapper.get("DependsOnTargets").split(";"))

    for assignment in SIBLING_PROPERTIES:
        name = assignment.split("=", 1)[1]
        if name in LEAVES:
            leaf = target(BUILD, name)
            compile_mock = add(graph, "Target", Name=name, Condition=leaf.get("Condition"),
                               DependsOnTargets=leaf.get("DependsOnTargets", ""),
                               Inputs="$(MSBuildProjectFullPath)", Outputs=f"$(MSBuildProjectDirectory)\\out\\{OUTPUTS[name]}")
            trace(compile_mock, "PHASE|" + name)
            add(compile_mock, "MakeDir", Directories="$(MSBuildProjectDirectory)\\out")
            add(compile_mock, "WriteLinesToFile", File=f"$(MSBuildProjectDirectory)\\out\\{OUTPUTS[name]}",
                Lines="fixture shader result", Overwrite="true")
        elif name in nrd_leaves:
            trace(add(graph, "Target", Name=name, Condition=target(BUILD, name).get("Condition")), "NRD|" + name)
        else:
            add(graph, "Target", Name=name)

    slang = target(SLANG, "SlangCompile")
    add(graph, "Target", Name="PrepareSlangCompile")
    trace(add(graph, "Target", Name=slang.get("Name"), BeforeTargets=slang.get("BeforeTargets"),
              DependsOnTargets=slang.get("DependsOnTargets")), "SLANG")
    for name in ("CompileProjectShadersInParallel", "CompileRequestedProjectShader",
                 "CompileShadersAndCppInParallel", CPP_REQUEST):
        node = copy.deepcopy(target(PARALLEL, name))
        if node.get("Condition"):
            node.set("Condition", node.get("Condition").replace("$(MSBuildNodeCount)", "$(TestNodeCount)"))
        graph.append(node)

    add(graph, "Target", Name="PrepareForBuild")
    add(graph, "Target", Name="_ClCompile", DependsOnTargets="ClCompile")
    trace(add(graph, "Target", Name="CompileDxcProjectShaders", DependsOnTargets="PrepareForBuild"), "DXC")
    cl = add(graph, "Target", Name="ClCompile", DependsOnTargets="PrepareForBuild")
    trace(cl, "CL")
    for name in GENERATORS:
        add(cl, "Error", Condition=f"'$(Platform)' == 'x64' and !Exists('$(MSBuildProjectDirectory)\\{name}.inc')",
            Text="C++ is missing generator output: " + name)
    add(graph, "Target", Name="Build", DependsOnTargets="CompileDxcProjectShaders;ClCompile")
    path = folder / "shader-ownership.proj"
    ET.ElementTree(graph).write(path, encoding="utf-8")
    return path


def run(path, *flags):
    result = subprocess.run(["msbuild", str(path), "/nologo", "/v:minimal", "/m:1", "/nr:false", *flags],
                            cwd=path.parent, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                            text=True, errors="replace", timeout=30)
    assert result.returncode == 0, result.stdout
    return result.stdout


def phase_events(log):
    return re.findall(r"PHASE\|([^|]+)\|([^\r\n]*)", log)


def test_phase5_shader_build_ownership():
    audit_ownership()
    with TemporaryDirectory() as temp:
        folder = Path(temp)
        path = build_fixture(folder)
        detached = run(path, "/t:CompileRequestedProjectShader",
                       f"/p:_RequestedShaderTarget={CPP_REQUEST}", "/p:_SkipShaderBuild=true")
        assert not phase_events(detached), "detached C++ tried to compile Phase5 shaders:\n" + detached
        assert f"SLANG|{CPP_REQUEST}" in detached
        assert all((folder / (name + ".inc")).is_file() for name in GENERATORS)

    modes = {
        "overlap": ("/p:TestNodeCount=3",),
        "no_overlap": ("/p:TestNodeCount=3", "/p:OverlapShaderAndCppBuild=false"),
        "one_node": (),
        "parallel_off": ("/p:TestNodeCount=3", "/p:EnableParallelShaderBuild=false"),
        "selected_cpp": ("/p:TestNodeCount=3", r"/p:SelectedFiles=source\assets\texturemanager.cpp", "/t:ClCompile"),
        "nrd_enabled": ("/p:TestNodeCount=3", "/p:EnableNrd=true"),
        "x86": ("/p:Platform=Win32",),
    }
    for mode, flags in modes.items():
        with TemporaryDirectory() as temp:
            folder = Path(temp)
            path = build_fixture(folder)
            log = run(path, *flags)
            events = phase_events(log)
            expected = set(LEAVES) if mode != "x86" else set()
            assert len(events) == len(expected) and {name for name, _ in events} == expected, (mode, events)
            assert {output.name for output in (folder / "out").glob("*.cso")} == {OUTPUTS[name] for name in expected}
            assert all(owner != CPP_REQUEST for _, owner in events)
            if mode == "overlap":
                assert all(name == owner for name, owner in events)
                assert "DXC|CompileDxcProjectShaders" in log
            if mode == "nrd_enabled":
                assert "SIGMA|" in log
                assert all(f"NRD|{name}|" in log for name in
                           target(BUILD, "CompileNrdRaytracingShaders").get("DependsOnTargets").split(";"))
            assert not phase_events(run(path, *flags)), mode
    print("Phase5: 10 sibling-owned outputs, 7 cold/warm build modes, no duplicate work in the C++ child.")


if __name__ == "__main__":
    test_phase5_shader_build_ownership()
