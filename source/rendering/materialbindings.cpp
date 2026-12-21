#include "pch.h"
#include "livetoonstyle.h"
#include "transmittanceshadows.h"
#include "materialbindings.h"
#include "gpuscene/visibilitymaterialrate.h"
#include "graphicsdevice.h"
#include "componentmanager.h"
#include "world.h"
#include "materialsystem.h"
#include "materialmanager.h"
#include "frameconstants.h"
#include "texturemanager.h"
#include "noisecachebindings.h"
#include "vertexdeformation.h"

namespace
{
    uint64_t HashGeometry(const void* data, size_t size)
    {
        // 8バイト単位の FNV-1a 系ハッシュ（1バイトずつより約8倍少ない反復）。バッチ分けのキーにだけ使う。
        uint64_t hash = 1469598103934665603ull;
        const auto* bytes = static_cast<const uint8_t*>(data);
        size_t i = 0;
        for (; i + sizeof(uint64_t) <= size; i += sizeof(uint64_t))
        {
            uint64_t word;
            memcpy(&word, bytes + i, sizeof(word));
            hash ^= word;
            hash *= 1099511628211ull;
            hash ^= hash >> 29;
        }
        for (; i < size; ++i)
        {
            hash ^= bytes[i];
            hash *= 1099511628211ull;
        }
        return hash;
    }

    struct MaterialPartShaderConstants
    {
        XMFLOAT4 Basic{};
        XMFLOAT4 Base{};
        XMFLOAT4 Shadow0{};
        XMFLOAT4 Shadow1{};
        XMFLOAT4 Highlight{};
        XMFLOAT4 RimStyle{};
        XMFLOAT4 RimLight{};
        XMFLOAT4 Skin0{};
        XMFLOAT4 Skin1{};
    };

    struct PBRConstants
    {
        float Metallic = 0.0f;
        float Roughness = 0.5f;
        float Fresnel = 0.04f;
        float NormalBlend = 0.0f;
        float NormalBias = 0.0f;
        float BaseSaturation = 1.2f;
        float BaseBrightness = 1.0f;
        float ShadowThreshold = 0.44f;
        float ShadowSoftness = 0.045f;
        float ShadowStrength = 1.0f;
        float MidStrength = 1.0f;
        float LitStrength = 1.0f;
        float RimStrength = 0.45f;
        float RimThreshold = 0.70f;
        float RimSoftness = 0.055f;
        float RimPower = 1.0f;
        XMFLOAT3 RimColor = {0.38f, 0.48f, 0.80f};
        float RimAlbedoBlend = 0.20f;
        float RimLightBlend = 0.35f;
        float SpecularStrength = 0.35f;
        float SpecularThreshold = 0.35f;
        float KawaiiBlend = 1.0f;
        float SkinScatterStrength = 1.0f;
        float SkinScatterWrap = 0.42f;
        float SkinBacklightStrength = 1.0f;
        float SkinRimScatterStrength = 1.0f;
        float SkinOilSpecularStrength = 1.0f;
        float SkinShadowScatter = 0.54f;
        float CastShadowThreshold = 0.28f;
        float CastShadowSoftness = 0.10f;
        // HLSL では float3 PBRPadding の次の float4 が16バイト境界から始まる。
        // 旧 Padding[4] (1 XMFLOAT4) を Reserved (1 XMFLOAT4) に置換。x=ShadowMode, y=ShadowCutoff
        XMFLOAT4 Reserved{0, 0, 0, 0};
        XMFLOAT4 Transparent0 = {1.50f, 0.98f, 0.02f, 0.035f};
        XMFLOAT4 Transparent1 = {0.10f, 0.02f, 0.01f, 0.005f};
        MaterialPartShaderConstants PartParams[kMaterialPartParamCount]{};
        XMFLOAT4 AssetBaseColor{1, 1, 1, 1};
        XMFLOAT4 AssetSurface{1, 1, 0, 0.5f}; // 法線スケール、AO 強度、有効フラグ、アルファ閾値。
        XMFLOAT4 AssetEmission{};
        XMUINT4 AssetTextures{UINT32_MAX, UINT32_MAX, UINT32_MAX, 0}; // MR、AO、発光、サーフェスとカリングのフラグ。
        XMFLOAT4 AssetParallax{0, 32, -1, 0};
        std::array<ProcStudio::TextureGpuParams, 3> AssetNoise{};
        XMUINT4 LiveToonTextures{UINT32_MAX, UINT32_MAX, UINT32_MAX, 0}; // Def、顔陰影反転、質感ランプ
        XMFLOAT4 LiveToonMaterialParams{1, 1, 1, 0};

        // 球面法線補間 (SNI) パラメータ: xyz=球中心(ワールド空間), w=半径 (>0 で有効)
        XMFLOAT4 SniParams{0, 1.5f, 0, 1.0f};
        // ライブトゥーン拡張（HLSL: LiveToonTextures2 / LiveToonParams2）
        XMUINT4 LiveToonTextures2{UINT32_MAX, UINT32_MAX, 0, 0}; // シェードカラー、レイヤー、スロット|行<<8、フラグ
        XMFLOAT4 LiveToonParams2{1, 0, 1, 1};
    };
    static_assert(offsetof(PBRConstants, LiveToonTextures) == 190 * sizeof(XMFLOAT4));
    static_assert(offsetof(PBRConstants, LiveToonTextures2) == 193 * sizeof(XMFLOAT4));
    // HLSL PBRParams: 32 float の直後の float3 PBRPadding（x = ShadowMode, y = ShadowCutoff）と一致させる。
    static_assert(offsetof(PBRConstants, Reserved) == 8 * sizeof(XMFLOAT4));
    static_assert(sizeof(PBRConstants) <= GpuSceneMaterialParameterVectors * sizeof(XMFLOAT4));

