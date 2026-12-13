"""Record CloudRenderer's real history selection, noise updates and render completion.
From a VS x64 developer prompt: python tools/test_cloud_history.py
"""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def test_cloud_history():
    source = (ROOT / "source/rendering/cloud/cloudrenderer.cpp").read_text(encoding="utf-8")
    assert "sizeof(Constants) == 416" in source
    assert "offsetof(Constants, Temporal) == 400" in source

    def section(start, stop):
        begin = source.index(start)
        return source[begin: source.index(stop, begin)]

    code = (ROOT / "tools/cloud_history_fixture.cpp.in").read_text(encoding="utf-8")
    simulation = ""
    if "++g_SimulationHistoryRevision;" in source:
        simulation = (
            "#define TEST_SIMULATION_REVISION\n" +
            section("        const bool replaced = !g_SimulationSnapshot", "        if (replaced)\n") +
            section("        // Regular simulation ticks are compatible", "\n    }")
        )
    for marker, body in {
        "@GLOBALS@": section("    bool g_HistoryReady = false;", "    UINT8* g_Mapped"),
        "@FILL@": section("    void FillTemporalConstants(", "\n}\n\nvoid CloudRenderer::SetCustomBaseNoise"),
        "@CUSTOM@": section("void CloudRenderer::SetCustomBaseNoise(", "bool CloudRenderer::HasCustomBaseNoise("),
        "@NOISE@": section("    if (cloudsEnabled && (g_NoiseDirty", "    const bool simulation = UsesSimulatedClouds();"),
        "@WRITTEN@": section("    g_RenderedValid = true;", "\n}"),
        "@SIMULATION@": simulation,
    }.items():
        code = code.replace(marker, body)
    with tempfile.TemporaryDirectory(prefix="cloud_history_") as root:
        work = Path(root)
        (work / "test.cpp").write_text(code, encoding="utf-8")
        subprocess.run(["cl", "/nologo", "/std:c++20", "/EHsc", "/utf-8", "test.cpp"], cwd=work, check=True)
        subprocess.run([work / "test.exe"], cwd=work, check=True)


if __name__ == "__main__":
    test_cloud_history()
