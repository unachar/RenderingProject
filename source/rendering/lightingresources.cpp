#include "pch.h"
#include "livetoonstyle.h"
#include "gpumemorybudget.h"
#include "rendertargets.h"
#include "envflags.h"
#include "transmittanceshadows.h"
#include "materialmanager.h"
#include "texturemipbias.h"
#include "lightingresources.h"
#include "graphicsdevice.h"
#include "shaderpaths.h"
#include "world.h"
#include "ecs.h"
#include "texturemanager.h"
#include "componentmanager.h"
#include "imguimanager.h"
#include "materialsystem.h"
#include "light.h"
#include "camera.h"
#include "atmosphere.h"
#include "atmospherelut.h"
#include "heightfogconstants.h"
#include "advancedeffects.h"
#include "daynightcycle.h"
#include "vertexdeformation.h"
#include "proceduralinstances.h"
#include "editorvisibility.h"
#include "raytracing.h"
#include "renderersettings.h"
#include "localheightfog.h"
#include "lightinstancebuilder.h"
#include "megalights.h"
#include "cpuculling.h"
#include "renderprofiler.h"
#include <cmath>
#include <cstddef>
#include <optional>
#include <limits>
#include <type_traits>
#include <climits>
#include "frameconstants.h"
#include "materialbindings.h"
#include "instancingsystem.h"
#include "shadowpageregions.h"
#include "shadowcasterfrustum.h"
#include "renderquality.h"
#include "weatherflashsurface.h"

namespace
{
    struct RuntimeLightState
    {
        LightComponent Component{};
        XMFLOAT3 Position = {0.0f, 0.0f, 0.0f};
        bool HasLight = false;
    };

    RuntimeLightState g_CachedDirectionalLight{};
    RuntimeLightState g_CachedAnyLight{};
    RuntimeLightState g_CachedShadowLight{};

    struct ShadowRenderPass
    {
        XMMATRIX ViewProjection = XMMatrixIdentity();
        XMFLOAT4 Params = {};
        UINT Layer = 0;
        UINT X = 0;
        UINT Y = 0;
        UINT Width = RendererState::GetShadowMapSize();
        UINT Height = RendererState::GetShadowMapSize();
        int LogicalPageX = 0, LogicalPageY = 0;
        UINT VirtualLevel = 0;
        bool ClearLayer = true;
        bool VirtualPage = false;
        bool NeedsRender = true;
        bool StaticNeedsRender = true;
    };

    XMMATRIX g_ShadowLightViewProjections[RendererState::g_kMAX_SHADOW_LIGHTS]{};
    XMFLOAT4 g_ShadowMapParams[RendererState::g_kMAX_SHADOW_LIGHTS]{};
    EntityID g_ShadowLightEntities[RendererState::g_kMAX_SHADOW_LIGHTS]{};
    UINT g_ShadowLightCount = 0;
    std::array<UINT, RendererState::g_kMAX_SHADOW_LIGHTS> g_DirectionalShadowSlots{};
    ShadowRenderPass g_ShadowRenderPasses[RendererState::g_kMAX_SHADOW_PASSES]{};
    UINT g_ShadowRenderPassCount = 0;
    EntityID g_VirtualShadowLightEntity = g_kINVALID_ENTITY;
    XMMATRIX g_VirtualShadowViewProjections[RendererState::g_kMAX_VIRTUAL_SHADOW_LEVELS]{};
    XMFLOAT4 g_VirtualShadowParams[RendererState::g_kMAX_VIRTUAL_SHADOW_LEVELS]{};
    XMFLOAT4 g_VirtualShadowPageOrigins[RendererState::g_kMAX_VIRTUAL_SHADOW_LEVELS]{};
    uint32_t g_VirtualShadowResidencyRows[RendererState::g_kMAX_VIRTUAL_SHADOW_LEVELS]
                                         [RendererState::g_kVIRTUAL_SHADOW_PAGES_PER_DIMENSION]{};

    struct VirtualShadowPhysicalPageCache
    {
        int GlobalPageX = INT_MIN;
        int GlobalPageY = INT_MIN;
        uint64_t ProjectionKey = 0;
        uint64_t ContentKey = 0;
        uint64_t StaticContentKey = 0;
        bool StaticValid = false;
        bool Valid = false;
    };

    VirtualShadowPhysicalPageCache g_VirtualShadowPageCache[RendererState::g_kMAX_VIRTUAL_SHADOW_LEVELS]
                                                           [RendererState::g_kVIRTUAL_SHADOW_PAGES_PER_DIMENSION]
                                                           [RendererState::g_kVIRTUAL_SHADOW_PAGES_PER_DIMENSION]{};
    UINT g_VirtualShadowLevelCount = 0;
    float g_DirectionalShadowMode = 0.0f;
    uint64_t g_PreviousVirtualShadowCacheKey = 0;
    bool g_VirtualShadowCacheHit = false;
    bool g_StaticShadowCacheAvailable = false;
    LightingResources::ShadowCasterSubset g_ShadowCasterSubset = LightingResources::ShadowCasterSubset::All;
    UINT g_CurrentShadowPassIndex = 0;
    bool g_LightCacheValid = false;
    uint64_t g_FrameSerial = 0;
    uint64_t g_LightConstantsSerial = 0;
    EntityID g_CurrentSkySunEntity = g_kINVALID_ENTITY;
    uint64_t g_ShadowConstantsSerial = 0;
    UINT g_ShadowConstantsPassIndex = UINT_MAX;
    bool g_ShadowConstantsTransmissionEnabled = false;
    float g_LightConstantsStrength = -1.0f;
    ComPtr<ID3D12Resource> g_LightTileIndexBuffers[RendererState::g_kFRAME_COUNT];
    uint32_t* g_LightTileIndexData[RendererState::g_kFRAME_COUNT]{};
    LightingResources::LightGridStats g_LightGridStats{};

    struct LightConstants
    {
        XMFLOAT4 LightDirection = {0.0f, 1.0f, 0.0f, 0.0f};
        XMFLOAT4 LightColor = {1.0f, 1.0f, 1.0f, 1.0f};
        XMFLOAT4 LightPositionType = {0.0f, 0.0f, 0.0f, 0.0f};
        XMFLOAT4 LightExtra = {0.95f, 0.85f, 0.35f, 0.0f};
        XMFLOAT4 LightCount = {0.0f, 0.0f, 0.0f, 0.0f};
        XMFLOAT4 LightDirections[RendererState::g_kMAX_SHADER_LIGHTS]{};
        XMFLOAT4 LightColors[RendererState::g_kMAX_SHADER_LIGHTS]{};
        XMFLOAT4 LightPositionTypes[RendererState::g_kMAX_SHADER_LIGHTS]{};
        XMFLOAT4 LightExtras[RendererState::g_kMAX_SHADER_LIGHTS]{};
        XMMATRIX LightViewProjections[RendererState::g_kMAX_SHADER_LIGHTS]{};
        XMFLOAT4 LightShadowData[RendererState::g_kMAX_SHADER_LIGHTS]{};
        XMFLOAT4 LightFlags[RendererState::g_kMAX_SHADER_LIGHTS]{};
        XMMATRIX VirtualShadowViewProjections[RendererState::g_kMAX_VIRTUAL_SHADOW_LEVELS]{};
        XMFLOAT4 VirtualShadowParams[RendererState::g_kMAX_VIRTUAL_SHADOW_LEVELS]{};
        XMFLOAT4 VirtualShadowPageOrigins[RendererState::g_kMAX_VIRTUAL_SHADOW_LEVELS]{};
        XMUINT4 VirtualShadowResidency[RendererState::g_kMAX_VIRTUAL_SHADOW_LEVELS * 4]{};
        XMFLOAT4 VirtualShadowGlobal = {0.0f, 0.0f, 1.0f, 0.20f};
        XMFLOAT4 ShadowRuntimeGlobal = {1.0f, 0.8f, 8.0f, 0.0f};
        XMFLOAT4 ShadowDebugGlobal = {0.0f, 0.0f, 128.0f, 16.0f};
        XMFLOAT4 DistanceFieldData0[RendererState::g_kMAX_DISTANCE_FIELD_SHADOW_OBJECTS]{};
        XMFLOAT4 DistanceFieldData1[RendererState::g_kMAX_DISTANCE_FIELD_SHADOW_OBJECTS]{};
        XMFLOAT4 DistanceFieldGlobal = {0.0f, 30.0f, 12.0f, 0.0f};
        XMFLOAT4 LocalFogData0[RendererState::g_kMAX_LOCAL_HEIGHT_FOG_VOLUMES]{};
        XMFLOAT4 LocalFogData1[RendererState::g_kMAX_LOCAL_HEIGHT_FOG_VOLUMES]{};
        XMFLOAT4 LocalFogColors[RendererState::g_kMAX_LOCAL_HEIGHT_FOG_VOLUMES]{};
        XMFLOAT4 LocalFogGlobal = {0.0f, 0.0f, 0.0f, 0.0f};
        XMFLOAT4 AtmosphereParams0 = {1.0f, 0.42f, 0.075f, 0.36f};
        XMFLOAT4 AtmosphereParams1 = {0.18f, 0.22f, 0.76f, 0.030f};
        XMFLOAT4 AtmosphereColor0 = {0.46f, 0.62f, 1.0f, 0.55f};
        XMFLOAT4 AtmosphereColor1 = {1.0f, 0.82f, 0.56f, 0.035f};
        XMFLOAT4 AtmosphereCamera = {0.0f, 0.0f, 0.0f, 0.0f};
        XMFLOAT4 SkySunDirection{};
        XMFLOAT4 SkyParameters{};
        XMFLOAT4 LightIesProfiles[RendererState::g_kMAX_SHADER_LIGHTS]{}; // z: shadow source radius (m)
        XMFLOAT4 LiveToonStyle[::LiveToonStyle::kVectorCount]{}; // livetoonstyle.h（HLSL: LiveToonStyle0..9）
        XMFLOAT4 ReflectionProbeCenters[8]{};
        XMFLOAT4 ReflectionProbeSettings[8]{};
        // x = テクスチャ Mip LOD バイアス、y = 2^x（texturemipbias.h。HLSL: TextureSamplingParams）
        XMFLOAT4 TextureSamplingParams = {0.0f, 1.0f, 0.0f, 0.0f};
        // 高さフォグ（HLSL: HeightFogParams0..4。内容は heightfogconstants.h の HeightFogShader::Build）
        XMFLOAT4 HeightFogParams[HeightFogShader::kVectorCount]{};
        XMFLOAT4 SkySunToaIrradiance{}; // rgb: automatic sun above the atmosphere; w: selected automatic sun
    };

    float GetShadowSourceRadius(const LightComponent& light)
    {
        if (!light.CastShadow || light.RenderMode != LightRenderMode::Physical ||
            (light.Type != LightType::Point && light.Type != LightType::Spot) || !std::isfinite(light.SourceRadius))
        {
            return 0.0f;
        }
        return clamp(light.SourceRadius, 0.0f, max(light.Range, 0.0f));
    }

    static_assert(offsetof(LightConstants, SkySunToaIrradiance) == 30864);
    static_assert(sizeof(LightConstants) <= RendererState::g_kLIGHT_CB_ALIGNED_SIZE,
                  "Light constant buffer size accounting must match the CPU structure");

    struct ShadowConstants
    {
        XMMATRIX LightViewProjection{};
        XMFLOAT4 ShadowMapParams = {1.0f / RendererState::GetShadowMapSize(), 0.0015f, 0.0025f, 1.0f};
        XMFLOAT4 ShadowFilterParams = {1.0f, 0.0f, 0.0f, 0.0f};
    };

    UINT GetShadowConstantBufferSlot(UINT shadowIndex)
    {
        const UINT safeShadowIndex = min(shadowIndex, RendererState::g_kMAX_SHADOW_PASSES - 1);
        return GraphicsDevice::GetFrameIndex() * RendererState::g_kMAX_SHADOW_PASSES + safeShadowIndex;
    }

    // 負荷削減：キャスター判定（マテリアル解決・名前比較・頂点変形の検索）と境界球はフレームに 1 回だけ計算する。
    // 以前は影のページ（最大 64）・シャドウパス・距離場など、呼ばれるたびにエンティティごとに計算していた
    struct ShadowBoundsCache
    {
        uint64_t Serial = UINT64_MAX;
        bool Caster = false;
        XMFLOAT3 Center{};
        float Radius = 0.0f;
    };

    const ShadowBoundsCache& GetShadowBounds(EntityID entity);

    struct ShadowFocusBounds
    {
        XMVECTOR Center;
        float Radius;
    };

    void BuildShadowFocusBounds(XMVECTOR& outCenter, float& outRadius);
    void BuildShadowViewProjection(const RuntimeLightState& runtimeLight, const ShadowFocusBounds& focus,
                                   bool virtualMode, XMMATRIX& outLightViewProjection, XMFLOAT4& outShadowMapParams);
    void BuildVirtualDirectionalShadowViewProjection(const RuntimeLightState& runtimeLight, UINT level,
                                                     XMMATRIX& outLightViewProjection, XMFLOAT4& outShadowMapParams);
    bool IsShadowBoundsEntity(EntityID entity);
    bool IsShadowCasterVisible(EntityID entity, const XMMATRIX& transposedViewProjection);

    XMFLOAT3 NormalizeFloat3(const XMFLOAT3& value, const XMFLOAT3& fallback)
    {
        XMVECTOR v = XMLoadFloat3(&value);
        if (XMVectorGetX(XMVector3LengthSq(v)) <= 0.000001f)
        {
            return fallback;
        }
        XMFLOAT3 result{};
        XMStoreFloat3(&result, XMVector3Normalize(v));
        return result;
    }

    XMFLOAT3 GetActiveCameraPosition()
    {
        const EntityID cameraEntity = Camera::GetCameraEntity();
        if (cameraEntity != g_kINVALID_ENTITY && Registry::IsAlive(cameraEntity) &&
            ComponentManager::HasComponent<TransformComponent>(cameraEntity))
        {
            return ComponentManager::GetComponentUnchecked<TransformComponent>(cameraEntity).Position;
        }
        return {0.0f, 0.0f, -5.0f};
    }