    static_assert(offsetof(PBRConstants, AssetNoise) == 151 * sizeof(XMFLOAT4));
    static_assert(offsetof(PBRConstants, AssetTextures) == 149 * sizeof(XMFLOAT4));
    static_assert(offsetof(PBRConstants, AssetParallax) == 150 * sizeof(XMFLOAT4));
    static_assert(sizeof(PBRConstants) <= RendererState::g_kPBR_CB_ALIGNED_SIZE);

    void WriteMaterialPartConstants(PBRConstants& constants, int index, const MaterialPartParams& params)
    {
        if (index < 0 || index >= kMaterialPartParamCount)
        {
            return;
        }

        constants.PartParams[index].Basic =
            XMFLOAT4(params.Metallic, params.Roughness, params.Fresnel, params.NormalBlend);
        constants.PartParams[index].Base =
            XMFLOAT4(params.NormalBias, params.BaseSaturation, params.BaseBrightness, params.KawaiiBlend);
        constants.PartParams[index].Shadow0 =
            XMFLOAT4(params.ShadowThreshold, params.ShadowSoftness, params.ShadowStrength, params.MidStrength);
        constants.PartParams[index].Shadow1 =
            XMFLOAT4(params.LitStrength, params.CastShadowThreshold, params.CastShadowSoftness, 0.0f);
        constants.PartParams[index].Highlight =
            XMFLOAT4(params.RimStrength, params.RimThreshold, params.SpecularStrength, params.SpecularThreshold);
        constants.PartParams[index].RimStyle =
            XMFLOAT4(params.RimSoftness, params.RimPower, params.RimAlbedoBlend, params.RimLightBlend);
        constants.PartParams[index].RimLight = XMFLOAT4(params.RimColor.x, params.RimColor.y, params.RimColor.z, 1.0f);
        constants.PartParams[index].Skin0 = XMFLOAT4(params.SkinScatterStrength, params.SkinScatterWrap,
                                                     params.SkinBacklightStrength, params.SkinRimScatterStrength);
        constants.PartParams[index].Skin1 =
            XMFLOAT4(params.SkinOilSpecularStrength, params.SkinShadowScatter, 0.0f, 0.0f);
    }

