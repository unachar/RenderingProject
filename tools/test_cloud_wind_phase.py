"""Check the real cloud wind packing with the existing shader-width UV equations.
From a VS x64 developer terminal: python tools/test_cloud_wind_phase.py [--legacy]
"""
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def test_phase(legacy=False):
    renderer = (ROOT / "source/rendering/cloud/cloudrenderer.cpp").read_text(encoding="utf-8")
    shader = (ROOT / "shader/hlsl/CloudMedium.hlsli").read_text(encoding="utf-8")
    for operation in ("baseUv.y -= basePhase * 0.65", "baseUv * 0.58", "baseUv * 0.43", "basePhase * 0.95",
                      "basePhase * 0.55", "detailUv.y -= detailPhase * 0.85", "uv * 2.83"):
        assert operation in shader, operation
    assert "sizeof(Constants) == 416" in renderer
    assert "offsetof(Constants, Evolution) == 320" in renderer
    assert "static_assert(kConstantStride == CloudRenderer::kParameterStride)" in renderer
    flags = ["/DCLOUD_WIND_LEGACY"] if legacy else []
    if not legacy:
        for integration in ("CloudWind::Advance", "CloudWind::Evolution", "CloudWind::ProceduralOffsets",
                            "CloudWind::SimulationOffsets"):
            assert integration in renderer
    with tempfile.TemporaryDirectory(prefix="cloud_wind_") as tmp:
        tmp = Path(tmp)
        subprocess.run(["cl", "/nologo", "/std:c++20", "/EHsc", "/O2", "/fp:strict", *flags,
                        ROOT / "tools/cloud_wind_phase_test.cpp"], cwd=tmp, check=True)
        subprocess.run([tmp / "cloud_wind_phase_test.exe"], cwd=tmp, check=True)


if __name__ == "__main__":
    test_phase("--legacy" in sys.argv)