    void WriteAtmosphereConstants(LightConstants& constants)
    {
        const AtmosphereParameters& atmosphere = Atmosphere::GetParameters();
        const auto& cycle = DayNightCycle::GetSettings();
        constants.SkySunDirection = DayNightCycle::GetSunDirection();
        constants.SkySunDirection.w = 0; // 太陽光はまだ選択されていない。
        constants.SkyParameters = {static_cast<float>(atmosphere.Enabled && atmosphere.PhysicalSky),
                                   DayNightCycle::GetDaylight(), cycle.SkyIntensity, cycle.StarBrightness};
        constants.AtmosphereParams0 =
            XMFLOAT4(static_cast<float>(atmosphere.Enabled), max(0.0f, atmosphere.RayleighStrength),
                     max(0.0f, atmosphere.MieStrength), max(0.0f, atmosphere.Density));
        constants.AtmosphereParams1 =
            XMFLOAT4(max(0.0f, atmosphere.HeightFalloff), max(0.0f, atmosphere.Extinction),
                     clamp(atmosphere.MieG, -0.95f, 0.95f), max(0.0001f, atmosphere.DistanceScale));
        constants.AtmosphereColor0 = XMFLOAT4(atmosphere.RayleighColor.x, atmosphere.RayleighColor.y,
                                              atmosphere.RayleighColor.z, max(0.0f, atmosphere.LightShaftStrength));
        constants.AtmosphereColor1 = XMFLOAT4(atmosphere.MieColor.x, atmosphere.MieColor.y, atmosphere.MieColor.z,
                                              max(0.0f, atmosphere.AmbientStrength));

        const XMFLOAT3 cameraPosition = GetActiveCameraPosition();
        constants.AtmosphereCamera = XMFLOAT4(cameraPosition.x, cameraPosition.y, cameraPosition.z,
                                              max(0.0f, min(1.0f, atmosphere.LightShaftBlur)));

        const HeightFogShader::Constants heightFog =
            HeightFogShader::Build(atmosphere, AdvancedEffects::GetHeightFogCoverage());
        std::copy(std::begin(heightFog.Params), std::end(heightFog.Params), std::begin(constants.HeightFogParams));
    }

    // 時刻で変わるマテリアルグラフ（Dissolve など）が影の形を決めるか。位置が動かなくても影は毎フレーム変わる。
    bool HasTimeAnimatedShadowShape(EntityID entity)
    {
        if (!ComponentManager::HasComponent<MaterialComponent>(entity))
        {
            return false;
        }
        const auto& source = ComponentManager::GetComponentUnchecked<MaterialComponent>(entity);
        const size_t slotCount = max(size_t(1), source.MaterialSlots.size());
        for (size_t slot = 0; slot < slotCount; ++slot)
        {
            const auto& material = MaterialManager::Resolve(source, slot);
            if (material.RuntimeHandle == 0 || !MaterialSystem::UsesGraphShadowMask(material))
            {
                continue;
            }
            if (MaterialManager::GetRuntime(material.RuntimeHandle).GraphUsesTime)
            {
                return true;
            }
        }
        return false;
    }

    bool IsMovingShadowCaster(EntityID entity)
    {
        if (ComponentManager::HasComponent<AnimationModelComponent>(entity) || VertexDeformation::IsRequested(entity))
        {
            return true;
        }
        // 静的シャドウキャッシュ（Stationary）に入れると、最初に描いた形のまま止まってしまう
        if (HasTimeAnimatedShadowShape(entity))
        {
            return true;
        }
        const auto& transform = ComponentManager::GetComponentUnchecked<TransformComponent>(entity);
        return transform.HasPreviousWorld &&
               memcmp(&transform.WorldMatrix, &transform.PreviousWorldMatrix, sizeof(transform.WorldMatrix)) != 0;
    }

    void ConfigureShadowTargets(UINT requestedLayers)
    {
        const auto& memory = GpuMemoryBudget::Options;
        // VSM page addressing retains its logical 2048 grid. Conventional maps can use 1024.
        const UINT resolution = memory.Enabled && RendererSettings::GetShadowMapMethod() == ShadowMapMethod::ShadowMap
                                    ? memory.ShadowResolution
                                    : RendererState::g_kSHADOW_MAP_SIZE;
        UINT layers = memory.Enabled ? max(requestedLayers, 1u) : RendererState::g_kMAX_SHADOW_LIGHTS;
        auto* shadow = RenderTargets::GetShadowDepthResource();
        static UINT shrinkFrames = 0;
        if (shadow && layers < shadow->GetDesc().DepthOrArraySize && !GpuMemoryBudget::UnderPressure())
        {
            // Light visibility can fluctuate near the frustum edge. Shrink only after sustained spare capacity.
            if (++shrinkFrames < 240)
            {
                layers = shadow->GetDesc().DepthOrArraySize;
            }
        }
        else
        {
            shrinkFrames = 0;
        }
        if (RenderTargets::ConfigureShadowDepthBuffer(layers, resolution))
        {
            for (auto& level : g_VirtualShadowPageCache)
            {
                for (auto& row : level)
                {
                    for (auto& page : row)
                    {
                        page.Valid = false;
                        page.StaticValid = false;
                    }
                }
            }
        }
    }