    PBRConstants BuildPBRConstantsFromMaterial(const MaterialComponent& material)
    {
        if (material.Noise[0].Width != 0)
        {
            NoiseCacheBindings::Request();
        }
        PBRConstants constants{};
        constants.Metallic = material.Metallic;
        constants.Roughness = material.Roughness;
        constants.Fresnel = material.Fresnel;
        constants.NormalBlend = material.NormalBlend;
        constants.NormalBias = material.NormalBias;
        constants.BaseSaturation = material.BaseSaturation;
        constants.BaseBrightness = material.BaseBrightness;
        constants.ShadowThreshold = material.ShadowThreshold;
        constants.ShadowSoftness = material.ShadowSoftness;
        constants.ShadowStrength = material.ShadowStrength;
        constants.MidStrength = material.MidStrength;
        constants.LitStrength = material.LitStrength;
        constants.RimStrength = material.RimStrength;
        constants.RimThreshold = material.RimThreshold;
        constants.RimSoftness = material.RimSoftness;
        constants.RimPower = material.RimPower;
        constants.RimColor = material.RimColor;
        constants.RimAlbedoBlend = material.RimAlbedoBlend;
        constants.RimLightBlend = material.RimLightBlend;
        constants.SpecularStrength = material.SpecularStrength;
        constants.SpecularThreshold = material.SpecularThreshold;
        constants.KawaiiBlend = material.KawaiiBlend;
        constants.SkinScatterStrength = material.SkinScatterStrength;
        constants.SkinScatterWrap = material.SkinScatterWrap;
        constants.SkinBacklightStrength = material.SkinBacklightStrength;
        constants.SkinRimScatterStrength = material.SkinRimScatterStrength;
        constants.SkinOilSpecularStrength = material.SkinOilSpecularStrength;
        constants.SkinShadowScatter = material.SkinShadowScatter;
        constants.CastShadowThreshold = material.CastShadowThreshold;
        constants.CastShadowSoftness = material.CastShadowSoftness;
        constants.Reserved.x = static_cast<float>(MaterialSystem::ResolveShadowMode(material));
        constants.Reserved.y = material.ShadowCutoff;
        constants.Transparent0 =
            XMFLOAT4(max(material.IOR, 1.0f), clamp(material.Transmission, 0.0f, 1.0f),
                     clamp(material.TransmissionRoughness, 0.0f, 1.0f), max(material.RefractionStrength, 0.0f));
        constants.Transparent1 =
            XMFLOAT4(max(material.Thickness, 0.0f), max(material.AbsorptionCoefficient.x, 0.0f),
                     max(material.AbsorptionCoefficient.y, 0.0f), max(material.AbsorptionCoefficient.z, 0.0f));
        for (int i = 0; i < kMaterialPartParamCount; ++i)
        {
            WriteMaterialPartConstants(constants, i, material.PartParams[i]);
        }
        constants.AssetNoise = material.Noise;
        constants.AssetBaseColor = material.BaseColor;
        constants.AssetSurface = {material.NormalScale, material.AOStrength, 0, material.AlphaCutoff};
        if (material.RuntimeHandle != 0 || material.LiveSurfaceOverride)
        {
            constants.AssetSurface.z = 1.0f;
        }
        constants.AssetEmission = {material.EmissiveColor.x, material.EmissiveColor.y, material.EmissiveColor.z,
                                   material.EmissiveIntensity};
        auto textureOffset = [](int descriptor) {
            if (descriptor < static_cast<int>(FrameConstants::g_kTEXTURE_SRV_START_INDEX))
            {
                return UINT32_MAX;
            }
            return static_cast<uint32_t>(descriptor) - FrameConstants::g_kTEXTURE_SRV_START_INDEX;
        };
        const uint32_t heightIndex = textureOffset(material.HeightTextureID);
        constants.AssetParallax = {material.ParallaxDepth, material.ParallaxSteps,
                                   heightIndex < 512u ? static_cast<float>(heightIndex) : -1.0f,
                                   static_cast<float>(FrameConstants::g_kTEXTURE_SRV_START_INDEX)};
        constants.AssetTextures = {
            textureOffset(material.MetallicRoughnessID), textureOffset(material.AOTextureID),
            textureOffset(material.EmissiveTextureID),
            static_cast<uint32_t>(material.AssetSurface) |
                (static_cast<uint32_t>(material.DoubleSided ? MaterialCull::None : material.AssetCull) << 2) |
                // 拡張シェーディングモデル（MaterialSurface.hlsli:
                // EncodeShadingModel）：ビット4～6がモデル、8～15が強度。
                ((min(material.ShadingModel, 7u) & 7u) << 4) |
                (static_cast<uint32_t>(clamp(material.ShadingStrength, 0.0f, 1.0f) * 255.0f + 0.5f) << 8)};
        // マテリアルグラフの描画時評価（MaterialGraphVM.hlsli）：bit 16〜25 = プログラムのテクスチャ番号 + 1
        if (const uint32_t program = textureOffset(material.GraphProgramID); program < 512u)
        {
            constants.AssetTextures.w |= (program + 1u) << 16u;
        }
        if (const auto* runtime = MaterialManager::FindRuntime(material.RuntimeHandle))
        {
            const auto& editing = runtime->Editing;
            const bool animatedGraph = material.GraphProgramID >= 0 && runtime->GraphUsesTime;
            const bool displacementScrolls = editing.DisplacementScroll[0] != 0.0f ||
                                             editing.DisplacementScroll[1] != 0.0f;
            const bool animatedDisplacement = runtime->DisplacementTextureDescriptor >= 0 &&
                editing.DisplacementScale != 0.0f && (runtime->LiveDisplacement || displacementScrolls);
            if (animatedGraph || runtime->LiveBakedSurface || animatedDisplacement)
            {
                // bit 26: 時間で変化するマテリアル（MaterialSurface.hlsli）。
                constants.AssetTextures.w |= 1u << 26u;
            }
        }
        constants.LiveToonTextures = {LiveToonTextures::ResolveHeapOffset(material.LiveToonDefPath),
                                      LiveToonTextures::ResolveHeapOffset(material.LiveToonFacePath),
                                      LiveToonTextures::ResolveHeapOffset(material.LiveToonTextureRampPath),
                                      material.LiveToonDefSmoothness ? 1u : 0u};
        constants.LiveToonMaterialParams = {material.LiveToonDefStrength, material.LiveToonFaceStrength,
                                            material.LiveToonTextureRampMultiply, material.LiveToonTextureRampAdd};

        {
            const uint32_t rampSlot = LiveToonStyle::AcquireShadowRampSlot(material.LiveToonShadowRampPath);
            const uint32_t rampRow = static_cast<uint32_t>(std::clamp(material.LiveToonTextureRampRow, 0, 7));
            const uint32_t layer = LiveToonTextures::ResolveHeapOffset(material.LiveToonLayerPath);
            constants.LiveToonTextures2 = {LiveToonTextures::ResolveHeapOffset(material.LiveToonShadeColorPath),
                                           material.LiveToonLayerBlend > 0.0f ? layer : UINT32_MAX,
                                           rampSlot | (rampRow << 8u),
                                           material.LiveToonDefGakumasLayout ? 1u : 0u};
            constants.LiveToonParams2 = {std::clamp(material.LiveToonShadeColorStrength, 0.0f, 1.0f),
                                         std::clamp(material.LiveToonLayerBlend, 0.0f, 1.0f),
                                         std::clamp(material.LiveToonRimMaskStrength, 0.0f, 1.0f),
                                         std::clamp(material.LiveToonSpecularMaskStrength, 0.0f, 1.0f)};
        }

        // 球面法線補間 (SNI) パラメータ: xyz=球中心, w=半径（>0 で有効）
        constants.SniParams = {material.SniSphereCenter.x, material.SniSphereCenter.y, material.SniSphereCenter.z,
                               material.SniEnabled > 0.5f ? material.SniSphereRadius.x : 0.0f};

        return constants;
    }

    // BindAssetSlot が直前に確保した一時定数（フレームの先頭で破棄する）。
    ConstantBuffer3D g_LastAssetSlotConstants{};
    D3D12_GPU_DESCRIPTOR_HANDLE g_LastAssetSlotHandle{};
    bool g_LastAssetSlotValid = false;

