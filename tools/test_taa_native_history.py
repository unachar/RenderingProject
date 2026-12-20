"""Run from a Windows x64 MSVC prompt: python tools/test_taa_native_history.py."""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
RENDER = ROOT / "source/rendering"


def section(source, begin, end):
    pos = source.index(begin)
    return source[pos:source.index(end, pos)]


def test_taa_native_history():
    post = (RENDER / "postprocesspass.cpp").read_text(encoding="utf-8-sig")
    targets = (RENDER / "rendertargets.cpp").read_text(encoding="utf-8-sig")
    target_state = (RENDER / "rendertargets.h").read_text(encoding="utf-8-sig")
    roots = (RENDER / "shaderpipelines.cpp").read_text(encoding="utf-8-sig")
    types = (RENDER / "rendertypes.h").read_text(encoding="utf-8-sig")
    state = (RENDER / "rendererstate.h").read_text(encoding="utf-8-sig")
    create_targets = targets.split("bool RenderTargets::CreateSceneRenderTarget()", 1)[1]
    # Use the production root layout, descriptor write, history gate, and both AA draw/copy/barrier sequences.
    # The harness supplies tiny textures, a camera, and frame inputs instead of starting the engine.
    with tempfile.TemporaryDirectory() as tmp:
        out = Path(tmp)
        (out / "aa_formats.inl").write_text(
            section(types, "enum class RenderMode", "inline constexpr LPCWSTR g_GBufferTargetNames")
            + "constexpr UINT g_kGBUFFER_COUNT = UINT(GBufferType::COUNT);\n"
            + section(state, "static constexpr DXGI_FORMAT m_kDeferredRtvFormats[", "};") + "};\n",
            encoding="utf-8")
        (out / "aa_root.inl").write_text(section(
            roots, "CD3DX12_DESCRIPTOR_RANGE aaRange[", "ComPtr<ID3DBlob> rsBlob"), encoding="utf-8")
        (out / "aa_descriptor.inl").write_text(section(
            targets, "D3D12_SHADER_RESOURCE_VIEW_DESC aaSrvDesc{}", "m_TaaFrameIndex = 0;"), encoding="utf-8")
        (out / "aa_capture.inl").write_text(section(
            post, "const uint64_t historyConfiguration =", "UpdateCameraConstants();"), encoding="utf-8")
        (out / "aa_generations.inl").write_text(
            "\n".join(line for line in (target_state + "\n" + post).splitlines()
                      if line.lstrip().startswith(("inline static uint64_t m_SceneRenderTargetGeneration ",
                                                  "uint64_t g_PreUpscaleTaaHistoryGeneration ",
                                                  "uint64_t g_PostTaaHistoryGeneration ",
                                                  "bool g_ScaledTaaAlternateIsHistory "))),
            encoding="utf-8")
        (out / "aa_allocate_alternate.inl").write_text(section(
            targets, "bool RenderTargets::EnsureScaledTaaAlternate()", "bool RenderTargets::CreateSceneRenderTarget()")
            .replace("bool RenderTargets::EnsureScaledTaaAlternate()", "static bool EnsureScaledTaaAlternate()"),
            encoding="utf-8")
        (out / "aa_recreate.inl").write_text(section(
            create_targets, "if (m_SceneWidth == 0 || m_SceneHeight == 0)", "m_RenderTargetRtvHandles = {};"),
            encoding="utf-8")
        (out / "aa_allocate_targets.inl").write_text(section(
            create_targets, "for (size_t i = 0; i < kRenderTargetCount; ++i)",
            "GetRenderTarget(type)->SetName(kRenderTargetNames[i]);")
            + "GetRenderTarget(type)->SetName(kRenderTargetNames[i]);\n}\n", encoding="utf-8")
        (out / "aa_resolve.inl").write_text(section(
            post, "void PostProcessPass::ApplyAntiAliasing()", "\n}\n") + "\n}\n", encoding="utf-8")
        (out / "aa_preupscale.inl").write_text(section(
            post, "const bool needsUpscale =", "bool tsrRendered = false;"), encoding="utf-8")
        (out / "aa_tsr_phase.inl").write_text(section(
            post.split("bool tsrRendered = false;", 1)[1],
            "++m_TaaFrameIndex;", "RenderFrame::SetDescriptorHeap();"), encoding="utf-8")
        subprocess.run(["cl", "/nologo", "/std:c++20", "/utf-8", "/EHsc", "/O2",
                        f"/I{ROOT / 'source'}", f"/I{out}", ROOT / "tools/taa_native_history_warp.cpp",
                        "d3d12.lib", "dxgi.lib", "d3dcompiler.lib"], check=True, cwd=out)
        subprocess.run([out / "taa_native_history_warp.exe"], check=True, cwd=ROOT)


if __name__ == "__main__":
    test_taa_native_history()