    void RebuildLightCache(bool configureTargets = false)
    {
        const bool referenceDraw = IsShadowReferenceDrawEnabled();
        g_CachedDirectionalLight = {};
        g_CachedAnyLight = {};
        g_CachedShadowLight = {};
        g_ShadowLightCount = 0;
        g_ShadowRenderPassCount = 0;
        g_VirtualShadowLightEntity = g_kINVALID_ENTITY;
        g_VirtualShadowLevelCount = 0;
        memset(g_VirtualShadowResidencyRows, 0, sizeof(g_VirtualShadowResidencyRows));
        g_DirectionalShadowMode = 0.0f;
        g_CurrentShadowPassIndex = 0;

        const bool needsRasterShadowMaps = Raytracing::NeedsRasterShadowMaps();
        const bool requestedVirtual = RendererSettings::GetShadowMapMethod() == ShadowMapMethod::VirtualShadowMap;
        const UINT requestedBudget =
            min(static_cast<UINT>(RendererSettings::GetShadowLightBudget()), RendererState::g_kMAX_SHADOW_LIGHTS);
        // Only the first directional, first local and first K shadow casters survive the old full sort.
        // Keep exactly that sorted prefix (K <= 8), with the same distance/range and entity-ID tie break.
        using Rank = pair<float, EntityID>;
        std::array<Rank, RendererState::g_kMAX_SHADOW_LIGHTS> candidates;
        UINT candidateCount = 0;
        EntityID firstDirectional = g_kINVALID_ENTITY;
        Rank firstLocal{0.0f, g_kINVALID_ENTITY};
        const XMFLOAT3 cameraPosition = GetActiveCameraPosition();
        const EntityID shotCamera = Camera::GetCameraEntity();
        for (EntityID entity : World::GetView<LightComponent, TransformComponent>())
        {
            const auto& light = ComponentManager::GetComponentUnchecked<LightComponent>(entity);
            if (!light.IsActiveForCamera(shotCamera) || light.Type == LightType::Capsule ||
                light.RenderMode != LightRenderMode::Physical)
            {
                continue;
            }
            const bool directional = light.Type == LightType::Directional;
            Rank rank{-1.0f, entity};
            bool shadow = needsRasterShadowMaps && light.CastShadow;
            if (directional)
            {
                if (firstDirectional == g_kINVALID_ENTITY || entity < firstDirectional)
                {
                    firstDirectional = entity;
                }
            }
            else
            {
                const auto& position = ComponentManager::GetComponentUnchecked<TransformComponent>(entity).Position;
                const float dx = position.x - cameraPosition.x;
                const float dy = position.y - cameraPosition.y;
                const float dz = position.z - cameraPosition.z;
                float key = dx * dx + dy * dy + dz * dz;
                if (light.Range > 0.0f && key > light.Range * light.Range)
                {
                    key += 1.0e12f;
                }
                // A malformed NaN position has no sortable distance; rank it with infinitely distant lights.
                rank.first = key >= 0.0f ? key : std::numeric_limits<float>::infinity();
                if (firstLocal.second == g_kINVALID_ENTITY || rank < firstLocal)
                {
                    firstLocal = rank;
                }
                // Count every culled shadow caster, even after the shadow budget is full.
                if (shadow && RenderCulling::LightWeight(position, LightInfluenceRadius(light), false) <= 0.0f)
                {
                    ++RenderCulling::MutableStats().ShadowMapsSkipped;
                    shadow = false;
                }
            }
            if (!shadow || requestedBudget == 0 ||
                (candidateCount == requestedBudget && !(rank < candidates[candidateCount - 1])))
            {
                continue;
            }
            if (candidateCount < requestedBudget)
            {
                ++candidateCount;
            }
            UINT slot = candidateCount - 1;
            while (slot > 0 && rank < candidates[slot - 1])
            {
                candidates[slot] = candidates[slot - 1];
                --slot;
            }
            candidates[slot] = rank;
        }
        const auto readLight = [](EntityID entity) {
            return RuntimeLightState{ComponentManager::GetComponentUnchecked<LightComponent>(entity),
                                     ComponentManager::GetComponentUnchecked<TransformComponent>(entity).Position, true};
        };
        if (firstDirectional != g_kINVALID_ENTITY)
        {
            g_CachedDirectionalLight = readLight(firstDirectional);
        }
        g_CachedShadowLight = firstLocal.second != g_kINVALID_ENTITY ? readLight(firstLocal.second)
                                                                    : g_CachedDirectionalLight;
        g_CachedAnyLight = g_CachedDirectionalLight.HasLight ? g_CachedDirectionalLight : g_CachedShadowLight;
        const bool hasDirectionalCandidate = candidateCount != 0 && candidates[0].first < 0.0f;

        // Reconfigure before assigning projection indices or marking any VSM pages valid.
        if (configureTargets)
        {
            const UINT directionalLevels = requestedVirtual ? RendererSettings::GetVirtualClipmapLevels()
                                                            : RendererSettings::GetShadowCascadeCount();
            const UINT additionalLayers = hasDirectionalCandidate ? directionalLevels - 1u : 0u;
            ConfigureShadowTargets(min(requestedBudget, candidateCount + additionalLayers));
        }
        auto* shadowResource = RenderTargets::GetShadowDepthResource();
        const auto shadowDesc = shadowResource ? shadowResource->GetDesc() : D3D12_RESOURCE_DESC{};
        const UINT shadowLightBudget = min(requestedBudget, static_cast<UINT>(shadowDesc.DepthOrArraySize));
        // A failed upgrade can retain a 1024 conventional array. It cannot hold the 2048 VSM page grid.
        const bool virtualMode = requestedVirtual && shadowDesc.Width == RendererState::g_kSHADOW_MAP_SIZE &&
                                 shadowDesc.Height == RendererState::g_kSHADOW_MAP_SIZE;
        for (UINT i = 0; i < RendererState::g_kMAX_SHADOW_LIGHTS; ++i)
        {
            g_ShadowLightEntities[i] = g_kINVALID_ENTITY;
            g_ShadowLightViewProjections[i] = XMMatrixIdentity();
            g_ShadowMapParams[i] =
                XMFLOAT4(1.0f / static_cast<float>(RendererState::GetShadowMapSize()), 0.000008f, 0.00001f, 0.0f);
        }
        for (UINT i = 0; i < RendererState::g_kMAX_VIRTUAL_SHADOW_LEVELS; ++i)
        {
            g_VirtualShadowViewProjections[i] = XMMatrixIdentity();
            g_VirtualShadowParams[i] = XMFLOAT4(-1.0f, 1.0f / RendererState::GetShadowMapSize(), 0.0f, 0.0f);
            g_VirtualShadowPageOrigins[i] =
                XMFLOAT4(0.0f, 0.0f, static_cast<float>(RendererState::g_kVIRTUAL_SHADOW_PAGES_PER_DIMENSION), 0.0f);
        }

        std::optional<ShadowFocusBounds> shadowFocus;
        for (UINT i = 0; i < candidateCount && g_ShadowLightCount < shadowLightBudget; ++i)
        {
            const EntityID entity = candidates[i].second;
            const auto& light = ComponentManager::GetComponentUnchecked<LightComponent>(entity);
            const auto& transform = ComponentManager::GetComponentUnchecked<TransformComponent>(entity);
            const RuntimeLightState shadowLight{light, transform.Position, true};
            const bool useMultiLevelDirectional =
                light.Type == LightType::Directional && g_VirtualShadowLightEntity == g_kINVALID_ENTITY;
            if (useMultiLevelDirectional)
            {
                g_VirtualShadowLightEntity = entity;
                g_DirectionalShadowMode = virtualMode ? 1.0f : 2.0f;
                const UINT requestedLevels = virtualMode ? RendererSettings::GetVirtualClipmapLevels()
                                                         : RendererSettings::GetShadowCascadeCount();
                g_VirtualShadowLevelCount = min(requestedLevels, shadowLightBudget - g_ShadowLightCount);
                for (UINT level = 0; level < g_VirtualShadowLevelCount; ++level)
                {
                    const UINT viewIndex = g_ShadowLightCount++;
                    g_ShadowLightEntities[viewIndex] = entity;
                    const UINT shadowLevel = virtualMode ? level : level + 4u;
                    BuildVirtualDirectionalShadowViewProjection(shadowLight, shadowLevel,
                                                                g_ShadowLightViewProjections[viewIndex],
                                                                g_ShadowMapParams[viewIndex]);
                    g_VirtualShadowViewProjections[level] = g_ShadowLightViewProjections[viewIndex];
                    g_VirtualShadowParams[level] =
                        XMFLOAT4(static_cast<float>(viewIndex), g_ShadowMapParams[viewIndex].x,
                                 g_ShadowMapParams[viewIndex].y, g_ShadowMapParams[viewIndex].z);
                }
            }
            else
            {
                g_ShadowLightEntities[g_ShadowLightCount] = entity;
                // Scene-only bounds, shared by lights in this rebuild, not across scene/camera changes.
                if (!shadowFocus)
                {
                    auto& focus = shadowFocus.emplace();
                    BuildShadowFocusBounds(focus.Center, focus.Radius);
                }
                BuildShadowViewProjection(shadowLight, *shadowFocus, virtualMode,
                                          g_ShadowLightViewProjections[g_ShadowLightCount],
                                          g_ShadowMapParams[g_ShadowLightCount]);
                ++g_ShadowLightCount;
            }
        }

        uint64_t virtualSceneKey = 1469598103934665603ull;
        auto hashVirtualBytes = [&](const void* data, size_t size) {
            const auto* bytes = static_cast<const uint8_t*>(data);
            for (size_t byteIndex = 0; byteIndex < size; ++byteIndex)
            {
                virtualSceneKey ^= bytes[byteIndex];
                virtualSceneKey *= 1099511628211ull;
            }
        };
        // 以下の投影キーと遮蔽物のフィンガープリントは、影の深度を表す。
        // アップスケール、後処理、キャッシュ切り替えなど無関係の変更によって、
        // すべての影ページから静止ジオメトリを追い出してはならない。
        const bool rasterPageCache = g_DirectionalShadowMode == 1.0f && !Raytracing::UsesRaytracedShadows();
        if (rasterPageCache && g_CachedDirectionalLight.HasLight)
        {
            const XMFLOAT3 shadowDirection = ShadowCastDirection(g_CachedDirectionalLight.Component);
            hashVirtualBytes(&shadowDirection, sizeof(shadowDirection));
        }

        // 補助ページは常駐させない。ラスタ VSM から抜ける時だけ以前のマッピングを破棄する。
        static bool wasRasterPageCache = false;
        if (wasRasterPageCache && !rasterPageCache)
        {
            memset(g_VirtualShadowPageCache, 0, sizeof(g_VirtualShadowPageCache));
        }
        wasRasterPageCache = rasterPageCache;
        g_VirtualShadowCacheHit = g_DirectionalShadowMode == 1.0f;

        // キャスターのキーはラスタ VSM のページ比較でのみ使用する。
        struct CasterKey
        {
            XMFLOAT3 Center;
            float Radius;
            uint64_t Key;
            bool Moving;
        };

        static vector<CasterKey> casterKeys;
        casterKeys.clear();
        const bool skipCasterKeys = !rasterPageCache || !RendererSettings::GetCacheVirtualShadowPages();
        if (!skipCasterKeys)
        {
            for (EntityID entity : World::GetView<TransformComponent>())
            {
                const auto& bounds = GetShadowBounds(entity);
                if (!bounds.Caster)
                {
                    continue;
                }
                // Take a value snapshot: further entity lookups can grow the indexed bounds vector.
                CasterKey caster{bounds.Center, bounds.Radius, 0, false};
                const auto& transform = ComponentManager::GetComponentUnchecked<TransformComponent>(entity);
                uint64_t entityKey = 1469598103934665603ull;
                auto hashEntityValue = [&](const void* data, size_t size) {
                    const auto* bytes = static_cast<const uint8_t*>(data);
                    for (size_t i = 0; i < size; ++i)
                    {
                        entityKey ^= bytes[i];
                        entityKey *= 1099511628211ull;
                    }
                };
                hashEntityValue(&entity, sizeof(entity));
                hashEntityValue(&transform.WorldMatrix, sizeof(transform.WorldMatrix));
                const bool movingCaster = IsMovingShadowCaster(entity);
                hashEntityValue(&movingCaster, sizeof(movingCaster));
                if (ComponentManager::HasComponent<MeshComponent>(entity))
                {
                    const auto& mesh = ComponentManager::GetComponentUnchecked<MeshComponent>(entity);
                    hashEntityValue(&mesh.GeometryHash, sizeof(mesh.GeometryHash));
                }
                if (ComponentManager::HasComponent<StaticModelComponent>(entity))
                {
                    const auto model = ComponentManager::GetComponentUnchecked<StaticModelComponent>(entity).ModelId;
                    hashEntityValue(&model, sizeof(model));
                }
                if (ComponentManager::HasComponent<MaterialComponent>(entity))
                {
                    const auto& source = ComponentManager::GetComponentUnchecked<MaterialComponent>(entity);
                    const size_t count = max(size_t(1), source.MaterialSlots.size());
                    for (size_t slot = 0; slot < count; ++slot)
                    {
                        const auto& material = MaterialManager::Resolve(source, slot);
                        hashEntityValue(&material.Alpha, sizeof(material.Alpha));
                        hashEntityValue(&material.BaseColor.w, sizeof(material.BaseColor.w));
                        hashEntityValue(&material.ShadowMode, sizeof(material.ShadowMode));
                        hashEntityValue(&material.ShadowCutoff, sizeof(material.ShadowCutoff));
                        hashEntityValue(&material.IOR, sizeof(material.IOR));
                        hashEntityValue(&material.Transmission, sizeof(material.Transmission));
                        hashEntityValue(&material.Thickness, sizeof(material.Thickness));
                        hashEntityValue(&material.AbsorptionCoefficient, sizeof(material.AbsorptionCoefficient));
                        hashEntityValue(&material.BaseColor, sizeof(material.BaseColor));
                        hashEntityValue(&material.IsTransparent, sizeof(material.IsTransparent));
                        hashEntityValue(&material.AssetCull, sizeof(material.AssetCull));
                        hashEntityValue(&material.TextureID, sizeof(material.TextureID));
                        if (material.RuntimeHandle != 0)
                        {
                            const auto revision = MaterialManager::GetRuntime(material.RuntimeHandle).Revision;
                            hashEntityValue(&revision, sizeof(revision));
                        }
                    }
                }
                if (ComponentManager::HasComponent<AnimationModelComponent>(entity))
                {
                    const auto& animation = ComponentManager::GetComponentUnchecked<AnimationModelComponent>(entity);
                    hashEntityValue(&animation.CurrentTime, sizeof(animation.CurrentTime));
                    hashEntityValue(&animation.BlendRate, sizeof(animation.BlendRate));
                }
                caster.Key = entityKey;
                caster.Moving = movingCaster;
                casterKeys.push_back(caster);
            }
            // ジオメトリグラフの大量インスタンス。1 組を 1 つの影の持ち主として扱う（中身が変わったときだけ描き直す）
            for (const auto& set : ProceduralInstances::Sets())
            {
                XMFLOAT3 center{};
                float radius = 0.0f;
                if (!Registry::IsAlive(set->Carrier) || !ComponentManager::HasComponent<MaterialComponent>(set->Carrier) ||
                    !MaterialSystem::CastsShadow(MaterialManager::Resolve(
                        ComponentManager::GetComponentUnchecked<MaterialComponent>(set->Carrier))) ||
                    EditorVisibility::IsHidden(
                        ComponentManager::GetComponentUnchecked<TransformComponent>(set->Carrier).Parent) ||
                    !set->GetWorldSphere(center, radius))
                {
                    continue;
                }
                const bool moving = IsMovingShadowCaster(set->Carrier);
                casterKeys.push_back({center, radius, set->ShadowKey(moving), moving});
            }
        }

        for (UINT layer = 0;
             layer < g_ShadowLightCount && g_ShadowRenderPassCount < RendererState::g_kMAX_SHADOW_PASSES; ++layer)
        {
            const bool virtualLayer =
                g_DirectionalShadowMode == 1.0f && g_ShadowLightEntities[layer] == g_VirtualShadowLightEntity;
            if (!virtualLayer)
            {
                ShadowRenderPass& pass = g_ShadowRenderPasses[g_ShadowRenderPassCount++];
                pass.ViewProjection = g_ShadowLightViewProjections[layer];
                pass.Params = g_ShadowMapParams[layer];
                pass.Layer = layer;
                pass.X = 0;
                pass.Y = 0;
                pass.Width = pass.Height = RendererState::GetShadowMapSize();
                pass.VirtualLevel = 0;
                pass.ClearLayer = true;
                pass.VirtualPage = false;
                pass.NeedsRender = true;
                continue;
            }

            UINT virtualLevel = 0;
            for (UINT level = 0; level < g_VirtualShadowLevelCount; ++level)
            {
                if (static_cast<UINT>(max(g_VirtualShadowParams[level].x, 0.0f)) == layer)
                {
                    virtualLevel = level;
                    break;
                }
            }

            const UINT pageGrid = RendererState::g_kVIRTUAL_SHADOW_PAGES_PER_DIMENSION;
            const UINT residentGrid = min(RendererState::g_kVIRTUAL_SHADOW_RESIDENT_PAGES_PER_DIMENSION, pageGrid);
            const UINT firstPage = (pageGrid - residentGrid) / 2;
            const int pageOriginX = static_cast<int>(roundf(g_VirtualShadowPageOrigins[virtualLevel].x));
            const int pageOriginY = static_cast<int>(roundf(g_VirtualShadowPageOrigins[virtualLevel].y));
            const XMMATRIX fullViewProjection = XMMatrixTranspose(g_ShadowLightViewProjections[layer]);
            auto positiveModulo = [](int value, int modulus) {
                const int result = value % modulus;
                if (result < 0)
                {
                    return result + modulus;
                }
                return result;
            };

            for (UINT localPageY = 0; localPageY < residentGrid; ++localPageY)
            {
                for (UINT localPageX = 0; localPageX < residentGrid; ++localPageX)
                {
                    if (g_ShadowRenderPassCount >= RendererState::g_kMAX_SHADOW_PASSES)
                    {
                        break;
                    }
                    const UINT pageX = firstPage + localPageX;
                    const UINT pageY = firstPage + localPageY;
                    g_VirtualShadowResidencyRows[virtualLevel][pageY] |= (1u << pageX);

                    const int globalPageX = pageOriginX + static_cast<int>(pageX);
                    const int globalPageY = pageOriginY + static_cast<int>(pageY);
                    const UINT physicalPageX =
                        static_cast<UINT>(positiveModulo(globalPageX, static_cast<int>(pageGrid)));
                    const UINT physicalPageY =
                        static_cast<UINT>(positiveModulo(globalPageY, static_cast<int>(pageGrid)));

                    const float centerX =
                        -1.0f + (2.0f * static_cast<float>(pageX) + 1.0f) / static_cast<float>(pageGrid);
                    const float centerY =
                        1.0f - (2.0f * static_cast<float>(pageY) + 1.0f) / static_cast<float>(pageGrid);
                    const XMMATRIX crop =
                        XMMatrixTranslation(-centerX, -centerY, 0.0f) *
                        XMMatrixScaling(static_cast<float>(pageGrid), static_cast<float>(pageGrid), 1.0f);
                    const XMMATRIX pageViewProjection = XMMatrixTranspose(fullViewProjection * crop);

                    ShadowRenderPass& pass = g_ShadowRenderPasses[g_ShadowRenderPassCount++];
                    pass.ViewProjection = pageViewProjection;
                    pass.Params = g_ShadowMapParams[layer];
                    pass.Layer = layer;
                    pass.X = physicalPageX * RendererState::g_kVIRTUAL_SHADOW_PAGE_SIZE;
                    pass.Y = physicalPageY * RendererState::g_kVIRTUAL_SHADOW_PAGE_SIZE;
                    pass.Width = pass.Height = RendererState::g_kVIRTUAL_SHADOW_PAGE_SIZE;
                    pass.LogicalPageX = globalPageX;
                    pass.LogicalPageY = globalPageY;
                    pass.VirtualLevel = virtualLevel;
                    pass.ClearLayer = false;
                    pass.VirtualPage = true;
                    if (!rasterPageCache)
                    {
                        // DXR の補助パスは必ず描画する。未使用のキーを生成・保存しない。
                        pass.NeedsRender = true;
                        pass.StaticNeedsRender = true;
                        g_VirtualShadowCacheHit = false;
                        continue;
                    }

                    uint64_t pageProjectionKey = 1469598103934665603ull;
                    const auto* projectionBytes = reinterpret_cast<const uint8_t*>(&pageViewProjection);
                    for (size_t byteIndex = 0; byteIndex < sizeof(pageViewProjection); ++byteIndex)
                    {
                        pageProjectionKey ^= projectionBytes[byteIndex];
                        pageProjectionKey *= 1099511628211ull;
                    }

                    uint64_t pageContentKey = virtualSceneKey;
                    uint64_t staticContentKey = virtualSceneKey;
                    auto hashPageValue = [&](const void* data, size_t size) {
                        const auto* bytes = static_cast<const uint8_t*>(data);
                        for (size_t byteIndex = 0; byteIndex < size; ++byteIndex)
                        {
                            pageContentKey ^= bytes[byteIndex];
                            pageContentKey *= 1099511628211ull;
                        }
                    };
                    hashPageValue(&virtualLevel, sizeof(virtualLevel));
                    hashPageValue(&globalPageX, sizeof(globalPageX));
                    hashPageValue(&globalPageY, sizeof(globalPageY));

                    hashPageValue(&pageViewProjection, sizeof(pageViewProjection));

                    // 負荷削減：キャスターのキーはフレームに 1 回だけ作り（下の CasterKeys）、ページごとには
                    // 「このページに入るか」の判定と 8 バイトの合成だけを行う。
                    // 以前はページ（最大 64）×
                    // 全エンティティでワールド行列とマテリアルを毎回バイト単位でハッシュしており、
                    // 数千オブジェクトのシーンで 1 フレーム数十 ms かかっていた
                    if (!casterKeys.empty())
                    {
                        // No per-caster matrix comparisons or sparse entity lookups in the page loop.
                        const ShadowPages::CasterFrustum frustum(pageViewProjection);
                        for (const CasterKey& caster : casterKeys)
                        {
                            if (!frustum.Intersects(caster.Center, caster.Radius))
                            {
                                continue;
                            }
                            hashPageValue(&caster.Key, sizeof(caster.Key));
                            if (!caster.Moving)
                            {
                                const auto* bytes = reinterpret_cast<const uint8_t*>(&caster.Key);
                                for (size_t i = 0; i < sizeof(caster.Key); ++i)
                                {
                                    staticContentKey ^= bytes[i];
                                    staticContentKey *= 1099511628211ull;
                                }
                            }
                        }
                    }

                    auto& cacheEntry = g_VirtualShadowPageCache[virtualLevel][physicalPageY][physicalPageX];
                    const bool cacheEnabled = RendererSettings::GetCacheVirtualShadowPages();
                    const bool mappingMatches = cacheEntry.Valid && cacheEntry.GlobalPageX == globalPageX &&
                                                cacheEntry.GlobalPageY == globalPageY &&
                                                cacheEntry.ProjectionKey == pageProjectionKey;
                    const bool contentMatches = mappingMatches && cacheEntry.ContentKey == pageContentKey;
                    const UINT updatePeriod = 1u << virtualLevel;
                    const UINT updatePhase = (physicalPageX + physicalPageY * pageGrid) % updatePeriod;
                    // クリップマップの更新対象ページをまとめて更新し、隣接ページを1回の描画で処理する。
                    // 遠方レベルの更新時期をずらし、フレーム負荷の集中を避ける。
                    const bool contentUpdateDue = referenceDraw ? ((g_FrameSerial + updatePhase) % updatePeriod) == 0u
                                                                : ShadowPages::UpdateDue(g_FrameSerial, virtualLevel);
                    const bool needsRender = !cacheEnabled || !mappingMatches || (!contentMatches && contentUpdateDue);

                    pass.NeedsRender = needsRender;
                    pass.StaticNeedsRender =
                        ShadowPages::NeedsStaticRefresh(cacheEnabled, mappingMatches && cacheEntry.StaticValid,
                                                        cacheEntry.StaticContentKey == staticContentKey);

                    if (needsRender)
                    {
                        g_VirtualShadowCacheHit = false;
                        cacheEntry.GlobalPageX = globalPageX;
                        cacheEntry.GlobalPageY = globalPageY;
                        cacheEntry.ProjectionKey = pageProjectionKey;
                        cacheEntry.ContentKey = pageContentKey;
                        cacheEntry.StaticContentKey = staticContentKey;
                        cacheEntry.StaticValid = g_StaticShadowCacheAvailable;
                        cacheEntry.Valid = true;
                    }
                }
            }
        }
        // 隣接する更新対象ページを、アトラス上の1つの矩形として描画する。キャッシュキーは
        // ページごとに独立させ、更新不要のページやリングの継ぎ目は上書きしない。
        if (!referenceDraw && g_DirectionalShadowMode == 1.0f && !g_VirtualShadowCacheHit)
        {
            // Passes were emitted in ascending layer order above. Gather each layer once and
            // recycle its tile storage; ordinary shadows and fully cached frames need no merge.
            vector<ShadowPages::Tile> tiles;
            const UINT pageSize = RendererState::g_kVIRTUAL_SHADOW_PAGE_SIZE;
            for (UINT i = 0; i < g_ShadowRenderPassCount;)
            {
                const UINT layer = g_ShadowRenderPasses[i].Layer;
                tiles.clear();
                do
                {
                    const auto& pass = g_ShadowRenderPasses[i];
                    if (pass.VirtualPage && pass.NeedsRender)
                    {
                        tiles.push_back({pass.X / pageSize, pass.Y / pageSize, pass.LogicalPageX, pass.LogicalPageY, i});
                    }
                    ++i;
                } while (i < g_ShadowRenderPassCount && g_ShadowRenderPasses[i].Layer == layer);
                if (tiles.empty())
                {
                    continue;
                }
                const auto regions = ShadowPages::Merge(tiles);
                for (const auto& region : regions)
                {
                    auto& first = g_ShadowRenderPasses[region.First.Pass];
                    const XMMATRIX expand = XMMatrixTranslation(-float(region.Width - 1), float(region.Height - 1), 0) *
                                            XMMatrixScaling(1.0f / region.Width, 1.0f / region.Height, 1);
                    first.ViewProjection = XMMatrixTranspose(XMMatrixTranspose(first.ViewProjection) * expand);
                    first.Width = region.Width * pageSize;
                    first.Height = region.Height * pageSize;
                    for (const auto& tile : tiles)
                    {
                        if (tile.Pass != region.First.Pass && tile.X >= region.First.X && tile.Y >= region.First.Y &&
                            tile.X < region.First.X + region.Width && tile.Y < region.First.Y + region.Height)
                        {
                            first.StaticNeedsRender |= g_ShadowRenderPasses[tile.Pass].StaticNeedsRender;
                            g_ShadowRenderPasses[tile.Pass].NeedsRender = false;
                        }
                    }
                }
            }
        }
        g_LightCacheValid = true;
    }