    // 各定数スロットへ最後に書いた内容のハッシュ（CPU 側のみ。0 = 未書き込み）。
    // 内容が同じなら、書き込み結合メモリ（アップロードヒープ）への約3KBのコピーを省く。
    std::vector<uint64_t> g_PBRSlotHashes;
    const void* g_PBRSlotHashBase = nullptr;

    // 大きいバッファへ置き換えた PBR 定数バッファ。記録済みの描画が読む可能性があるので、
    // 置き換え時点で未送信だったサブミットを GPU が完了するまで保持する。
    struct RetiredPBRConstantBuffer
    {
        UINT64 Fence = 0;
        ComPtr<ID3D12Resource> Buffer;
    };
    std::vector<RetiredPBRConstantBuffer> g_RetiredPBRConstantBuffers;

    void StorePBRConstants(const void* base, UINT frameSlot, UINT totalSlots, UINT8* dst, const PBRConstants& constants)
    {
        if (g_PBRSlotHashBase != base || g_PBRSlotHashes.size() != totalSlots)
        {
            // バッファが作り直された：記録を捨てて、全スロットを書き直す。
            g_PBRSlotHashBase = base;
            g_PBRSlotHashes.assign(totalSlots, 0);
        }
        uint64_t hash = HashGeometry(&constants, sizeof(constants));
        if (hash == 0)
        {
            hash = 1;
        }
        if (frameSlot < totalSlots)
        {
            if (g_PBRSlotHashes[frameSlot] == hash)
            {
                return;
            }
            g_PBRSlotHashes[frameSlot] = hash;
        }
        memcpy(dst, &constants, sizeof(constants));
    }

    const MaterialComponent& GetDeferredLightingMaterial()
    {
        static MaterialComponent defaultMaterial{};
        // 選んだエンティティを覚えておき、毎フレームの全走査を省く。
        // 候補の追加・ShaderClass の変更に追従するため、一定回数ごとに選び直す。
        static EntityID cachedEntity = g_kINVALID_ENTITY;
        static ShaderClass cachedClass = ShaderClass::PBR;
        static uint32_t callsSinceScan = 0;
        constexpr uint32_t kRescanInterval = 30;
        if (cachedEntity != g_kINVALID_ENTITY && callsSinceScan < kRescanInterval)
        {
            if (Registry::IsAlive(cachedEntity) && ComponentManager::HasComponent<MaterialComponent>(cachedEntity))
            {
                const auto& cached = ComponentManager::GetComponentUnchecked<MaterialComponent>(cachedEntity);
                if (cached.ShaderClassMode == MaterialMode::Manual && cached.ShaderClass == cachedClass)
                {
                    ++callsSinceScan;
                    return cached;
                }
            }
        }
        callsSinceScan = 0;
        cachedEntity = g_kINVALID_ENTITY;

        EntityID fallbackEntity = g_kINVALID_ENTITY;
        EntityID litEntity = g_kINVALID_ENTITY;
        EntityID selfShadowEntity = g_kINVALID_ENTITY;
        EntityID toonEntity = g_kINVALID_ENTITY;

        for (EntityID entity : World::GetView<MaterialComponent>())
        {
            const auto& material = ComponentManager::GetComponentUnchecked<MaterialComponent>(entity);
            if (material.ShaderClassMode != MaterialMode::Manual)
            {
                continue;
            }

            if (fallbackEntity == g_kINVALID_ENTITY)
            {
                fallbackEntity = entity;
            }
            if (material.ShaderClass == ShaderClass::Lit && litEntity == g_kINVALID_ENTITY)
            {
                litEntity = entity;
            }
            if (material.ShaderClass == ShaderClass::SelfShadow && selfShadowEntity == g_kINVALID_ENTITY)
            {
                selfShadowEntity = entity;
            }
            if (material.ShaderClass == ShaderClass::Toon && toonEntity == g_kINVALID_ENTITY)
            {
                toonEntity = entity;
            }
        }

        EntityID chosen = g_kINVALID_ENTITY;
        if (litEntity != g_kINVALID_ENTITY)
        {
            chosen = litEntity;
        }
        else if (selfShadowEntity != g_kINVALID_ENTITY)
        {
            chosen = selfShadowEntity;
        }
        else if (toonEntity != g_kINVALID_ENTITY)
        {
            chosen = toonEntity;
        }
        else if (fallbackEntity != g_kINVALID_ENTITY)
        {
            chosen = fallbackEntity;
        }

        if (chosen == g_kINVALID_ENTITY)
        {
            return defaultMaterial;
        }
        const auto& chosenMaterial = ComponentManager::GetComponentUnchecked<MaterialComponent>(chosen);
        cachedEntity = chosen;
        cachedClass = chosenMaterial.ShaderClass;
        return chosenMaterial;
    }

} // 名前空間

void MaterialBindings::FillObjectConstants(ConstantBuffer3D& constants, EntityID entity)
{
    constants.ObjectBoundsCenter = {0.0f, 0.0f, 0.0f, static_cast<float>(entity & 0xFFFFFFu)};
    constants.ObjectBoundsExtents = {0.0f, 0.0f, 0.0f, 0.0f};
    if (entity != g_kINVALID_ENTITY && ComponentManager::HasComponent<AABBComponent>(entity))
    {
        const auto& bounds = ComponentManager::GetComponentUnchecked<AABBComponent>(entity);
        if (bounds.Extents.x > 0.0f || bounds.Extents.y > 0.0f || bounds.Extents.z > 0.0f)
        {
            constants.ObjectBoundsCenter.x = bounds.Center.x;
            constants.ObjectBoundsCenter.y = bounds.Center.y;
            constants.ObjectBoundsCenter.z = bounds.Center.z;
            constants.ObjectBoundsExtents = {bounds.Extents.x, bounds.Extents.y, bounds.Extents.z, 1.0f};
        }
    }
    // ディスプレイスメントのピクセル単位の細部法線（無効なら x = -1）
    VertexDeformation::GetPixelDetail(entity, constants.DisplacementDetail0, constants.DisplacementDetail1);
}

