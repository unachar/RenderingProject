#pragma once
#include "rendertargets.h"

class ScenePasses : protected RenderTargets
{
  public:
    static void BeginPass(ID3D12RootSignature* rootSignature, D3D_PRIMITIVE_TOPOLOGY topology);
    static void BeginSpritePass();
    static void BeginModelPass(ID3D12RootSignature* overrideRoot = nullptr);
    static void BeginLinePass();
    static bool PrepareStaticShadowCache();
    static void ReleaseStaticShadowCache();
    static bool RestoreStaticShadowDepth(UINT shadowIndex);
    static bool BeginShadowPass(UINT shadowIndex, bool preserveDepth = false, UINT* stationarySlice = nullptr);
    static void EndStaticShadowPass(UINT stationarySlice);
    static void EndShadowPass();
    static void EndShadowPassBatch();
    static ID3D12Resource* SceneDepthForReadback(D3D12_RESOURCE_STATES& state);
    static void BeginEditorSceneOverlayPass();
    static void DrawForwardPlusTransparency();
    static void EndEditorSceneOverlayPass();
    static void BeginScenePass();
    static void EndScenePass();
    static void ReleaseFieldSpherePreview(bool gpuDrained);
    static bool BuildOcclusionHierarchyAndBeginPhaseTwo();
    static void RenderVelocityBuffer();
    static void EndVelocityBuffer();

  private:
    static void TryFieldSpherePreview();
    static void BeginHdrTransparentPass(bool drawTransparentObjects, bool needRefractionCopy, bool needGlassRead);
    static void EndHdrTransparentPass(bool runMekakure, bool glassReadActive);
};