    int FindShadowLightIndex(EntityID entity)
    {
        for (UINT i = 0; i < g_ShadowLightCount; ++i)
        {
            if (g_ShadowLightEntities[i] == entity)
            {
                return static_cast<int>(i);
            }
        }
        return -1;
    }

    const RuntimeLightState& GetCachedLightState(bool preferDirectional)
    {
        if (!g_LightCacheValid)
        {
            RebuildLightCache();
        }
        if (preferDirectional)
        {
            return g_CachedDirectionalLight;
        }
        return g_CachedAnyLight;
    }

    static bool IsSkyEntity(EntityID entity)
    {
        return ComponentManager::HasComponent<NameComponent>(entity) &&
               ComponentManager::GetComponentUnchecked<NameComponent>(entity).Name == "Sky";
    }

    bool ComputeShadowBoundsEntity(EntityID entity)
    {
        if (!Registry::IsAlive(entity) || !ComponentManager::HasComponent<TransformComponent>(entity) ||
            ComponentManager::HasComponent<LightComponent>(entity) || IsSkyEntity(entity))
        {
            return false;
        }

        // 環境背景は、編集可能なエンティティ名にかかわらず光を遮らない。
        if (ComponentManager::HasComponent<MeshComponent>(entity) &&
            ComponentManager::GetComponentUnchecked<MeshComponent>(entity).IsEnvironment)
        {
            return false;
        }

        bool renderable = ComponentManager::HasComponent<MeshComponent>(entity) ||
                          ComponentManager::HasComponent<StaticModelComponent>(entity) ||
                          ComponentManager::HasComponent<AnimationModelComponent>(entity);

        if (ComponentManager::HasComponent<SpriteComponent>(entity))
        {
            const auto& sprite = ComponentManager::GetComponentUnchecked<SpriteComponent>(entity);
            renderable |= sprite.Is3D;
        }

        if (!renderable)
        {
            return false;
        }

        if (ComponentManager::HasComponent<MaterialComponent>(entity))
        {
            const auto& source = ComponentManager::GetComponentUnchecked<MaterialComponent>(entity);
            bool castsShadow = MaterialSystem::CastsShadow(MaterialManager::Resolve(source));
            for (size_t slot = 0; slot < source.MaterialSlots.size(); ++slot)
            {
                castsShadow |= MaterialSystem::CastsShadow(MaterialManager::Resolve(source, slot));
            }
            if (!castsShadow)
            {
                return false;
            }
        }

        return true;
    }

    void IncludeBoundsPoint(XMVECTOR point, XMVECTOR& boundsMin, XMVECTOR& boundsMax, bool& hasBounds)
    {
        if (!hasBounds)
        {
            boundsMin = point;
            boundsMax = point;
            hasBounds = true;
            return;
        }

        boundsMin = XMVectorMin(boundsMin, point);
        boundsMax = XMVectorMax(boundsMax, point);
    }

    void IncludeBoundsSphere(XMVECTOR center, float radius, XMVECTOR& boundsMin, XMVECTOR& boundsMax, bool& hasBounds)
    {
        const XMVECTOR extent = XMVectorReplicate(max(radius, 0.01f));
        IncludeBoundsPoint(XMVectorSubtract(center, extent), boundsMin, boundsMax, hasBounds);
        IncludeBoundsPoint(XMVectorAdd(center, extent), boundsMin, boundsMax, hasBounds);
    }

    vector<ShadowBoundsCache> g_ShadowBoundsCache;

    void ComputeCasterSphere(EntityID entity, XMFLOAT3& center, float& radius);

    const ShadowBoundsCache& GetShadowBounds(EntityID entity)
    {
        if (entity >= g_ShadowBoundsCache.size())
        {
            g_ShadowBoundsCache.resize(static_cast<size_t>(entity) + 1);
        }
        ShadowBoundsCache& entry = g_ShadowBoundsCache[entity];
        if (entry.Serial != g_FrameSerial)
        {
            entry.Serial = g_FrameSerial;
            entry.Caster = ComputeShadowBoundsEntity(entity);
            if (entry.Caster)
            {
                ComputeCasterSphere(entity, entry.Center, entry.Radius);
            }
        }
        return entry;
    }

    bool IsShadowBoundsEntity(EntityID entity)
    {
        return GetShadowBounds(entity).Caster;
    }

    void ComputeCasterSphere(EntityID entity, XMFLOAT3& outCenter, float& outRadius)
    {
        const auto& transform = ComponentManager::GetComponentUnchecked<TransformComponent>(entity);
        XMFLOAT3 center = transform.Position;
        float radius =
            max(max(fabsf(transform.Scale.x), fabsf(transform.Scale.y)), max(fabsf(transform.Scale.z), 1.0f)) * 1.5f;
        if (ComponentManager::HasComponent<AABBComponent>(entity))
        {
            const auto& bounds = ComponentManager::GetComponentUnchecked<AABBComponent>(entity);
            center.x += bounds.Center.x * transform.Scale.x;
            center.y += bounds.Center.y * transform.Scale.y;
            center.z += bounds.Center.z * transform.Scale.z;
            const XMFLOAT3 extents = {fabsf(bounds.Extents.x * transform.Scale.x),
                                      fabsf(bounds.Extents.y * transform.Scale.y),
                                      fabsf(bounds.Extents.z * transform.Scale.z)};
            radius = max(sqrtf(extents.x * extents.x + extents.y * extents.y + extents.z * extents.z), 0.05f);
        }

        XMFLOAT3 localCenter, localExtents;
        if (VertexDeformation::TryGetLocalBounds(entity, localCenter, localExtents))
        {
            XMStoreFloat3(&center,
                          XMVector3TransformCoord(XMLoadFloat3(&localCenter), XMLoadFloat4x4(&transform.WorldMatrix)));
            const XMVECTOR scaledExtents =
                XMVectorMultiply(XMLoadFloat3(&localExtents), XMLoadFloat3(&transform.Scale));
            radius = max(XMVectorGetX(XMVector3Length(scaledExtents)), 0.05f);
        }
        outCenter = center;
        outRadius = radius;
    }

    bool IsShadowCasterVisible(EntityID entity, const XMMATRIX& transposedViewProjection)
    {
        const ShadowBoundsCache& bounds = GetShadowBounds(entity);
        if (!bounds.Caster)
        {
            return false;
        }
        // Single-entity callers can query the same pass repeatedly.
        static XMMATRIX cachedMatrix = XMMatrixIdentity();
        static ShadowPages::CasterFrustum cachedFrustum(cachedMatrix);
        if (memcmp(&cachedMatrix, &transposedViewProjection, sizeof(XMMATRIX)) != 0)
        {
            cachedMatrix = transposedViewProjection;
            cachedFrustum = ShadowPages::CasterFrustum(cachedMatrix);
        }
        return cachedFrustum.Intersects(bounds.Center, bounds.Radius);
    }

    void BuildShadowFocusBounds(XMVECTOR& outCenter, float& outRadius)
    {
        bool hasBounds = false;
        XMVECTOR boundsMin = XMVectorReplicate(numeric_limits<float>::max());
        XMVECTOR boundsMax = XMVectorReplicate(-numeric_limits<float>::max());

        for (EntityID entity : World::GetView<TransformComponent>())
        {
            if (!IsShadowBoundsEntity(entity))
            {
                continue;
            }

            const auto& transform = ComponentManager::GetComponentUnchecked<TransformComponent>(entity);
            const XMVECTOR position = XMLoadFloat3(&transform.Position);
            const XMFLOAT3 absScale = {fabsf(transform.Scale.x), fabsf(transform.Scale.y), fabsf(transform.Scale.z)};

            XMFLOAT3 deformedCenter, deformedExtents;
            if (VertexDeformation::TryGetLocalBounds(entity, deformedCenter, deformedExtents))
            {
                const XMVECTOR center =
                    XMVector3TransformCoord(XMLoadFloat3(&deformedCenter), XMLoadFloat4x4(&transform.WorldMatrix));
                const XMVECTOR scaledExtents =
                    XMVectorMultiply(XMLoadFloat3(&deformedExtents), XMLoadFloat3(&absScale));
                IncludeBoundsSphere(center, XMVectorGetX(XMVector3Length(scaledExtents)), boundsMin, boundsMax,
                                    hasBounds);
            }
            else if (ComponentManager::HasComponent<AABBComponent>(entity))
            {
                const auto& aabb = ComponentManager::GetComponentUnchecked<AABBComponent>(entity);
                XMFLOAT3 scaledCenter = {aabb.Center.x * transform.Scale.x, aabb.Center.y * transform.Scale.y,
                                         aabb.Center.z * transform.Scale.z};
                XMFLOAT3 scaledExtents = {max(fabsf(aabb.Extents.x * absScale.x), 0.05f),
                                          max(fabsf(aabb.Extents.y * absScale.y), 0.05f),
                                          max(fabsf(aabb.Extents.z * absScale.z), 0.05f)};

                const XMVECTOR center = XMVectorAdd(position, XMLoadFloat3(&scaledCenter));
                const XMVECTOR extents = XMLoadFloat3(&scaledExtents);
                IncludeBoundsPoint(XMVectorSubtract(center, extents), boundsMin, boundsMax, hasBounds);
                IncludeBoundsPoint(XMVectorAdd(center, extents), boundsMin, boundsMax, hasBounds);
            }
            else
            {
                const float radius = max(max(absScale.x, absScale.y), max(absScale.z, 1.0f)) * 1.5f;
                IncludeBoundsSphere(position, radius, boundsMin, boundsMax, hasBounds);
            }
        }

        for (const auto& set : ProceduralInstances::Sets())
        {
            XMFLOAT3 center{};
            float radius = 0.0f;
            if (set->GetWorldSphere(center, radius))
            {
                IncludeBoundsSphere(XMLoadFloat3(&center), radius, boundsMin, boundsMax, hasBounds);
            }
        }

        if (!hasBounds)
        {
            outCenter = XMVectorSet(0.0f, 1.0f, 0.0f, 1.0f);
            outRadius = 12.0f;
            return;
        }

        outCenter = XMVectorScale(XMVectorAdd(boundsMin, boundsMax), 0.5f);
        outCenter = XMVectorSetW(outCenter, 1.0f);
        outRadius = XMVectorGetX(XMVector3Length(XMVectorSubtract(boundsMax, boundsMin))) * 0.5f;
        outRadius = clamp(outRadius, 6.0f, 80.0f);
    }

    void BuildShadowViewProjection(const RuntimeLightState& runtimeLight, const ShadowFocusBounds& focus,
                                   bool virtualMode, XMMATRIX& outLightViewProjection, XMFLOAT4& outShadowMapParams)
    {
        XMFLOAT3 lightDirection;
        if (runtimeLight.HasLight)
        {
            lightDirection = ShadowCastDirection(runtimeLight.Component);
        }
        else
        {
            lightDirection = XMFLOAT3(0.25f, 1.0f, -0.25f);
        }
        XMVECTOR dir = XMVectorSet(lightDirection.x, lightDirection.y, lightDirection.z, 0.0f);
        if (XMVectorGetX(XMVector3LengthSq(dir)) < 0.000001f)
        {
            dir = XMVectorSet(0.0f, -1.0f, 0.0f, 0.0f);
        }
        dir = XMVector3Normalize(dir);

        XMVECTOR target = focus.Center;
        const float focusRadius = focus.Radius;

        LightType lightType;
        if (runtimeLight.HasLight)
        {
            lightType = runtimeLight.Component.Type;
        }
        else
        {
            lightType = LightType::Directional;
        }
        const bool cylinderVolume =
            runtimeLight.HasLight && lightType == LightType::Volume && runtimeLight.Component.VolumeShape == 1;
        XMVECTOR lightPos = XMVectorAdd(target, XMVectorScale(dir, max(45.0f, focusRadius * 2.5f)));
        float nearClip = 0.1f;
        float farClip = max(120.0f, focusRadius * 6.0f + 40.0f);
        float orthoSize = max(20.0f, focusRadius * 2.2f);
        float fovY = XM_PIDIV2;
        bool useOrthographic = true;

        if (runtimeLight.HasLight && lightType != LightType::Directional)
        {
            lightPos = XMLoadFloat3(&runtimeLight.Position);
            if (lightType == LightType::Point)
            {
                useOrthographic = false;
                XMVECTOR toTarget = XMVectorSubtract(target, lightPos);
                const float distanceToTarget = XMVectorGetX(XMVector3Length(toTarget));
                if (distanceToTarget > 0.000001f)
                {
                    dir = XMVectorScale(toTarget, 1.0f / distanceToTarget);
                }
                else
                {
                    dir = XMVectorSet(0.0f, -1.0f, 0.0f, 0.0f);
                    target = XMVectorAdd(lightPos, dir);
                }

                nearClip = 0.03f;
                farClip = max(runtimeLight.Component.Range, distanceToTarget + focusRadius + 4.0f);
                const float requiredFov = 2.0f * atan2f(focusRadius, max(distanceToTarget, 0.1f));
                fovY = clamp(requiredFov, XM_PIDIV2, XMConvertToRadians(155.0f));
            }
            else
            {
                XMVECTOR spotDir = XMVectorSet(runtimeLight.Component.Direction.x, runtimeLight.Component.Direction.y,
                                               runtimeLight.Component.Direction.z, 0.0f);
                if (XMVectorGetX(XMVector3LengthSq(spotDir)) > 0.000001f)
                {
                    dir = XMVector3Normalize(spotDir);
                }
                target = XMVectorAdd(lightPos, XMVectorScale(dir, max(runtimeLight.Component.Range, 1.0f)));

                nearClip = 0.05f;
                farClip = max(runtimeLight.Component.Range, 1.0f);
                float outerAngle = runtimeLight.Component.OuterAngle * XM_PI / 180.0f;
                if (cylinderVolume)
                {
                    const float cylinderRadius = max(0.15f, tanf(outerAngle) * farClip * 0.35f);
                    orthoSize = max(cylinderRadius * 2.0f, 0.3f);
                    useOrthographic = true;
                }
                else
                {
                    fovY = outerAngle * 2.0f;
                    if (fovY < XMConvertToRadians(1.0f))
                    {
                        fovY = XMConvertToRadians(1.0f);
                    }
                    if (fovY > XMConvertToRadians(175.0f))
                    {
                        fovY = XMConvertToRadians(175.0f);
                    }
                    useOrthographic = false;
                }
            }
        }

        XMVECTOR up = XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f);
        if (fabsf(XMVectorGetX(XMVector3Dot(dir, up))) > 0.96f)
        {
            up = XMVectorSet(0.0f, 0.0f, 1.0f, 0.0f);
        }