GPUMaterialData MaterialBindings::BuildGpuSceneMaterial(const MaterialComponent& material)
{
    GPUMaterialData result{};
    result.BaseColor = material.BaseColor;
    result.BaseColor.w *= material.Alpha;
    result.Surface = XMFLOAT4(material.Metallic, material.Roughness, material.Fresnel, material.NormalBlend);
    result.AlbedoTextureIndex = material.TextureID >= 0 ? static_cast<uint32_t>(material.TextureID) : UINT32_MAX;
    result.NormalTextureIndex = material.NormalMapID >= 0 ? static_cast<uint32_t>(material.NormalMapID) : UINT32_MAX;
    result.Flags = (material.UseTexture ? 1u : 0u) | (MaterialSystem::IsTransparentMaterial(material) ? 2u : 0u) |
                   (material.DoubleSided ? 4u : 0u);
    result.ShaderClass = static_cast<uint32_t>(material.ShaderClass);
    result.ShaderMode = static_cast<uint32_t>(material.ShaderClassMode);
    const auto constants = BuildPBRConstantsFromMaterial(material);
    result.QuadSharing = VisibilityMaterialRate::Classify(result.Flags, result.NormalTextureIndex, constants);
    static_assert(sizeof(constants) <= sizeof(result.ShadingParameters));
    result.ParameterVectorCount = (sizeof(constants) + 15) / 16;
    memcpy(result.ShadingParameters.data(), &constants, sizeof(constants));
    if (const auto* runtime = MaterialManager::FindRuntime(material.RuntimeHandle);
        runtime && runtime->DisplacementTextureDescriptor >= 0 && runtime->Editing.DisplacementScale != 0)
    {
        const int descriptor = runtime->DisplacementTextureDescriptor - FrameConstants::g_kTEXTURE_SRV_START_INDEX;
        if (descriptor >= 0 && descriptor < int(FrameConstants::g_kMAX_SRVS))
        {
            const auto& source = runtime->Editing;
            result.Displacement = {static_cast<float>(descriptor), source.DisplacementScale,
                                   source.DisplacementScroll[0], source.DisplacementScroll[1]};
            // 超解像のリアルタイム計算（高さマップを焼いた式を、ピクセルでも評価する）
            if (runtime->HasRealtimeDetail())
            {
                const int program = runtime->DetailProgramSrv - FrameConstants::g_kTEXTURE_SRV_START_INDEX;
                if (program >= 0 && program < 512)
                {
                    result.RealtimeDetailProgram = static_cast<uint32_t>(program) + 1u;
                }
            }
        }
    }
    return result;
}

D3D12_GPU_VIRTUAL_ADDRESS MaterialBindings::GetPBRConstantBufferAddress(UINT slot)
{
    if (!m_PBRConstantBuffer)
    {
        return 0;
    }
    UINT safeSlot;
    if (slot < m_PBRSlotCapacity)
    {
        safeSlot = slot;
    }
    else
    {
        safeSlot = 0;
    }
    const UINT frameSlot = GraphicsDevice::GetFrameIndex() * m_PBRSlotCapacity + safeSlot;
    return m_PBRConstantBuffer->GetGPUVirtualAddress() + UINT64(frameSlot) * g_kPBR_CB_ALIGNED_SIZE;
}

