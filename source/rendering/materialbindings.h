#pragma once
#include "rendererstate.h"
#include "gpuscene/gpuscenetypes.h"

class MaterialBindings : protected RendererState
{
  public:
    static GPUMaterialData BuildGpuSceneMaterial(const MaterialComponent& material);
    static D3D12_GPU_VIRTUAL_ADDRESS GetPBRConstantBufferAddress(UINT slot = 0);
    static void SetMaterial(const EntityID entityID, const MaterialComponent& material);
    // mapped：constants を常時マップしているときのポインター（nullptr なら、呼び出しごとに Map / Unmap する）
    static bool SetPreviewMaterial(const MaterialComponent& material, ID3D12Resource* constants, UINT textureBase,
                                   UINT partIndex = 0, UINT partsPerFrame = 1, uint8_t* mapped = nullptr);
    static void BindAssetSlot(EntityID entity, const MaterialComponent& material, int modelTexture = -1);
    static uint64_t GetMaterialBatchHash(const MaterialComponent& material);
    // マテリアルグラフ用のオブジェクト情報（ローカルの範囲 / 乱数の種）を定数へ入れる
    static void FillObjectConstants(ConstantBuffer3D& constants, EntityID entity);

    static ID3D12Resource* GetPBRCB()
    {
        return m_PBRConstantBuffer.Get();
    }

    static void UpdateDeferredLightingMaterial();
    // フレームの先頭（一時定数のスロットを巻き戻す箇所）で呼ぶ
    static void BeginFrame();
    // PBR 定数バッファを作り直したときに呼ぶ（スロットごとの書き込み済みハッシュを捨てる）
    static void ResetPBRSlotCache();
};