        const XMMATRIX lightView = XMMatrixLookAtLH(lightPos, target, up);
        XMMATRIX lightProjection;
        if (useOrthographic)
        {
            lightProjection = XMMatrixOrthographicLH(orthoSize, orthoSize, nearClip, farClip);
        }
        else
        {
            lightProjection = XMMatrixPerspectiveFovLH(fovY, 1.0f, nearClip, farClip);
        }

        UINT shadowSize;
        if ((lightType == LightType::Directional))
        {
            shadowSize = RendererState::GetShadowMapSize();
        }
        else
        {
            shadowSize = RendererState::GetShadowMapSize();
        }
        outLightViewProjection = XMMatrixTranspose(lightView * lightProjection);
        const float depthBias = virtualMode ? RendererSettings::GetShadowDepthBias()
                                            : RendererSettings::GetConventionalShadowDepthBias();
        const float normalBias = virtualMode ? RendererSettings::GetShadowNormalBias()
                                             : RendererSettings::GetConventionalShadowNormalBias();
        outShadowMapParams = XMFLOAT4(1.0f / static_cast<float>(shadowSize), depthBias, normalBias, 1.0f);
    }

    void BuildVirtualDirectionalShadowViewProjection(const RuntimeLightState& runtimeLight, UINT level,
                                                     XMMATRIX& outLightViewProjection, XMFLOAT4& outShadowMapParams)
    {
        XMFLOAT3 direction = ShadowCastDirection(runtimeLight.Component);
        XMVECTOR lightDirection = XMVectorSet(direction.x, direction.y, direction.z, 0.0f);
        if (XMVectorGetX(XMVector3LengthSq(lightDirection)) < 0.000001f)
        {
            lightDirection = XMVectorSet(0.25f, 1.0f, -0.25f, 0.0f);
        }
        lightDirection = XMVector3Normalize(lightDirection);

        const bool conventionalCascade = level >= 4;
        UINT actualLevel;
        if (conventionalCascade)
        {
            actualLevel = level - 4;
        }
        else
        {
            actualLevel = level;
        }
        const UINT cascadeCount = static_cast<UINT>(RendererSettings::GetShadowCascadeCount());
        const float residentFraction =
            static_cast<float>(RendererState::g_kVIRTUAL_SHADOW_RESIDENT_PAGES_PER_DIMENSION) /
            static_cast<float>(RendererState::g_kVIRTUAL_SHADOW_PAGES_PER_DIMENSION);

        const float residentRadius =
            RendererSettings::GetVirtualFirstLevelRadius() * static_cast<float>(1u << actualLevel);
        float radius;
        if (conventionalCascade)
        {
            radius = RendererSettings::GetShadowDistance() /
                     static_cast<float>(1u << max(0, static_cast<int>(cascadeCount - 1 - actualLevel)));
        }
        else
        {
            radius = residentRadius / max(residentFraction, 0.01f);
        }

        XMVECTOR viewForward = XMVectorNegate(lightDirection);
        XMVECTOR upHint = XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f);
        if (fabsf(XMVectorGetX(XMVector3Dot(viewForward, upHint))) > 0.96f)
        {
            upHint = XMVectorSet(0.0f, 0.0f, 1.0f, 0.0f);
        }
        const XMVECTOR right = XMVector3Normalize(XMVector3Cross(upHint, viewForward));
        const XMVECTOR lightUp = XMVector3Normalize(XMVector3Cross(viewForward, right));
        const XMFLOAT3 cameraPosition = GetActiveCameraPosition();
        const XMVECTOR camera = XMLoadFloat3(&cameraPosition);

        float planeX = XMVectorGetX(XMVector3Dot(camera, right));
        float planeY = XMVectorGetX(XMVector3Dot(camera, lightUp));
        float planeZ = XMVectorGetX(XMVector3Dot(camera, lightDirection));
        const float pageGrid = static_cast<float>(RendererState::g_kVIRTUAL_SHADOW_PAGES_PER_DIMENSION);
        const float pageWorldSize = (radius * 2.0f) / pageGrid;

        if (RendererSettings::GetStabilizeVirtualClipmaps())
        {
            float snapSize;
            if (conventionalCascade)
            {
                snapSize = (radius * 2.0f) / static_cast<float>(RendererState::GetShadowMapSize());
            }
            else
            {
                snapSize = pageWorldSize;
            }
            planeX = roundf(planeX / snapSize) * snapSize;
            planeY = roundf(planeY / snapSize) * snapSize;

            planeZ = roundf(planeZ / snapSize) * snapSize;
        }

        XMVECTOR target = XMVectorAdd(XMVectorAdd(XMVectorScale(right, planeX), XMVectorScale(lightUp, planeY)),
                                      XMVectorScale(lightDirection, planeZ));
        target = XMVectorSetW(target, 1.0f);

        if (!conventionalCascade && actualLevel < RendererState::g_kMAX_VIRTUAL_SHADOW_LEVELS)
        {
            const int centerPageX = static_cast<int>(roundf(planeX / pageWorldSize));
            const int centerPageY = static_cast<int>(roundf(-planeY / pageWorldSize));
            const int halfGrid = static_cast<int>(RendererState::g_kVIRTUAL_SHADOW_PAGES_PER_DIMENSION / 2);
            g_VirtualShadowPageOrigins[actualLevel] =
                XMFLOAT4(static_cast<float>(centerPageX - halfGrid), static_cast<float>(centerPageY - halfGrid),
                         pageGrid, pageWorldSize);
        }
        else if (conventionalCascade && actualLevel < RendererState::g_kMAX_VIRTUAL_SHADOW_LEVELS)
        {

            g_VirtualShadowPageOrigins[actualLevel] = XMFLOAT4(0.0f, 0.0f, pageGrid, pageWorldSize);
        }

        const XMVECTOR lightPosition = XMVectorAdd(target, XMVectorScale(lightDirection, max(120.0f, radius * 3.0f)));
        const XMMATRIX view = XMMatrixLookAtLH(lightPosition, target, lightUp);
        const float shadowFarClip = max(300.0f, radius * 8.0f);
        const XMMATRIX projection = XMMatrixOrthographicLH(radius * 2.0f, radius * 2.0f, 0.1f, shadowFarClip);
        outLightViewProjection = XMMatrixTranspose(view * projection);

        const float biasScale = (300.0f - 0.1f) / max(shadowFarClip - 0.1f, 0.0001f);
        float virtualLevelBiasScale;
        if (conventionalCascade)
        {
            virtualLevelBiasScale = 1.0f;
        }
        else
        {
            virtualLevelBiasScale = static_cast<float>(1u << actualLevel);
        }
        const float depthBias = conventionalCascade ? RendererSettings::GetConventionalShadowDepthBias()
                                                     : RendererSettings::GetShadowDepthBias();
        const float normalBias = conventionalCascade ? RendererSettings::GetConventionalShadowNormalBias()
                                                      : RendererSettings::GetShadowNormalBias();
        outShadowMapParams = XMFLOAT4(1.0f / static_cast<float>(RendererState::GetShadowMapSize()),
                                     depthBias * biasScale * virtualLevelBiasScale,
                                     normalBias * biasScale * virtualLevelBiasScale, 1.0f);
    }

} // 名前空間

void LightingResources::BeginFrame()
{
    ++g_FrameSerial;
    // カメラの視錐台・画面サイズの判定を 1 フレーム 1 回だけ準備（オブジェクト・ライトのカリングで共有）
    RenderCulling::BeginFrame(g_FrameSerial);
    g_LightCacheValid = false;
    m_TransientCbSlot = 0;
    MaterialBindings::BeginFrame(); // 一時定数の使い回しキャッシュを捨てる
    InstancingSystem::BeginFrame(); // "Sky" エンティティの一覧を作り直す
    RebuildLightCache(true);
}

UINT LightingResources::GetShadowLightCount()
{
    if (!g_LightCacheValid)
    {
        RebuildLightCache();
    }
    return g_ShadowRenderPassCount;
}

XMFLOAT4 LightingResources::GetIesProfileParameters(const LightComponent& light)
{
    if (!RendererSettings::GetIesProfilesEnabled() || light.IesProfilePath.empty() ||
        light.RenderMode != LightRenderMode::Physical ||
        !(light.Type == LightType::Point || light.Type == LightType::Spot || light.Type == LightType::Rect))
    {
        return {};
    }
    const int descriptor = TextureManager::LoadIesProfile(filesystem::u8path(light.IesProfilePath));
    const int relative = descriptor - static_cast<int>(FrameConstants::g_kTEXTURE_SRV_START_INDEX);
    if (relative < 0 || relative >= static_cast<int>(FrameConstants::g_kMAX_SRVS))
    {
        return {};
    }
    float rotation = 0.0f;
    if (std::isfinite(light.IesRotationDegrees))
    {
        rotation = light.IesRotationDegrees / 360.0f;
    }
    return {static_cast<float>(relative + 1), rotation, 0, 0};
}

void LightingResources::SetCurrentShadowPassIndex(UINT index)
{
    if ((g_ShadowRenderPassCount > 0))
    {
        g_CurrentShadowPassIndex = min(index, g_ShadowRenderPassCount - 1);
    }
    else
    {
        g_CurrentShadowPassIndex = 0;
    }
}

XMMATRIX LightingResources::GetCurrentShadowViewProjection()
{
    if (!g_LightCacheValid)
    {
        RebuildLightCache();
    }
    if (g_ShadowRenderPassCount == 0)
    {
        return XMMatrixIdentity();
    }

    return XMMatrixTranspose(g_ShadowRenderPasses[g_CurrentShadowPassIndex].ViewProjection);
}

D3D12_GPU_VIRTUAL_ADDRESS LightingResources::GetShadowConstantBufferAddress(UINT shadowIndex)
{
    if (!m_ShadowConstantBuffer)
    {
        return 0;
    }
    return m_ShadowConstantBuffer->GetGPUVirtualAddress() +
           GetShadowConstantBufferSlot(shadowIndex) * g_kSHADOW_CB_ALIGNED_SIZE;
}

D3D12_GPU_VIRTUAL_ADDRESS LightingResources::GetCurrentShadowConstantBufferAddress()
{
    if (TransmittanceShadows::IsActive())
    {
        return TransmittanceShadows::GetCurrentConstantBufferAddress();
    }
    return GetShadowConstantBufferAddress(g_CurrentShadowPassIndex);
}

void LightingResources::GetCurrentShadowLight(XMFLOAT4& positionType, XMFLOAT4& direction)
{
    const UINT layer = g_ShadowRenderPasses[g_CurrentShadowPassIndex].Layer;
    const EntityID entity = g_ShadowLightEntities[layer];
    const auto& light = ComponentManager::GetComponentUnchecked<LightComponent>(entity);
    const auto& transform = ComponentManager::GetComponentUnchecked<TransformComponent>(entity);
    positionType = {transform.Position.x, transform.Position.y, transform.Position.z, static_cast<float>(light.Type)};
    direction = {light.Direction.x, light.Direction.y, light.Direction.z, 0};
}

D3D12_GPU_VIRTUAL_ADDRESS LightingResources::GetCurrentLightConstantBufferAddress()
{
    if (!m_LightConstantBuffer)
    {
        return 0;
    }
    return m_LightConstantBuffer->GetGPUVirtualAddress() + GraphicsDevice::GetFrameIndex() * g_kLIGHT_CB_ALIGNED_SIZE;
}

D3D12_GPU_VIRTUAL_ADDRESS LightingResources::GetCurrentLightTileIndexBufferAddress()
{
    return LightInstanceBuilder::GetTileIndexAddress(GraphicsDevice::GetFrameIndex());
}

D3D12_GPU_VIRTUAL_ADDRESS LightingResources::GetCurrentVolumetricLightIndexBufferAddress()
{
    return LightInstanceBuilder::GetVolumetricIndexAddress(GraphicsDevice::GetFrameIndex());
}

const LightingResources::LightGridStats& LightingResources::GetLightGridStats()
{
    return g_LightGridStats;
}

UINT LightingResources::GetCurrentDirectionalShadowSlot(EntityID entity)
{
    if (!g_LightCacheValid || g_LightConstantsSerial != g_FrameSerial || entity == g_kINVALID_ENTITY)
    {
        return 0;
    }
    const int layer = FindShadowLightIndex(entity);
    return layer >= 0 ? g_DirectionalShadowSlots[layer] : 0;
}

EntityID LightingResources::GetCurrentSkySunEntity()
{
    return g_LightConstantsSerial == g_FrameSerial ? g_CurrentSkySunEntity : g_kINVALID_ENTITY;
}