void MaterialBindings::SetMaterial(const EntityID entityID, const MaterialComponent& material)
{
    if (!m_pPBRCbvDataBegin || !m_PBRConstantBuffer || !m_CommandList)
    {
        return;
    }

    UINT slot;
    if (entityID < g_kMAX_ENTITIES)
    {
        slot = entityID + 1;
    }
    else
    {
        slot = 0;
    }
    static_assert(sizeof(PBRConstants) <= g_kPBR_CB_ALIGNED_SIZE,
                  "Material constants must fit within one per-entity frame slot");
    static_assert(offsetof(PBRConstants, AssetBaseColor) == 146 * 16);
    const auto textureHeap = FrameConstants::GetCbvHeap();
    if (textureHeap)
    {
        m_CommandList->SetGraphicsRootDescriptorTable(
            18, CD3DX12_GPU_DESCRIPTOR_HANDLE(textureHeap->GetGPUDescriptorHandleForHeapStart(),
                                              FrameConstants::g_kTEXTURE_SRV_START_INDEX,
                                              FrameConstants::GetCbvIncrementSize()));
    }
    if (material.RuntimeHandle != 0)
    {
        auto& runtime = MaterialManager::GetRuntime(material.RuntimeHandle);
        MaterialManager::MarkUsed(runtime);
        if (!runtime.Constants)
        {
            const auto heap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_UPLOAD);
            const auto description = CD3DX12_RESOURCE_DESC::Buffer(g_kPBR_CB_ALIGNED_SIZE * g_kFRAME_COUNT);
            if (FAILED(m_Device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &description,
                                                         D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                         IID_PPV_ARGS(&runtime.Constants))) ||
                FAILED(runtime.Constants->Map(0, nullptr, reinterpret_cast<void**>(&runtime.MappedConstants))))
            {
                runtime.Error = "Failed to create material constant buffer";
                runtime.Constants.Reset();
                return;
            }
        }
        const auto frame = GraphicsDevice::GetFrameIndex();
        if (runtime.UploadedRevision[frame] != runtime.Revision)
        {
            // 定数の構築（約3KB）は、このフレームスロットへ未アップロードのときだけ行う。
            const PBRConstants constants = BuildPBRConstantsFromMaterial(material);
            memcpy(runtime.MappedConstants + frame * g_kPBR_CB_ALIGNED_SIZE, &constants, sizeof(constants));
            runtime.UploadedRevision[frame] = runtime.Revision;
        }
        else if (material.Noise[0].Width != 0)
        {
            NoiseCacheBindings::Request(); // 構築を省いても、ノイズキャッシュの要求は従来どおり行う。
        }
        m_CommandList->SetGraphicsRootConstantBufferView(3, runtime.Constants->GetGPUVirtualAddress() +
                                                                frame * g_kPBR_CB_ALIGNED_SIZE);
        return;
    }

    if (!EnsurePBRSlotCapacity(slot + 1))
    {
        slot = 0; // スロット範囲外のエンティティと同じ代替
    }
    const PBRConstants constants = BuildPBRConstantsFromMaterial(material);
    const UINT frameSlot = GraphicsDevice::GetFrameIndex() * m_PBRSlotCapacity + slot;
    auto* dst = static_cast<UINT8*>(m_pPBRCbvDataBegin) + size_t(frameSlot) * g_kPBR_CB_ALIGNED_SIZE;
    StorePBRConstants(m_pPBRCbvDataBegin, frameSlot, m_PBRSlotCapacity * g_kFRAME_COUNT, dst, constants);
    m_CommandList->SetGraphicsRootConstantBufferView(3, GetPBRConstantBufferAddress(slot));
}

bool MaterialBindings::SetPreviewMaterial(const MaterialComponent& material, ID3D12Resource* buffer, UINT textureBase,
                                          UINT partIndex, UINT partsPerFrame, uint8_t* persistentMapping,
                                          bool useVertexColor)
{
    if (!buffer)
    {
        return false;
    }
    if (material.GraphProgramID >= 0)
    {
        // グラフのプログラム / テクスチャは通常のテクスチャ表にあるので、シーンと同じ基点で読む
        textureBase = FrameConstants::g_kTEXTURE_SRV_START_INDEX;
    }
    auto constants = BuildPBRConstantsFromMaterial(material);
    constants.AssetSurface.z = useVertexColor ? 0.0f : 1.0f;
    auto offset = [textureBase](int descriptor) {
        return descriptor >= static_cast<int>(textureBase) ? static_cast<uint32_t>(descriptor) - textureBase
                                                           : UINT32_MAX;
    };
    constants.AssetTextures.x = offset(material.MetallicRoughnessID);
    constants.AssetTextures.y = offset(material.AOTextureID);
    constants.AssetTextures.z = offset(material.EmissiveTextureID);
    const uint32_t heightIndex = offset(material.HeightTextureID);
    constants.AssetParallax.z = heightIndex < 512u ? static_cast<float>(heightIndex) : -1.0f;
    constants.AssetParallax.w = static_cast<float>(textureBase);
    // Rebase scene texture indices to the preview material table.
    const auto previewToonOffset = [&offset](uint32_t sceneIndex) {
        return sceneIndex < 512u ? offset(FrameConstants::g_kTEXTURE_SRV_START_INDEX + sceneIndex) : UINT32_MAX;
    };
    constants.LiveToonTextures.x = previewToonOffset(constants.LiveToonTextures.x);
    constants.LiveToonTextures.y = previewToonOffset(constants.LiveToonTextures.y);
    constants.LiveToonTextures.z = previewToonOffset(constants.LiveToonTextures.z);
    uint8_t* mapped = persistentMapping;
    if (!mapped && FAILED(buffer->Map(0, nullptr, reinterpret_cast<void**>(&mapped))))
    {
        return false;
    }
    const auto frameOffset = (GraphicsDevice::GetFrameIndex() * partsPerFrame + partIndex) * g_kPBR_CB_ALIGNED_SIZE;
    memcpy(mapped + frameOffset, &constants, sizeof(constants));
    if (!persistentMapping)
    {
        buffer->Unmap(0, nullptr);
    }
    m_CommandList->SetGraphicsRootConstantBufferView(3, buffer->GetGPUVirtualAddress() + frameOffset);
    m_CommandList->SetGraphicsRootDescriptorTable(
        18, CD3DX12_GPU_DESCRIPTOR_HANDLE(FrameConstants::GetCbvHeap()->GetGPUDescriptorHandleForHeapStart(),
                                          textureBase, FrameConstants::GetCbvIncrementSize()));
    return true;
}

