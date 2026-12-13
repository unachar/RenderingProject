"""Cloud descriptor address/lifetime checks using real binding code and a mock heap.
From a VS x64 developer prompt: python tools/test_cloud_volume_srvs.py
"""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def test_cloud_volume_srvs():
    renderer = (ROOT / "source/rendering/cloud/cloudrenderer.cpp").read_text(encoding="utf-8")
    state = (ROOT / "source/rendering/rendererstate.h").read_text(encoding="utf-8")
    post = (ROOT / "source/rendering/shaderpipelines.cpp").read_text(encoding="utf-8")
    forward = (ROOT / "source/rendering/graphicsdevice.cpp").read_text(encoding="utf-8")
    assert "g_kCLOUD_DESCRIPTOR_START + 16;" in state
    assert "ranges[12].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 31);" in post
    assert "ranges[13].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 32);" in post
    assert "params[20].InitAsDescriptorTable(1, &ranges[12]" in post
    assert "params[21].InitAsDescriptorTable(1, &ranges[13]" in post
    assert "{26, 27, 12, 16, 17, 31, 32," in forward
    assert "rootParametersAll[19 + index].InitAsDescriptorTable(1, &forwardResources[index]" in forward
    assert "ranges[i].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 30 + i)" in renderer
    assert "params[i].InitAsDescriptorTable(1, &ranges[i]" in renderer

    def section(start, stop, text=renderer):
        first = text.index(start)
        return text[first:text.index(stop, first)]

    render = renderer[renderer.index("void CloudRenderer::Render("):]
    new = "kSimulationSrv =" in renderer
    resources = (section("    struct SimulationSrvSlot", "    struct SimulationUpload")
                 if new else "ComPtr<ID3D12Resource> g_SimulationVolume;")
    code = (ROOT / "tools/cloud_volume_srv_fixture.cpp.in").read_text(encoding="utf-8")
    for marker, body in {
        "@NEW@": "#define VERSIONED_SIMULATION" if new else "",
        "@LAYOUT@": section("    constexpr UINT kDescriptorStart", "    constexpr float kHistoryBlend"),
        "@RESOURCES@": resources,
        "@SELECT@": section("    ID3D12Resource* SimulationVolume()", "    bool BeginSimulationUpload")
                     if new else section("    void BindBaseVolume(", "    bool BeginSimulationUpload"),
        "@RAY@": section("D3D12_GPU_VIRTUAL_ADDRESS CloudRenderer::CopyFogResources(", "bool CloudRenderer::GetReflectionCloudHeight"),
        "@LIGHT@": section("void CloudRenderer::BindLighting(", "void CloudRenderer::Render("),
        "@DRAW@": section("    commands->SetGraphicsRootDescriptorTable(1,", "    commands->SetGraphicsRootDescriptorTable(3,", render),
    }.items():
        code = code.replace(marker, body)
    with tempfile.TemporaryDirectory(prefix="cloud_volume_srv_") as temp:
        work = Path(temp)
        (work / "test.cpp").write_text(code, encoding="utf-8")
        subprocess.run(["cl", "/nologo", "/std:c++20", "/EHsc", "/utf-8", "test.cpp"], cwd=work, check=True)
        subprocess.run([work / "test.exe"], cwd=work, check=True)


if __name__ == "__main__":
    test_cloud_volume_srvs()