void LightingResources::UpdateLightConstantBuffer(float deferredLightStrength)
{
    if (!m_pLightCbvDataBegin)
    {
        return;
    }
    if (g_LightConstantsSerial == g_FrameSerial && fabsf(g_LightConstantsStrength - deferredLightStrength) <= 0.0001f)
    {
        return;
    }

    ID3D12GraphicsCommandList* profileList = GraphicsDevice::GetCommandList();
    std::optional<RenderProfiler::ScopedEvent> profileStep;
    profileStep.emplace("Lights: Shadow Cache Rebuild", profileList);
    const RuntimeLightState& directionalLight = GetCachedLightState(true);
    profileStep.emplace("Lights: Distance Field / Fog", profileList);
    const RuntimeLightState* runtimeLightSelection = nullptr;
    if (directionalLight.HasLight)
    {
        runtimeLightSelection = &(directionalLight);
    }
    else
    {
        runtimeLightSelection = &(GetCachedLightState(false));
    }
    const RuntimeLightState& runtimeLight = *runtimeLightSelection;
    LightConstants constants{};
    LiveToonStyle::Write(constants.LiveToonStyle);
    constants.TextureSamplingParams = TextureMipBias::GetShaderParams();
    Raytracing::BeginLightList();
    WriteAtmosphereConstants(constants);
    for (UINT i = 0; i < RendererState::g_kMAX_SHADER_LIGHTS; ++i)
    {
        constants.LightViewProjections[i] = XMMatrixIdentity();
        constants.LightShadowData[i] =
            XMFLOAT4(-1.0f, 1.0f / static_cast<float>(RendererState::GetShadowMapSize()), 0.000008f, 0.00001f);
    }
    for (UINT i = 0; i < RendererState::g_kMAX_VIRTUAL_SHADOW_LEVELS; ++i)
    {
        constants.VirtualShadowViewProjections[i] = g_VirtualShadowViewProjections[i];
        constants.VirtualShadowParams[i] = g_VirtualShadowParams[i];
        constants.VirtualShadowPageOrigins[i] = g_VirtualShadowPageOrigins[i];
    }
    for (UINT level = 0; level < RendererState::g_kMAX_VIRTUAL_SHADOW_LEVELS; ++level)
    {
        for (UINT group = 0; group < 4; ++group)
        {
            const UINT row = group * 4;
            constants.VirtualShadowResidency[level * 4 + group] =
                XMUINT4(g_VirtualShadowResidencyRows[level][row + 0], g_VirtualShadowResidencyRows[level][row + 1],
                        g_VirtualShadowResidencyRows[level][row + 2], g_VirtualShadowResidencyRows[level][row + 3]);
        }
    }
    constants.VirtualShadowGlobal = XMFLOAT4(g_DirectionalShadowMode, static_cast<float>(g_VirtualShadowLevelCount),
                                             static_cast<float>(RendererSettings::GetShadowFilterRadius()),
                                             RendererSettings::GetShadowResolutionTransition());
    constants.ShadowRuntimeGlobal = XMFLOAT4(static_cast<float>(RendererSettings::GetContactShadowsEnabled()),
                                             RendererSettings::GetContactShadowLength(),
                                             static_cast<float>(RendererSettings::GetContactShadowSteps()),
                                             static_cast<float>(RendererSettings::GetShadowMapMethod()));
    constants.ShadowDebugGlobal = XMFLOAT4(
        static_cast<float>(RendererSettings::GetVirtualShadowDebugMode()), static_cast<float>(g_VirtualShadowCacheHit),
        static_cast<float>(RendererState::g_kVIRTUAL_SHADOW_RESIDENT_PAGES_PER_DIMENSION),
        static_cast<float>(RendererState::g_kVIRTUAL_SHADOW_PAGES_PER_DIMENSION));
    UINT distanceFieldCount = 0;
    if (RendererSettings::GetDistanceFieldShadowsEnabled())
    {
        for (EntityID entity : World::GetView<TransformComponent, AABBComponent>())
        {
            if (distanceFieldCount >= RendererState::g_kMAX_DISTANCE_FIELD_SHADOW_OBJECTS)
            {
                break;
            }
            if (!IsShadowBoundsEntity(entity))
            {
                continue;
            }
            // 箱の距離場では、部分的な減衰や色付きの減衰を表現できない。
            if (ComponentManager::HasComponent<MaterialComponent>(entity))
            {
                const auto& source = ComponentManager::GetComponentUnchecked<MaterialComponent>(entity);
                bool opaque = false;
                for (size_t slot = 0; slot < max(size_t(1), source.MaterialSlots.size()); ++slot)
                {
                    opaque |= MaterialSystem::CastsShadowInPass(MaterialManager::Resolve(source, slot), false);
                }
                if (!opaque)
                {
                    continue;
                }
            }
            const auto& transform = ComponentManager::GetComponentUnchecked<TransformComponent>(entity);
            const auto& aabb = ComponentManager::GetComponentUnchecked<AABBComponent>(entity);
            const XMFLOAT3 center = {transform.Position.x + aabb.Center.x * transform.Scale.x,
                                     transform.Position.y + aabb.Center.y * transform.Scale.y,
                                     transform.Position.z + aabb.Center.z * transform.Scale.z};
            const XMFLOAT3 extents = {max(fabsf(aabb.Extents.x * transform.Scale.x), 0.02f),
                                      max(fabsf(aabb.Extents.y * transform.Scale.y), 0.02f),
                                      max(fabsf(aabb.Extents.z * transform.Scale.z), 0.02f)};
            constants.DistanceFieldData0[distanceFieldCount] = XMFLOAT4(center.x, center.y, center.z, 1.0f);
            constants.DistanceFieldData1[distanceFieldCount] = XMFLOAT4(extents.x, extents.y, extents.z, 0.0f);
            ++distanceFieldCount;
        }
    }
    float distanceFieldLightCount;
    if (RendererSettings::GetDistanceFieldShadowsEnabled())
    {
        distanceFieldLightCount = static_cast<float>(distanceFieldCount);
    }
    else
    {
        distanceFieldLightCount = 0.0f;
    }
    constants.DistanceFieldGlobal =
        XMFLOAT4(distanceFieldLightCount, RendererSettings::GetDistanceFieldShadowDistance(),
                 static_cast<float>(RendererSettings::GetDistanceFieldShadowSteps()), 0.0f);
    const auto& localFogVolumes = LocalHeightFog::GetVolumes();
    const UINT localFogCount =
        min(static_cast<UINT>(localFogVolumes.size()), RendererState::g_kMAX_LOCAL_HEIGHT_FOG_VOLUMES);
    for (UINT i = 0; i < localFogCount; ++i)
    {
        const auto& volume = localFogVolumes[i];
        constants.LocalFogData0[i] =
            XMFLOAT4(volume.Position.x, volume.Position.y, volume.Position.z, max(volume.Radius, 0.01f));
        constants.LocalFogData1[i] = XMFLOAT4(max(volume.HeightFalloff, 0.0f), max(volume.Density, 0.0f),
                                              static_cast<float>(volume.Shape), static_cast<float>(volume.Enabled));
        constants.LocalFogColors[i] = XMFLOAT4(volume.Color.x, volume.Color.y, volume.Color.z, 1.0f);
    }
    constants.LocalFogGlobal = XMFLOAT4(static_cast<float>(localFogCount), 0.0f, 0.0f, 0.0f);
    if (runtimeLight.HasLight)
    {
        const LightComponent& lightComponent = runtimeLight.Component;
        XMFLOAT3 lightDirection = NormalizeFloat3(lightComponent.Direction, {0.0f, 1.0f, -1.0f});
        XMFLOAT4 lightColor = lightComponent.Color;
        lightColor.w = deferredLightStrength * lightComponent.Intensity;

        constants.LightDirection = XMFLOAT4(lightDirection.x, lightDirection.y, lightDirection.z, lightComponent.Range);
        constants.LightColor = lightColor;
        constants.LightPositionType = XMFLOAT4(runtimeLight.Position.x, runtimeLight.Position.y,
                                               runtimeLight.Position.z, static_cast<float>(lightComponent.Type));
        constants.LightExtra = PackLightExtra(lightComponent);
    }
    else
    {
        constants.LightDirection = XMFLOAT4(0.0f, 1.0f, -1.0f, 12.0f);
        constants.LightColor = XMFLOAT4(1.0f, 1.0f, 1.0f, 0.0f);
        constants.LightPositionType = XMFLOAT4(0.0f, 0.0f, 0.0f, static_cast<float>(LightType::Directional));
        constants.LightExtra = XMFLOAT4(cosf(18.0f * XM_PI / 180.0f), cosf(32.0f * XM_PI / 180.0f), 0.35f, 0.0f);
    }

    profileStep.emplace("Lights: Collect / Sort", profileList);

    // この更新中は ECS のライト構成は変わらない。パス文字列を含む LightComponent 自体は
    // コピー・ソートせず、転送時に Entity から参照する。距離フェードは候補の強度だけに適用する。
    struct VisibleLightCandidate
    {
        EntityID Entity = g_kINVALID_ENTITY;
        XMFLOAT3 Position{};
        UINT MinTileX = 0;
        UINT MinTileY = 0;
        UINT MaxTileX = 0;
        UINT MaxTileY = 0;
        float Score = 0.0f;
        float Intensity = 0.0f;
        LightRenderMode RenderMode = LightRenderMode::Physical;
        bool Directional = false;
        bool AffectsVolumetrics = false;
        bool AffectsForward = false;
    };
    static_assert(std::is_trivially_copyable_v<VisibleLightCandidate>);

    g_LightGridStats = {};
    const UINT sceneWidth = max(m_SceneWidth, 1u);
    const UINT sceneHeight = max(m_SceneHeight, 1u);
    const UINT tileCountX = (sceneWidth + g_kLIGHT_TILE_SIZE - 1) / g_kLIGHT_TILE_SIZE;
    const UINT tileCountY = (sceneHeight + g_kLIGHT_TILE_SIZE - 1) / g_kLIGHT_TILE_SIZE;
    g_LightGridStats.TileCountX = tileCountX;
    g_LightGridStats.TileCountY = tileCountY;

    XMMATRIX cameraView = XMMatrixIdentity();
    XMMATRIX cameraProjection = XMMatrixIdentity();
    Camera::GetCameraMatrices(Camera::GetCameraEntity(), cameraView, cameraProjection);
    const float projectionX = fabsf(XMVectorGetX(cameraProjection.r[0]));
    const float projectionY = fabsf(XMVectorGetY(cameraProjection.r[1]));
    const bool orthographic = fabsf(XMVectorGetW(cameraProjection.r[3])) > 0.5f;
    const float offsetX = XMVectorGetX(cameraProjection.r[orthographic ? 3 : 2]);
    const float offsetY = XMVectorGetY(cameraProjection.r[orthographic ? 3 : 2]);

    // LH 射影の手前のクリップ面は通常 Z で clip.z = 0、逆 Z で clip.z = clip.w（無限遠も同じ）。
    const float depthScale = XMVectorGetZ(cameraProjection.r[2]);
    const float depthBias = XMVectorGetZ(cameraProjection.r[3]);
    const float nearScale = depthBias > 0.0f ? XMVectorGetW(cameraProjection.r[2]) - depthScale : depthScale;
    const float nearOffset = depthBias > 0.0f ? depthBias - XMVectorGetW(cameraProjection.r[3]) : -depthBias;
    const float nearClip = nearScale > 0.0f ? nearOffset / nearScale : -1.0f;
    // 逆 Z の平行投影では far が大きいと depthBias ≈ 1。clip.z が 1 に丸まる領域を除外しない。
    const float rejectBefore = orthographic && depthBias > 1.0f && nearScale > 0.0f
                                   ? (std::nextafter(depthBias, 1.0f) - 1.0f) / nearScale
                                   : nearClip;

    auto calculateTileBounds = [&](const LightComponent& light, const XMFLOAT3& position, UINT& minTileX,
                                   UINT& minTileY, UINT& maxTileX, UINT& maxTileY) -> bool {
        const auto fullScreen = [&]() {
            minTileX = 0;
            minTileY = 0;
            maxTileX = tileCountX - 1;
            maxTileY = tileCountY - 1;
            return true;
        };
        if (light.Type == LightType::Directional || nearClip < 0.0f || !std::isfinite(nearClip))
        {
            return fullScreen();
        }

        XMFLOAT3 viewPosition{};
        XMStoreFloat3(&viewPosition, XMVector3TransformCoord(XMLoadFloat3(&position), cameraView));
        const float radius = LightInfluenceRadius(light);
        const double z = viewPosition.z;
        if (z + radius < rejectBefore)
        {
            return false;
        }
        if (z - radius <= nearClip)
        {
            return fullScreen();
        }

        double minPixelX, minPixelY, maxPixelX, maxPixelY;
        if (orthographic)
        {
            const float centerPixelX = ((viewPosition.x * projectionX + offsetX) * 0.5f + 0.5f) * sceneWidth;
            const float centerPixelY = (-(viewPosition.y * projectionY + offsetY) * 0.5f + 0.5f) * sceneHeight;
            const float radiusPixelX = radius * projectionX * 0.5f * sceneWidth;
            const float radiusPixelY = radius * projectionY * 0.5f * sceneHeight;
            minPixelX = centerPixelX - radiusPixelX;
            minPixelY = centerPixelY - radiusPixelY;
            maxPixelX = ceilf(centerPixelX + radiusPixelX);
            maxPixelY = ceilf(centerPixelY + radiusPixelY);
        }
        else
        {
            // 透視投影した球は画面端で楕円になる。原点を通る接線 x = s*z は
            // (x - s*z)^2 = r^2*(1+s^2) を満たす。根の中点と半幅を各軸で求める。
            // z ≈ r での桁落ちを避けるため分母を因数分解し、倍精度で計算する。
            const double x = viewPosition.x;
            const double y = viewPosition.y;
            const double d = (z - radius) * (z + radius);
            const double inverse = 1.0 / d;
            const double sx = projectionX * inverse * 0.5 * sceneWidth;
            const double sy = projectionY * inverse * 0.5 * sceneHeight;
            const double centerPixelX = (1.0 + offsetX) * 0.5 * sceneWidth + x * z * sx;
            const double centerPixelY = (1.0 - offsetY) * 0.5 * sceneHeight - y * z * sy;
            const double radiusPixelX = radius * std::sqrt(x * x + d) * sx;
            const double radiusPixelY = radius * std::sqrt(y * y + d) * sy;
            minPixelX = centerPixelX - radiusPixelX;
            minPixelY = centerPixelY - radiusPixelY;
            maxPixelX = std::ceil(centerPixelX + radiusPixelX);
            maxPixelY = std::ceil(centerPixelY + radiusPixelY);
        }
        if (!std::isfinite(minPixelX) || !std::isfinite(minPixelY) || !std::isfinite(maxPixelX) ||
            !std::isfinite(maxPixelY))
        {
            return fullScreen();
        }
        if (maxPixelX < 0 || maxPixelY < 0 || minPixelX >= sceneWidth || minPixelY >= sceneHeight)
        {
            return false;
        }

        // 大きな球の画面外座標は整数の範囲を超えるので、変換前にクリップする。非負の下限は変換で floor。
        minTileX = static_cast<UINT>(max(minPixelX, 0.0)) / g_kLIGHT_TILE_SIZE;
        minTileY = static_cast<UINT>(max(minPixelY, 0.0)) / g_kLIGHT_TILE_SIZE;
        maxTileX = static_cast<UINT>(min(maxPixelX, static_cast<double>(sceneWidth - 1))) / g_kLIGHT_TILE_SIZE;
        maxTileY = static_cast<UINT>(min(maxPixelY, static_cast<double>(sceneHeight - 1))) / g_kLIGHT_TILE_SIZE;
        return true;
    };

    // 毎フレームの確保をなくすため使い回す（ライト更新はメインスレッドのみ）。
    static vector<VisibleLightCandidate> candidates;
    candidates.clear();
    const EntityID shotCamera = Camera::GetCameraEntity();
    UINT probeCount = 0;
    for (EntityID entity : World::GetView<LightComponent, TransformComponent>())
    {
        ++g_LightGridStats.AuthoredLights;
        const auto& light = ComponentManager::GetComponentUnchecked<LightComponent>(entity);
        if (!light.IsActiveForCamera(shotCamera) || light.RenderMode == LightRenderMode::EmissionOnly)
        {
            continue;
        }
        if (light.RenderMode == LightRenderMode::ReflectionProbe)
        {
            if (probeCount < std::size(constants.ReflectionProbeCenters) && !light.ReflectionTexturePath.empty() &&
                light.Range > 0.0f && light.Intensity > 0.0f)
            {
                const int texture = TextureManager::LoadTexture(light.ReflectionTexturePath.c_str());
                const int index = texture - static_cast<int>(g_kTEXTURE_SRV_START_INDEX);
                if (texture != TextureManager::GetErrorTextureIndex() && index >= 0 &&
                    index < static_cast<int>(g_kMAX_SRVS) && TextureManager::GetTextureResource(texture))
                {
                    TextureManager::TouchTexture(texture);
                    const auto& transform = ComponentManager::GetComponentUnchecked<TransformComponent>(entity);
                    constants.ReflectionProbeCenters[probeCount] =
                        {transform.WorldMatrix._41, transform.WorldMatrix._42, transform.WorldMatrix._43, light.Range};
                    constants.ReflectionProbeSettings[probeCount] =
                        {static_cast<float>(index), light.Intensity, light.ReflectionBlendDistance,
                         light.ReflectionDxrRoughness};
                    ++probeCount;
                }
            }
            continue;
        }
        if (light.RenderMode == LightRenderMode::Physical)
        {
            ++g_LightGridStats.ActivePhysicalLights;
        }
        else
        {
            ++g_LightGridStats.ActiveDecalLights;
        }

        const auto& transform = ComponentManager::GetComponentUnchecked<TransformComponent>(entity);
        // 負荷削減：ライトの視錐台カリング（球 × 6 平面）と距離・画面サイズの LOD（境界でフェード）
        const float cullWeight =
            RenderCulling::LightWeight(transform.Position, LightInfluenceRadius(light),
                                      light.Type == LightType::Directional);
        if (cullWeight <= 0.0f)
        {
            continue;
        }
        VisibleLightCandidate candidate{};
        candidate.Entity = entity;
        candidate.Intensity = light.Intensity * cullWeight;
        candidate.RenderMode = light.RenderMode;
        candidate.AffectsVolumetrics = light.AffectsVolumetrics;
        candidate.AffectsForward = light.AffectsForward;
        candidate.Position = transform.Position;
        candidate.Directional = light.Type == LightType::Directional;
        if (!calculateTileBounds(light, transform.Position, candidate.MinTileX, candidate.MinTileY, candidate.MaxTileX,
                                 candidate.MaxTileY))
        {
            continue;
        }
        ++g_LightGridStats.OnScreenLights;
        if (light.AffectsVolumetrics && light.VolumeDensity > 0.0001f)
        {
            ++g_LightGridStats.VolumetricLights;
        }
        if (light.CastShadow)
        {
            ++g_LightGridStats.ShadowedLights;
        }
        const float tileCoverage = static_cast<float>((candidate.MaxTileX - candidate.MinTileX + 1) *
                                                      (candidate.MaxTileY - candidate.MinTileY + 1)) /
                                   max(static_cast<float>(tileCountX * tileCountY), 1.0f);
        const float luminance = max(light.Color.x * 0.299f + light.Color.y * 0.587f + light.Color.z * 0.114f, 0.0f);
        candidate.Score = light.Priority * 1000.0f + max(light.Intensity, 0.0f) * luminance * (0.25f + tileCoverage);
        candidates.push_back(candidate);
    }

    // 比較の最後でEntityを使うため順序は一意。stable_sortは不要。
    sort(candidates.begin(), candidates.end(), [](const VisibleLightCandidate& lhs, const VisibleLightCandidate& rhs) {
        if (lhs.RenderMode != rhs.RenderMode)
        {
            return lhs.RenderMode == LightRenderMode::Physical;
        }
        if (lhs.Directional != rhs.Directional)
        {
            return lhs.Directional;
        }
        if (lhs.AffectsVolumetrics != rhs.AffectsVolumetrics)
        {
            return lhs.AffectsVolumetrics;
        }
        if (fabsf(lhs.Score - rhs.Score) > 0.000001f)
        {
            return lhs.Score > rhs.Score;
        }
        return lhs.Entity < rhs.Entity;
    });

    profileStep.emplace("Lights: MegaLights Upload", profileList);
    // ---- MegaLights：画面内のローカルライトをクラスターグリッド用のバッファへ（予算・160 灯の制限なし）
    //   ・シャドウマップを持つライト / ディレクショナル / Volume / Decal は従来の経路
    //   ・グリッドに載せたライトは、定数バッファ側で LightFlags.x = 2（不透明面はグリッドが評価）にする
    //   ・同じフレームで 2 回目の呼び出し（強度違いなど）では振り分けを変えない
    static vector<uint8_t> megaLightEntities(g_kMAX_ENTITIES, 0);
    static vector<EntityID> megaLightMarked;
    if (MegaLights::BeginFrame(GraphicsDevice::GetFrameIndex(), g_FrameSerial))
    {
        for (EntityID entity : megaLightMarked)
        {
            megaLightEntities[entity] = 0;
        }
        megaLightMarked.clear();
        if (MegaLights::IsEnabled())
        {
            for (const VisibleLightCandidate& candidate : candidates)
            {
                const auto& light = ComponentManager::GetComponentUnchecked<LightComponent>(candidate.Entity);
                const bool local =
                    light.Type == LightType::Point || light.Type == LightType::Spot || light.Type == LightType::Rect;
                // チャンネル限定のライトはグリッド（チャンネル判定なし）に入れず、通常のライトループで評価する
                if (!local || !light.AllowMegaLights || !light.AffectsOpaque || (light.LightingChannels & 3) != 3 ||
                    light.RenderMode != LightRenderMode::Physical || candidate.Intensity <= 0.0f ||
                    candidate.Entity >= g_kMAX_ENTITIES || FindShadowLightIndex(candidate.Entity) >= 0)
                {
                    continue;
                }
                const XMFLOAT3 direction = NormalizeFloat3(light.Direction, {0.0f, 1.0f, -1.0f});

                MegaLights::GpuLight gpuLight{};
                gpuLight.PositionType = XMFLOAT4(candidate.Position.x, candidate.Position.y, candidate.Position.z,
                                                 static_cast<float>(light.Type));
                gpuLight.DirectionRange = XMFLOAT4(direction.x, direction.y, direction.z, light.Range);
                gpuLight.Color =
                    XMFLOAT4(light.Color.x, light.Color.y, light.Color.z, deferredLightStrength * candidate.Intensity);
                gpuLight.Extra = PackLightExtra(light);
                const float sourceRadius = GetShadowSourceRadius(light);
                // x：bit0 影を落とす / bit1 Forward（半透明）に影響（M7）
                const float lightBits = (light.CastShadow ? 1.0f : 0.0f) + (light.AffectsForward ? 2.0f : 0.0f);
                gpuLight.Flags = XMFLOAT4(lightBits, sourceRadius, 0.0f, 0.0f);
                gpuLight.IesProfile = GetIesProfileParameters(light);
                gpuLight.IesProfile.z = sourceRadius;
                gpuLight.IesProfile.w = PackLightChannelsAndSpecular(light); // スペキュラ強度（グリッドは全チャンネルのみ）
                // M7：Rect のテクスチャ（Extra.w = テクスチャ番号 + 1。番号はエンジンのテクスチャ SRV の先頭から）
                if (light.Type == LightType::Rect && !light.AreaTexturePath.empty())
                {
                    static unordered_map<string, int> areaTextureCache;
                    auto found = areaTextureCache.find(light.AreaTexturePath);
                    if (found == areaTextureCache.end())
                    {
                        found = areaTextureCache
                                    .emplace(light.AreaTexturePath,
                                             TextureManager::LoadTexture(light.AreaTexturePath.c_str()))
                                    .first;
                    }
                    const int relative = found->second - static_cast<int>(FrameConstants::g_kTEXTURE_SRV_START_INDEX);
                    if (relative >= 0 && relative < static_cast<int>(FrameConstants::g_kMAX_SRVS))
                    {
                        gpuLight.Extra.w = static_cast<float>(relative + 1);
                    }
                }
                const uint32_t entityKey = static_cast<uint32_t>(candidate.Entity);
                memcpy(&gpuLight.Flags.z, &entityKey,
                       sizeof(entityKey));                         // M4：可視ライトハッシュのキー（フレーム間で不変）
                gpuLight.Flags.w = max(candidate.Intensity, 0.0f); // M6：フォグ用（ディファードの強度係数を掛けない強度）
                if (!MegaLights::AddLight(candidate.Entity, gpuLight))
                {
                    continue;
                }
                megaLightEntities[candidate.Entity] = 1;
                megaLightMarked.push_back(candidate.Entity);
            }
        }
    }

    profileStep.emplace("Lights: Constant Buffer / Tile Grid", profileList);
    const UINT screenLightBudget =
        min(static_cast<UINT>(RendererSettings::GetScreenLightBudget()), g_kMAX_SHADER_LIGHTS);
    const UINT physicalTileLightBudget =
        min(static_cast<UINT>(RendererSettings::GetTileLightBudget()), g_kMAX_LIGHTS_PER_TILE);
    const UINT decalLightBudget =
        min(static_cast<UINT>(RendererSettings::GetDecalLightBudget()), g_kMAX_SHADER_LIGHTS - screenLightBudget);
    const UINT decalTileLightBudget = min(static_cast<UINT>(RendererSettings::GetDecalTileLightBudget()),
                                          g_kMAX_LIGHTS_PER_TILE - physicalTileLightBudget);
    const UINT volumetricLightBudget = min(static_cast<UINT>(RendererSettings::GetVolumetricLightBudget()), 5u);
    static vector<VisibleLightCandidate> selectedCandidates;
    selectedCandidates.clear();
    selectedCandidates.reserve(screenLightBudget + decalLightBudget);
    UINT selectedPhysicalLights = 0;
    UINT selectedDecalLights = 0;
    UINT occludedSkipped = 0;
    const bool forwardGrid = MegaLights::GetSettings().Translucency;
    // GPU の可視ビットは不透明面だけ。M7 が無効なら、半透明に届く可能性のあるライトを
    // 2D タイルの補欠として残す。candidates は選択中に変更しない。
    std::array<const VisibleLightCandidate*, g_kMAX_SHADER_LIGHTS> forwardFallback;
    UINT fallbackCount = 0;
    for (const VisibleLightCandidate& candidate : candidates)
    {
        // 不透明面に届かないライトは通常の定数枠から外す。グリッドは毎フレーム再構築して再判定する。
        if (RenderCulling::GetSettings().LightOcclusionCulling && !candidate.AffectsVolumetrics &&
            candidate.Entity < g_kMAX_ENTITIES && megaLightEntities[candidate.Entity] != 0 &&
            MegaLights::IsLightOccluded(candidate.Entity))
        {
            if (!forwardGrid && candidate.AffectsForward &&
                selectedPhysicalLights + fallbackCount < screenLightBudget)
            {
                forwardFallback[fallbackCount++] = &candidate;
            }
            ++occludedSkipped;
            continue;
        }
        if (candidate.RenderMode == LightRenderMode::Physical)
        {
            if (selectedPhysicalLights >= screenLightBudget)
            {
                continue;
            }
            ++selectedPhysicalLights;
        }
        else
        {
            if (selectedDecalLights >= decalLightBudget)
            {
                continue;
            }
            ++selectedDecalLights;
        }
        selectedCandidates.push_back(candidate);
    }
    // 既存の定数・タイル枠を奪わないよう、通常の選択後に物理ライトの空き枠だけを埋める。
    for (UINT i = 0; i < fallbackCount && selectedPhysicalLights < screenLightBudget; ++i)
    {
        selectedCandidates.push_back(*forwardFallback[i]);
        ++selectedPhysicalLights;
        --occludedSkipped;
    }
    RenderCulling::MutableStats().LightsOccluded = occludedSkipped;
    const UINT lightCount = static_cast<UINT>(selectedCandidates.size());
    g_LightGridStats.GpuVisibleLights = lightCount;
    g_LightGridStats.GpuPhysicalLights = selectedPhysicalLights;
    g_LightGridStats.GpuDecalLights = selectedDecalLights;
    g_CurrentSkySunEntity = g_kINVALID_ENTITY;
    g_DirectionalShadowSlots.fill(0);
    const auto suns = World::GetView<SunComponent, LightComponent>();
    UINT enabledVolumetricLights = 0;
    // LightInstanceBuilderCS は深度や受光面のフラグを見る前に、種別ごとに入力順で枠を埋める。
    // 先頭の予算数の矩形が共通して覆うタイルには、後続の同種ライトは絶対に入らない。
    struct TilePrefix
    {
        UINT Count = 0;
        XMUINT4 Intersection{0u, 0u, ~0u, ~0u};

        bool TryAdd(const XMUINT4& bounds, UINT budget)
        {
            if (Count >= budget)
            {
                return bounds.x < Intersection.x || bounds.y < Intersection.y || bounds.z > Intersection.z ||
                       bounds.w > Intersection.w;
            }
            ++Count;
            Intersection.x = max(Intersection.x, bounds.x);
            Intersection.y = max(Intersection.y, bounds.y);
            Intersection.z = min(Intersection.z, bounds.z);
            Intersection.w = min(Intersection.w, bounds.w);
            return true;
        }
    };
    TilePrefix physicalPrefix, decalPrefix;
    static vector<LightInstanceBuilder::Input> lightInstances;
    lightInstances.clear();
    lightInstances.reserve(lightCount);
    for (UINT lightIndex = 0; lightIndex < lightCount; ++lightIndex)
    {
        const VisibleLightCandidate& candidate = selectedCandidates[lightIndex];
        const auto& light = ComponentManager::GetComponentUnchecked<LightComponent>(candidate.Entity);
        const XMFLOAT3 direction = NormalizeFloat3(light.Direction, {0.0f, 1.0f, -1.0f});
        XMFLOAT4 color = light.Color;
        color.w = deferredLightStrength * candidate.Intensity;

        constants.LightDirections[lightIndex] = XMFLOAT4(direction.x, direction.y, direction.z, light.Range);
        constants.LightColors[lightIndex] = color;
        if (!suns.empty() && candidate.Entity == *suns.begin() && light.Type == LightType::Directional &&
            light.RenderMode == LightRenderMode::Physical)
        {
            g_CurrentSkySunEntity = candidate.Entity;
            constants.SkySunDirection = {direction.x, direction.y, direction.z, static_cast<float>(lightIndex + 1)};
            const auto& cycle = DayNightCycle::GetSettings();
            const auto& sun = ComponentManager::GetComponentUnchecked<SunComponent>(candidate.Entity);
            if (cycle.AutomaticLighting && sun.SyncDirectionalLight)
            {
                // Match the legacy noon luminance at the zenith reference. Its tint has luminance
                // 0.953, while the default clear-air zenith transmission has luminance ~0.864.
                // Do not apply the ground light's time-of-day colour or fade to this source.
                const float irradiance = max(cycle.DayIntensity, 0.0f) * deferredLightStrength * 1.10f;
                constants.SkySunToaIrradiance = {irradiance, irradiance, irradiance, 1.0f};
            }
        }

        constants.LightPositionTypes[lightIndex] =
            XMFLOAT4(candidate.Position.x, candidate.Position.y, candidate.Position.z, static_cast<float>(light.Type));
        constants.LightIesProfiles[lightIndex] = GetIesProfileParameters(light);
        constants.LightIesProfiles[lightIndex].z = GetShadowSourceRadius(light);
        constants.LightIesProfiles[lightIndex].w = PackLightChannelsAndSpecular(light);
        constants.LightExtras[lightIndex] = PackLightExtra(light);
        const bool enableVolumetrics = light.Type != LightType::Capsule &&
                                       light.RenderMode == LightRenderMode::Physical && light.AffectsVolumetrics &&
                                       light.VolumeDensity > 0.0001f && enabledVolumetricLights < volumetricLightBudget;
        if (enableVolumetrics)
        {
            ++enabledVolumetricLights;
        }
        const bool decal = light.RenderMode == LightRenderMode::Decal;
        const bool inMegaLightGrid = candidate.Entity < g_kMAX_ENTITIES && megaLightEntities[candidate.Entity] != 0;
        // 不透明面は MegaLights、半透明は M7 に任せられない場合だけ 2D タイルの枠を使う。
        // 霧専用の入力は空の範囲にする。Metadata.w によるボリューム一覧の構築は独立している。
        const bool opaqueTile = light.AffectsOpaque && !inMegaLightGrid;
        const bool forwardTile = light.AffectsForward && !(inMegaLightGrid && forwardGrid);
        const UINT slotBegin = decal ? physicalTileLightBudget : 0u;
        const UINT slotBudget = decal ? decalTileLightBudget : physicalTileLightBudget;
        const UINT slotEnd = slotBegin + (opaqueTile || forwardTile ? slotBudget : 0u);
        const XMUINT4 bounds(candidate.MinTileX, candidate.MinTileY, candidate.MaxTileX, candidate.MaxTileY);
        auto& prefix = decal ? decalPrefix : physicalPrefix;
        const bool tileCandidate = slotBegin < slotEnd && prefix.TryAdd(bounds, slotBudget);
        // 表面の枠が埋まっていても、霧用の入力とその順序は常に維持する。
        if (tileCandidate || enableVolumetrics)
        {
            LightInstanceBuilder::Input instance{};
            instance.TileBounds = bounds;
            instance.Metadata = XMUINT4(lightIndex, slotBegin, slotEnd, static_cast<UINT>(enableVolumetrics));
            lightInstances.push_back(instance);
        }
        float opaqueLightMode = 0.0f;
        if (light.AffectsOpaque)
        {
            opaqueLightMode = 1.0f;
            if (inMegaLightGrid)
            {
                opaqueLightMode = 2.0f;
            }
        }
        constants.LightFlags[lightIndex] =
            XMFLOAT4(opaqueLightMode, static_cast<float>(light.AffectsForward), static_cast<float>(enableVolumetrics),
                     static_cast<float>(light.RenderMode));

        constants.LightShadowData[lightIndex] = XMFLOAT4(-1.0f, 0.0f, 0.0f, 0.0f);
        Raytracing::SetLightShadowFlag(lightIndex, light.CastShadow && light.Type != LightType::Capsule &&
                                                     light.RenderMode == LightRenderMode::Physical);
        const int shadowIndex = FindShadowLightIndex(candidate.Entity);
        if (shadowIndex >= 0)
        {
            if (light.Type == LightType::Directional && light.CastShadow)
            {
                // フォグのライト順と影レイヤー順は LightParams の順とは異なる。
                g_DirectionalShadowSlots[shadowIndex] = lightIndex + 1;
            }
            constants.LightViewProjections[lightIndex] = g_ShadowLightViewProjections[shadowIndex];
            float gridWidth;
            if ((candidate.Entity == g_VirtualShadowLightEntity))
            {
                gridWidth = -max(g_ShadowMapParams[shadowIndex].z, 0.0000001f);
            }
            else
            {
                gridWidth = g_ShadowMapParams[shadowIndex].z;
            }
            constants.LightShadowData[lightIndex] =
                XMFLOAT4(static_cast<float>(shadowIndex), g_ShadowMapParams[shadowIndex].x,
                         g_ShadowMapParams[shadowIndex].y, gridWidth);
        }
    }

    // Append after all authored lights (including the forward fallback). Never evict an
    // authored tile, allocate a shadow atlas layer, create an entity or alter the fog list.
    // Slot 0 also drives legacy sky/lighting fallbacks: never put the flash in that slot.
    UINT flashCount = 0;
    static_assert(static_cast<UINT>(LightType::Capsule) + 1 == WeatherFlashSurface::kShadowedPointKind);
    if (lightCount > 0 && lightCount < g_kMAX_SHADER_LIGHTS && selectedPhysicalLights < screenLightBudget &&
        physicalTileLightBudget > 0 && deferredLightStrength > 0 && (RenderQuality::GetWeatherWorldFlags() & 512u) &&
        Raytracing::UsesRaytracedShadows())
    {
        const auto camera = RenderQuality::GetWeatherObserverWorld();
        WeatherFlashSurface::Point flash{};
        if (WeatherFlashSurface::Build(RenderQuality::GetWeatherLightning(), camera.x, camera.y, camera.z,
                                       RenderQuality::GetWeatherMetersPerUnit(), flash))
        {
            const XMFLOAT3 position(flash.x, flash.y, flash.z);
            LightComponent point{};
            point.Type = LightType::Point;
            point.Range = flash.range;
            XMUINT4 bounds{};
            if (calculateTileBounds(point, position, bounds.x, bounds.y, bounds.z, bounds.w) &&
                physicalPrefix.TryAdd(bounds, physicalTileLightBudget))
            {
                const UINT slot = lightCount;
                constants.LightPositionTypes[slot] = {position.x, position.y, position.z,
                                                      static_cast<float>(WeatherFlashSurface::kShadowedPointKind)};
                constants.LightDirections[slot] = {0, 1, 0, flash.range};
                constants.LightColors[slot] = {.80f, .88f, 1.f, deferredLightStrength * flash.power};
                constants.LightFlags[slot] = {1, 1, 0, 0};
                constants.LightShadowData[slot] = {-1, 0, 0, 0};
                // A point source takes a single finite segment query (not 8 disk samples).
                // No IES texture / volume density / raster projection for this transient.
                Raytracing::SetLightShadowFlag(slot, true);
                LightInstanceBuilder::Input instance{};
                instance.TileBounds = bounds;
                instance.Metadata = XMUINT4(slot, 0u, physicalTileLightBudget, 0u);
                lightInstances.push_back(instance);
                flashCount = 1;
                ++g_LightGridStats.GpuVisibleLights;
                ++g_LightGridStats.GpuPhysicalLights;
            }
        }
    }

    const UINT slotsPerTile = physicalTileLightBudget + decalTileLightBudget;
    // 各種別で実際にタイルへ書ける最大数。グリッド専用やボリューム専用の空き範囲は含めない。
    const UINT tileWriteLimit = physicalPrefix.Count + decalPrefix.Count;
    bool lightGridAvailable =
        tileCountX * tileCountY <= g_kMAX_LIGHT_TILE_COUNT && slotsPerTile > 0 &&
        LightInstanceBuilder::Build(GraphicsDevice::GetCommandList(), GraphicsDevice::GetFrameIndex(), lightInstances,
                                    tileCountX, tileCountY, tileWriteLimit);
    if (lightGridAvailable)
    {
        g_LightGridStats.MaxLightsPerTile = slotsPerTile;
    }
    constants.LocalFogGlobal.y = static_cast<float>(enabledVolumetricLights);

    float gridHeight;
    if (lightGridAvailable)
    {
        gridHeight = static_cast<float>(tileCountX);
    }
    else
    {
        gridHeight = 0.0f;
    }
    float gridLightCount;
    if (lightGridAvailable)
    {
        gridLightCount = static_cast<float>(tileCountY);
    }
    else
    {
        gridLightCount = 0.0f;
    }
    float shader6;
    if (lightGridAvailable)
    {
        shader6 = static_cast<float>(slotsPerTile);
    }
    else
    {
        shader6 = 0.0f;
    }
    constants.LightCount = XMFLOAT4(static_cast<float>(lightCount + flashCount), gridHeight, gridLightCount, shader6);
    auto* lightDst =
        static_cast<UINT8*>(m_pLightCbvDataBegin) + GraphicsDevice::GetFrameIndex() * g_kLIGHT_CB_ALIGNED_SIZE;
    memcpy(lightDst, &constants, sizeof(constants));

    MaterialBindings::UpdateDeferredLightingMaterial();

    g_LightConstantsSerial = g_FrameSerial;
    g_LightConstantsStrength = deferredLightStrength;
}