uint64_t MaterialBindings::GetMaterialBatchHash(const MaterialComponent& material)
{
    // アセットマテリアルの定数は Binding から作られ、変更のたびに Revision が進む（SetMaterial のアップロード判定と同じ前提）。
    // 約3KBの定数を作って全バイトをハッシュする代わりに、ハンドルとリビジョンで識別する。
    if (material.RuntimeHandle != 0 && !material.LiveSurfaceOverride)
    {
        if (const auto* runtime = MaterialManager::FindRuntime(material.RuntimeHandle))
        {
            if (material.Noise[0].Width != 0)
            {
                NoiseCacheBindings::Request(); // 定数の構築を省いても、ノイズキャッシュの要求は従来どおり行う。
            }
            uint64_t hash = 0x9e3779b97f4a7c15ull;
            hash ^= material.RuntimeHandle + 0x9e3779b97f4a7c15ull + (hash << 6) + (hash >> 2);
            hash ^= runtime->Revision + 0x9e3779b97f4a7c15ull + (hash << 6) + (hash >> 2);
            return hash;
        }
    }

    const PBRConstants constants = BuildPBRConstantsFromMaterial(material);
    uint64_t hash = HashGeometry(&constants, sizeof(constants));

    struct BatchMaterialState
    {
        int ShaderMode = 0;
        int ShaderClassValue = 0;
        float Alpha = 1.0f;
        UINT IsTransparent = 0;
        UINT UseTexture = 0;
        UINT UseNormalMap = 0;
    } state{};

    state.ShaderMode = static_cast<int>(material.ShaderClassMode);
    state.ShaderClassValue = static_cast<int>(material.ShaderClass);
    state.Alpha = material.Alpha;
    state.IsTransparent = static_cast<UINT>(material.IsTransparent);
    state.UseTexture = static_cast<UINT>(material.UseTexture);
    state.UseNormalMap = static_cast<UINT>(material.NormalMapID >= 0);
    const uint64_t stateHash = HashGeometry(&state, sizeof(state));

    hash ^= stateHash + 0x9e3779b97f4a7c15ull + (hash << 6) + (hash >> 2);
    return hash;
}

void MaterialBindings::BindAssetSlot(EntityID entity, const MaterialComponent& material, int modelTexture)
{
    ConstantBuffer3D constants;
    memcpy(&constants, FrameConstants::GetConstantBufferPtr() + entity * FrameConstants::g_kCB_ALIGNED_SIZE,
           sizeof(constants));
    constants.UseTexture = static_cast<int>(material.UseTexture);
    const bool useModelTexture = material.RuntimeHandle == 0 && !material.LiveSurfaceOverride && modelTexture >= 0;
    if (useModelTexture)
    {
        constants.UseTexture = 1;
    }
    constants.UseNormalMap = static_cast<int>(material.NormalMapID >= 0);
    constants.MaterialMode = static_cast<int>(material.ShaderClassMode);
    constants.ShaderClass = static_cast<int>(material.ShaderClass);
    constants.MaterialMetallic = material.Metallic;
    constants.MaterialRoughness = material.Roughness;
    constants.MaterialFresnel = material.Fresnel;
    constants.MaterialAlpha = material.Alpha;
    constants.MaterialIsTransparent = static_cast<int>(material.IsTransparent);
    if (TransmittanceShadows::IsActive())
    {
        bool thinSheet = false;
        if (ComponentManager::HasComponent<SpriteComponent>(entity))
        {
            thinSheet = ComponentManager::GetComponentUnchecked<SpriteComponent>(entity).Is3D;
        }
        if (ComponentManager::HasComponent<MeshComponent>(entity))
        {
            const auto& mesh = ComponentManager::GetComponentUnchecked<MeshComponent>(entity);
            const auto& extents = mesh.LocalBoundsExtents;
            thinSheet |= mesh.HasLocalBounds && min(extents.x, min(extents.y, extents.z)) < 0.000001f;
        }
        if (thinSheet)
        {
            constants.MaterialIsTransparent |= 2;
        }
    }
    // 直前に確保した一時定数と内容が同じなら（同じエンティティの複数セクションが同じマテリアルを使う場合など）、
    // 新しく確保せずにそのハンドルを使い回す。一時定数は1フレームの数に限りがあり、確保のたびにコピーも発生する。
    if (!g_LastAssetSlotValid || memcmp(&g_LastAssetSlotConstants, &constants, sizeof(constants)) != 0)
    {
        g_LastAssetSlotHandle = FrameConstants::AllocateTransientConstantBuffer(constants);
        g_LastAssetSlotValid = g_LastAssetSlotHandle.ptr != 0;
        if (g_LastAssetSlotValid)
        {
            memcpy(&g_LastAssetSlotConstants, &constants, sizeof(constants));
        }
    }
    m_CommandList->SetGraphicsRootDescriptorTable(0, g_LastAssetSlotHandle);
    SetMaterial(entity, material);
    int base = TextureManager::GetDefaultTextureIndex();
    int normal = base;
    if (material.TextureID >= 0)
    {
        base = material.TextureID;
    }
    if (useModelTexture)
    {
        base = modelTexture;
    }
    if (material.NormalMapID >= 0)
    {
        normal = material.NormalMapID;
    }
    const auto heap = FrameConstants::GetCbvHeap()->GetGPUDescriptorHandleForHeapStart();
    m_CommandList->SetGraphicsRootDescriptorTable(
        1, CD3DX12_GPU_DESCRIPTOR_HANDLE(heap, base, FrameConstants::GetCbvIncrementSize()));
    m_CommandList->SetGraphicsRootDescriptorTable(
        6, CD3DX12_GPU_DESCRIPTOR_HANDLE(heap, normal, FrameConstants::GetCbvIncrementSize()));
    for (int descriptor : {base, normal, material.MetallicRoughnessID, material.AOTextureID, material.EmissiveTextureID,
                           material.HeightTextureID})
    {
        if (descriptor >= 0)
        {
            TextureManager::TouchTexture(descriptor);
        }
    }
}

