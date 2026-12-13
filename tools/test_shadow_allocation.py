"""VS x64 developer prompt: python tools/test_shadow_allocation.py."""

from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
lighting = (ROOT / "source/rendering/lightingresources.cpp").read_text(encoding="utf-8-sig")
targets = (ROOT / "source/rendering/rendertargets.cpp").read_text(encoding="utf-8-sig")


def extract(source, start, stop):
    start_at = source.index(start)
    return source[start_at:source.index(stop, start_at)]


with tempfile.TemporaryDirectory() as temp:
    folder = Path(temp)
    (folder / "shadow_production.inl").write_text(
        extract(targets, "bool RenderTargets::CreateShadowDepthBuffer(", "bool RenderTargets::CreateSceneRenderTarget(")
        + extract(lighting, "    void ConfigureShadowTargets(", "        uint64_t virtualSceneKey =")
        + "\n        g_LightCacheValid = true;\n    }\n"
        + extract(lighting, "void LightingResources::BeginFrame()", "UINT LightingResources::GetShadowLightCount()")
        + extract(lighting, "    int FindShadowLightIndex(", "    const RuntimeLightState& GetCachedLightState"),
        encoding="utf-8",
    )
    subprocess.run(["cl", "/nologo", "/utf-8", "/std:c++20", "/EHsc", f"/I{ROOT / 'source'}",
                    f"/I{folder}", str(ROOT / "tools/shadow_allocation_warp.cpp"), "d3d12.lib", "dxgi.lib"],
                   check=True, cwd=folder)
    subprocess.run([folder / "shadow_allocation_warp.exe"], check=True, cwd=folder)