void LightingResources::UpdateShadowConstantBuffer()
{
    if (!m_pShadowCbvDataBegin)
    {
        return;
    }
    if (!g_LightCacheValid)
    {
        RebuildLightCache();
    }
    if (g_CurrentShadowPassIndex >= g_ShadowRenderPassCount)
    {
        return;
    }
    if (g_ShadowConstantsSerial == g_FrameSerial && g_ShadowConstantsPassIndex == g_CurrentShadowPassIndex &&
        g_ShadowConstantsTransmissionEnabled == TransmittanceShadows::HasCasters())
    {
        return;
    }

    ShadowConstants constants{};
    constants.LightViewProjection = g_ShadowRenderPasses[g_CurrentShadowPassIndex].ViewProjection;
    constants.ShadowMapParams = g_ShadowRenderPasses[g_CurrentShadowPassIndex].Params;
    constants.ShadowFilterParams.x = static_cast<float>(RendererSettings::GetShadowFilterRadius());
    constants.ShadowFilterParams.y = TransmittanceShadows::HasCasters() ? 1.0f : 0.0f;
    auto* dst = static_cast<UINT8*>(m_pShadowCbvDataBegin) +
                GetShadowConstantBufferSlot(g_CurrentShadowPassIndex) * g_kSHADOW_CB_ALIGNED_SIZE;
    memcpy(dst, &constants, sizeof(constants));
    g_ShadowConstantsSerial = g_FrameSerial;
    g_ShadowConstantsPassIndex = g_CurrentShadowPassIndex;
    g_ShadowConstantsTransmissionEnabled = TransmittanceShadows::HasCasters();
}