void MaterialBindings::BeginFrame()
{
    // 一時定数のスロットがフレームの先頭で巻き戻るので、使い回しのキャッシュも捨てる。
    g_LastAssetSlotValid = false;
    ReleaseCompletedPBRConstantBuffers();
}

void MaterialBindings::ResetPBRSlotCache()
{
    g_PBRSlotHashes.clear();
    g_PBRSlotHashBase = nullptr;
}

bool MaterialBindings::AllocatePBRConstantBuffer(UINT slotCapacity, ComPtr<ID3D12Resource>& buffer, void*& mapped)
{
    const UINT64 bufferBytes = UINT64(g_kPBR_CB_ALIGNED_SIZE) * slotCapacity * g_kFRAME_COUNT;
    const auto heap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_UPLOAD);
    const auto description = CD3DX12_RESOURCE_DESC::Buffer(bufferBytes);
    if (FAILED(m_Device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &description,
                                                 D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&buffer))))
    {
        return false;
    }
    if (FAILED(buffer->Map(0, nullptr, &mapped)))
    {
        buffer.Reset();
        return false;
    }
    buffer->SetName(L"PBR Constants");
    return true;
}

void MaterialBindings::RetirePBRConstantBuffer()
{
    if (!m_PBRConstantBuffer)
    {
        return;
    }
    g_RetiredPBRConstantBuffers.push_back({GraphicsDevice::GetPendingSubmissionFence(), m_PBRConstantBuffer});
    m_PBRConstantBuffer.Reset();
    m_pPBRCbvDataBegin = nullptr;
    m_PBRSlotCapacity = 0;
}

void MaterialBindings::ReleaseCompletedPBRConstantBuffers()
{
    const UINT64 completedFence = GraphicsDevice::GetCompletedFence();
    std::erase_if(g_RetiredPBRConstantBuffers, [completedFence](const RetiredPBRConstantBuffer& retired) {
        return retired.Fence <= completedFence;
    });
}

bool MaterialBindings::CreatePBRConstantBuffer()
{
    RetirePBRConstantBuffer();

    ComPtr<ID3D12Resource> buffer;
    void* mapped = nullptr;
    if (!AllocatePBRConstantBuffer(g_kPBR_CB_INITIAL_SLOT_COUNT, buffer, mapped))
    {
        return false;
    }
    m_PBRConstantBuffer = std::move(buffer);
    m_pPBRCbvDataBegin = mapped;
    m_PBRSlotCapacity = g_kPBR_CB_INITIAL_SLOT_COUNT;
    ResetPBRSlotCache(); // 新しいバッファは未書き込みなので、書き込み済みハッシュを捨てる
    return true;
}

bool MaterialBindings::EnsurePBRSlotCapacity(UINT requiredSlots)
{
    if (requiredSlots <= m_PBRSlotCapacity)
    {
        return true;
    }
    if (!m_PBRConstantBuffer || requiredSlots > g_kPBR_CB_SLOT_COUNT)
    {
        return false;
    }

    UINT newCapacity = m_PBRSlotCapacity;
    while (newCapacity < requiredSlots)
    {
        newCapacity *= 2;
    }
    newCapacity = (std::min)(newCapacity, g_kPBR_CB_SLOT_COUNT);

    ComPtr<ID3D12Resource> newBuffer;
    void* newMapped = nullptr;
    if (!AllocatePBRConstantBuffer(newCapacity, newBuffer, newMapped))
    {
        return false;
    }

    // このフレームで書き込み済みのスロット（スロット 0 のディファード照明マテリアルなど）は、
    // このフレームの後半に新しいバッファ経由で参照されることがあるので、現フレームの領域を引き継ぐ。
    // 他のフレームの領域は、そのフレームを記録するときに書き直される。
    const UINT frameIndex = GraphicsDevice::GetFrameIndex();
    const size_t slotBytes = g_kPBR_CB_ALIGNED_SIZE;
    const auto* oldFrameRegion =
        static_cast<const UINT8*>(m_pPBRCbvDataBegin) + size_t(frameIndex) * m_PBRSlotCapacity * slotBytes;
    auto* newFrameRegion = static_cast<UINT8*>(newMapped) + size_t(frameIndex) * newCapacity * slotBytes;
    memcpy(newFrameRegion, oldFrameRegion, size_t(m_PBRSlotCapacity) * slotBytes);

    RetirePBRConstantBuffer();
    m_PBRConstantBuffer = std::move(newBuffer);
    m_pPBRCbvDataBegin = newMapped;
    m_PBRSlotCapacity = newCapacity;
    ResetPBRSlotCache();
    return true;
}

void MaterialBindings::UpdateDeferredLightingMaterial()
{
    if (m_pPBRCbvDataBegin)
    {
        PBRConstants pbrConstants = BuildPBRConstantsFromMaterial(GetDeferredLightingMaterial());
        const UINT frameSlot = GraphicsDevice::GetFrameIndex() * m_PBRSlotCapacity;
        auto* pbrDst = static_cast<UINT8*>(m_pPBRCbvDataBegin) + size_t(frameSlot) * g_kPBR_CB_ALIGNED_SIZE;
        StorePBRConstants(m_pPBRCbvDataBegin, frameSlot, m_PBRSlotCapacity * g_kFRAME_COUNT, pbrDst, pbrConstants);
    }
}