bool LightingResources::ShouldRenderShadowPass(UINT shadowIndex)
{
    if (!g_LightCacheValid)
    {
        RebuildLightCache();
    }
    if (shadowIndex >= g_ShadowRenderPassCount)
    {
        return false;
    }
    const ShadowRenderPass& pass = g_ShadowRenderPasses[shadowIndex];
    return !pass.VirtualPage || pass.NeedsRender;
}

bool LightingResources::ShouldDrawEntityInCurrentShadowPass(EntityID entity)
{
    if (!g_LightCacheValid)
    {
        RebuildLightCache();
    }
    if (g_ShadowCasterSubset != ShadowCasterSubset::All &&
        IsMovingShadowCaster(entity) != (g_ShadowCasterSubset == ShadowCasterSubset::Moving))
    {
        return false;
    }
    if (g_CurrentShadowPassIndex >= g_ShadowRenderPassCount)
    {
        return true;
    }
    const ShadowRenderPass& pass = g_ShadowRenderPasses[g_CurrentShadowPassIndex];
    return IsShadowCasterVisible(entity, pass.ViewProjection);
}

bool LightingResources::ShouldDrawEntityInCurrentShadowSubset(EntityID entity)
{
    if (!g_LightCacheValid)
    {
        RebuildLightCache();
    }
    return g_ShadowCasterSubset == ShadowCasterSubset::All ||
           IsMovingShadowCaster(entity) == (g_ShadowCasterSubset == ShadowCasterSubset::Moving);
}

bool LightingResources::GetCurrentShadowCullMatrix(XMMATRIX& transposedViewProjection)
{
    if (!g_LightCacheValid)
    {
        RebuildLightCache();
    }
    if (g_CurrentShadowPassIndex >= g_ShadowRenderPassCount)
    {
        return false;
    }
    transposedViewProjection = g_ShadowRenderPasses[g_CurrentShadowPassIndex].ViewProjection;
    return true;
}

bool LightingResources::GetShadowCasterSphere(EntityID entity, XMFLOAT4& sphere)
{
    if (!ComponentManager::HasComponent<TransformComponent>(entity))
    {
        return false;
    }
    const ShadowBoundsCache& bounds = GetShadowBounds(entity);
    if (!bounds.Caster)
    {
        return false;
    }
    sphere = {bounds.Center.x, bounds.Center.y, bounds.Center.z, bounds.Radius};
    return true;
}

void LightingResources::SetShadowCasterSubset(ShadowCasterSubset subset)
{
    g_ShadowCasterSubset = subset;
}

void LightingResources::SetStaticShadowCacheAvailable(bool available)
{
    if (g_StaticShadowCacheAvailable != available)
    {
        for (auto& pass : g_ShadowRenderPasses)
        {
            pass.StaticNeedsRender = true;
        }
        for (auto& level : g_VirtualShadowPageCache)
        {
            for (auto& row : level)
            {
                for (auto& page : row)
                {
                    page.StaticValid = false;
                }
            }
        }
    }
    g_StaticShadowCacheAvailable = available;
}

bool LightingResources::UseStaticShadowCache(UINT index)
{
    return g_StaticShadowCacheAvailable && index < g_ShadowRenderPassCount && g_ShadowRenderPasses[index].VirtualPage;
}

bool LightingResources::ShouldRenderStaticShadowPass(UINT index)
{
    return index < g_ShadowRenderPassCount && g_ShadowRenderPasses[index].StaticNeedsRender;
}

bool LightingResources::IsCurrentShadowPassVirtualPage()
{
    if (!g_LightCacheValid)
    {
        RebuildLightCache();
    }
    return g_CurrentShadowPassIndex < g_ShadowRenderPassCount &&
           g_ShadowRenderPasses[g_CurrentShadowPassIndex].VirtualPage;
}

UINT LightingResources::GetCurrentShadowLodBias()
{

    return 0;
}

bool LightingResources::IsVirtualShadowCacheHit()
{
    if (!g_LightCacheValid)
    {
        RebuildLightCache();
    }
    return g_VirtualShadowCacheHit;
}

bool LightingResources::GetShadowPassInfo(UINT shadowIndex, UINT& layer, D3D12_VIEWPORT& viewport, D3D12_RECT& scissor,
                                          bool& clearLayer)
{
    if (!g_LightCacheValid)
    {
        RebuildLightCache();
    }
    if (shadowIndex >= g_ShadowRenderPassCount)
    {
        return false;
    }
    const ShadowRenderPass& pass = g_ShadowRenderPasses[shadowIndex];
    layer = pass.Layer;
    viewport = {};
    viewport.TopLeftX = static_cast<float>(pass.X);
    viewport.TopLeftY = static_cast<float>(pass.Y);
    viewport.Width = static_cast<float>(pass.Width);
    viewport.Height = static_cast<float>(pass.Height);
    viewport.MinDepth = 0.0f;
    viewport.MaxDepth = 1.0f;
    scissor = {static_cast<LONG>(pass.X), static_cast<LONG>(pass.Y), static_cast<LONG>(pass.X + pass.Width),
               static_cast<LONG>(pass.Y + pass.Height)};
    clearLayer = pass.ClearLayer;
    return true;
}





