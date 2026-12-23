#include "pch.h"
#include "niagarascene.h"
#include "niagara.h"
#include "niagararenderer.h"
#include "science/matter/mattersettings.h"
#include "science/matter/mattersimulation.h"
#include "world.h"
#include "projectmanager.h"
#include "proceduralio.h"
#include "imguimanager.h"
#include "editorvisibility.h"
#include "camera.h"
#include "modelmanager.h"
#include "graphicsdevice.h"
#include "occlusionculling.h"
#include "scenepasses.h"
#include <cfloat>
#include <imgui.h>
#include <chrono>
#include <cmath>

struct NiagaraSceneInstance
{
    Niagara::System System;
    Niagara::Runtime Runtime;
    std::string AssetPath;
    std::string Error;
    std::filesystem::file_time_type WriteTime{};
    std::chrono::steady_clock::time_point NextFileCheck{};
    uint64_t PlaySession = 0;
    int LoopOverride = -1;
    bool Loaded = false;
    bool AssetLoop = true;
    bool ReloadRequested = false;
    bool Playing = true;
    bool WasPlaying = false;
    bool ShowBoundsGrid = true;
    int SpawnSurfaceModelId = -1;
    std::vector<Niagara::SpawnTriangle> SpawnSurface;
    std::vector<XMFLOAT3> BoneSpawnPoints;
};

namespace
{
    struct DepthReadback
    {
        ComPtr<ID3D12Resource> Buffer;
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT Layout{};
        Niagara::SceneDepthSnapshot Snapshot;
        UINT64 Size = 0, Fence = 0;
        EntityID Camera = g_kINVALID_ENTITY;
    };

    std::array<DepthReadback, 3> depthReadbacks;
    std::vector<float> depthPixels;
    Niagara::SceneDepthSnapshot sceneDepth;
    UINT64 depthFence = 0;
    EntityID depthCamera = g_kINVALID_ENTITY;

    const Niagara::SceneDepthSnapshot* UpdateDepthSnapshot(EntityID camera)
    {
        if (camera == g_kINVALID_ENTITY)
        {
            return nullptr;
        }
        const auto completed = GraphicsDevice::GetCompletedFence();
        const DepthReadback* newest = nullptr;
        for (const auto& slot : depthReadbacks)
        {
            if (slot.Fence > depthFence && slot.Fence <= completed && slot.Camera == camera &&
                (!newest || slot.Fence > newest->Fence))
            {
                newest = &slot;
            }
        }
        if (newest)
        {
            const auto stride = newest->Layout.Footprint.RowPitch / sizeof(float);
            const D3D12_RANGE range{0, static_cast<SIZE_T>(newest->Size)};
            void* mapped = nullptr;
            if (SUCCEEDED(newest->Buffer->Map(0, &range, &mapped)))
            {
                sceneDepth = newest->Snapshot;
                depthPixels.resize(size_t(sceneDepth.Width) * sceneDepth.Height);
                for (uint32_t row = 0; row < sceneDepth.Height; ++row)
                {
                    std::copy_n(static_cast<const float*>(mapped) + row * stride, sceneDepth.Width,
                                depthPixels.data() + size_t(row) * sceneDepth.Width);
                }
                const D3D12_RANGE noWrite{};
                newest->Buffer->Unmap(0, &noWrite);
                sceneDepth.Pixels = depthPixels.data();
                sceneDepth.RowStride = sceneDepth.Width;
                depthFence = newest->Fence;
                depthCamera = camera;
            }
        }

        D3D12_RESOURCE_STATES readState = OcclusionCulling::ReadState();
        const bool usePyramid = OcclusionCulling::HasCurrent();
        auto* source = usePyramid ? OcclusionCulling::GetCurrentResource()
                                  : ScenePasses::SceneDepthForReadback(readState);
        auto* device = GraphicsDevice::GetDevice();
        auto* commands = GraphicsDevice::GetCommandList();
        auto& slot = depthReadbacks[GraphicsDevice::GetFrameIndex() % depthReadbacks.size()];
        if (source && device && commands && slot.Fence <= completed)
        {
            const auto desc = source->GetDesc();
            if (desc.Format != DXGI_FORMAT_R32_FLOAT && desc.Format != DXGI_FORMAT_R32_TYPELESS &&
                desc.Format != DXGI_FORMAT_D32_FLOAT)
            {
                return depthCamera == camera && depthFence ? &sceneDepth : nullptr;
            }
            const UINT mip = usePyramid ? (std::min)(1u, UINT(desc.MipLevels - 1)) : 0;
            UINT64 bytes = 0;
            D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout{};
            device->GetCopyableFootprints(&desc, mip, 1, 0, &layout, nullptr, nullptr, &bytes);
            if (slot.Size < bytes)
            {
                const auto heap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_READBACK);
                const auto buffer = CD3DX12_RESOURCE_DESC::Buffer(bytes);
                ComPtr<ID3D12Resource> replacement;
                if (SUCCEEDED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer,
                                    D3D12FixBufferState(&heap, &buffer, D3D12_RESOURCE_STATE_COPY_DEST), nullptr, IID_PPV_ARGS(&replacement))))
                {
                    slot.Buffer = std::move(replacement);
                    slot.Size = bytes;
                }
            }
            if (slot.Buffer && slot.Size >= bytes)
            {
                XMMATRIX view, projection;
                Camera::GetCameraMatrices(camera, view, projection);
                const auto viewProjection = view * projection;
                XMStoreFloat4x4(&slot.Snapshot.ViewProjection, viewProjection);
                XMStoreFloat4x4(&slot.Snapshot.InverseViewProjection, XMMatrixInverse(nullptr, viewProjection));
                slot.Snapshot.Width = layout.Footprint.Width;
                slot.Snapshot.Height = layout.Footprint.Height;
                slot.Layout = layout;
                slot.Camera = camera;
                D3D12_RESOURCE_BARRIER transition = CD3DX12_RESOURCE_BARRIER::Transition(source, readState,
                                                                       D3D12_RESOURCE_STATE_COPY_SOURCE, mip);
                commands->ResourceBarrier(1, &transition);
                const CD3DX12_TEXTURE_COPY_LOCATION destination(slot.Buffer.Get(), layout);
                const CD3DX12_TEXTURE_COPY_LOCATION origin(source, mip);
                commands->CopyTextureRegion(&destination, 0, 0, 0, &origin, nullptr);
                std::swap(transition.Transition.StateBefore, transition.Transition.StateAfter);
                commands->ResourceBarrier(1, &transition);
                slot.Fence = GraphicsDevice::GetPendingSubmissionFence();
            }
        }
        const auto pending = GraphicsDevice::GetPendingSubmissionFence();
        return depthCamera == camera && depthFence && pending <= depthFence + 5 ? &sceneDepth : nullptr;
    }

    struct EffectBounds
    {
        XMFLOAT3 Min{FLT_MAX, FLT_MAX, FLT_MAX};
        XMFLOAT3 Max{-FLT_MAX, -FLT_MAX, -FLT_MAX};

        void Include(XMVECTOR point, float radius = 0)
        {
            XMFLOAT3 value;
            XMStoreFloat3(&value, point);
            if (!std::isfinite(value.x) || !std::isfinite(value.y) || !std::isfinite(value.z) || !std::isfinite(radius))
            {
                return;
            }
            Min = {(std::min)(Min.x, value.x - radius), (std::min)(Min.y, value.y - radius),
                   (std::min)(Min.z, value.z - radius)};
            Max = {(std::max)(Max.x, value.x + radius), (std::max)(Max.y, value.y + radius),
                   (std::max)(Max.z, value.z + radius)};
        }
    };

    XMVECTOR BoundsCorner(const EffectBounds& bounds, int corner)
    {
        return XMVectorSet(corner & 1 ? bounds.Max.x : bounds.Min.x, corner & 2 ? bounds.Max.y : bounds.Min.y,
                           corner & 4 ? bounds.Max.z : bounds.Min.z, 1);
    }

    // 標準モジュールの寿命・初速・加速度から保守的に推定し、実際の粒子で補う。
    // カスタムグラフによる任意の移動を将来まで保証する固定Boundsではない。
    EffectBounds CalculateBounds(const NiagaraSceneInstance& instance, FXMMATRIX world)
    {
        EffectBounds result;
        result.Include(XMVector3TransformCoord(XMVectorZero(), world), 0.1f);
        const float worldScale =
            (std::max)({XMVectorGetX(XMVector3Length(world.r[0])), XMVectorGetX(XMVector3Length(world.r[1])),
                        XMVectorGetX(XMVector3Length(world.r[2]))});
        const bool solo =
            std::any_of(instance.System.Emitters.begin(), instance.System.Emitters.end(), [](const auto& emitter) {
                return emitter.Enabled && emitter.Solo;
            });
        for (const auto& emitter : instance.System.Emitters)
        {
            if (!emitter.Enabled || (solo && !emitter.Solo))
            {
                continue;
            }
            float lifetime = 2.0f;
            float spawnRadius = 0.0f;
            float size = 0.1f;
            float sizeScale = 1.0f;
            std::array<float, 3> velocity{}, randomVelocity{}, acceleration{};
            for (const auto& module : emitter.Modules)
            {
                if (!module.Enabled)
                {
                    continue;
                }
                auto value = module.Value;
                if (!module.ParameterName.empty())
                {
                    for (const auto& parameter : instance.System.Parameters)
                    {
                        if (parameter.Name == module.ParameterName)
                        {
                            value = parameter.Value;
                            break;
                        }
                    }
                }
                if (module.Kind == Niagara::ModuleKind::Initialize)
                {
                    lifetime = module.Secondary[0];
                    size = module.Secondary[1];
                    spawnRadius = std::abs(module.Secondary[2]);
                }
                else if (module.Kind == Niagara::ModuleKind::ShapeLocation)
                {
                    spawnRadius += std::abs(value[0]) + std::abs(value[1]);
                    for (int axis = 0; axis < 3; ++axis)
                    {
                        randomVelocity[axis] += std::abs(module.Secondary[2]);
                    }
                }
                else if (module.Kind == Niagara::ModuleKind::WindForce)
                {
                    const float gust = 1.0f + std::abs(module.Secondary[0]);
                    for (int axis = 0; axis < 3; ++axis)
                    {
                        randomVelocity[axis] += std::abs(value[axis]) * gust;
                    }
                }
                else if (module.Kind == Niagara::ModuleKind::VelocityStretch)
                {
                    sizeScale = (std::max)(sizeScale, std::abs(value[1]));
                }
                else if (module.Kind == Niagara::ModuleKind::Velocity)
                {
                    for (int axis = 0; axis < 3; ++axis)
                    {
                        velocity[axis] = value[axis];
                        randomVelocity[axis] = std::abs(module.Secondary[axis]);
                    }
                }
                else if (module.Kind == Niagara::ModuleKind::ConeVelocity)
                {
                    const float speed = (std::max)(0.0f, value[3] + module.Secondary[1]);
                    for (int axis = 0; axis < 3; ++axis)
                    {
                        randomVelocity[axis] += speed;
                    }
                }
                else if (module.Kind == Niagara::ModuleKind::PointAttraction ||
                         module.Kind == Niagara::ModuleKind::VortexForce ||
                         module.Kind == Niagara::ModuleKind::RenderRadialWave)
                {
                    for (int axis = 0; axis < 3; ++axis)
                    {
                        acceleration[axis] += std::abs(value[3]);
                    }
                }
                else if (module.Kind == Niagara::ModuleKind::Gravity || module.Kind == Niagara::ModuleKind::Noise)
                {
                    for (int axis = 0; axis < 3; ++axis)
                    {
                        acceleration[axis] += std::abs(value[axis]);
                    }
                }
                else if (module.Kind == Niagara::ModuleKind::ScaleOverLife)
                {
                    sizeScale = (std::max)({sizeScale, std::abs(value[0]), std::abs(module.Secondary[0])});
                    for (const auto& key : module.Curve)
                    {
                        sizeScale = (std::max)(sizeScale, std::abs(key.Value[0]));
                    }
                }
            }
            std::array<float, 3> extent{};
            for (int axis = 0; axis < 3; ++axis)
            {
                extent[axis] = spawnRadius + (std::abs(velocity[axis]) + randomVelocity[axis]) * lifetime;
                if (emitter.LocalSpace)
                {
                    extent[axis] += acceleration[axis] * lifetime * lifetime * 0.5f;
                }
            }
            EffectBounds local;
            local.Min = {-extent[0], -extent[1], -extent[2]};
            local.Max = {extent[0], extent[1], extent[2]};
            EffectBounds emitterBounds;
            for (int corner = 0; corner < 8; ++corner)
            {
                emitterBounds.Include(XMVector3TransformCoord(BoundsCorner(local, corner), world),
                                      std::abs(size) * sizeScale * (emitter.LocalSpace ? worldScale : 1.0f));
            }
            if (!emitter.LocalSpace)
            {
                const XMVECTOR accelerationExtent = XMVectorSet(acceleration[0], acceleration[1], acceleration[2], 0);
                const auto displacement = XMVectorScale(accelerationExtent, lifetime * lifetime * 0.5f);
                XMStoreFloat3(&emitterBounds.Min, XMVectorSubtract(XMLoadFloat3(&emitterBounds.Min), displacement));
                XMStoreFloat3(&emitterBounds.Max, XMVectorAdd(XMLoadFloat3(&emitterBounds.Max), displacement));
            }
            result.Include(XMLoadFloat3(&emitterBounds.Min));
            result.Include(XMLoadFloat3(&emitterBounds.Max));
        }
        for (const auto& particle : instance.Runtime.Particles())
        {
            const auto emitter =
                std::find_if(instance.System.Emitters.begin(), instance.System.Emitters.end(), [&](const auto& item) {
                    return item.Id == particle.EmitterId;
                });
            if (emitter == instance.System.Emitters.end())
            {
                continue;
            }
            auto position = XMLoadFloat3(&particle.Position);
            if (emitter->LocalSpace)
            {
                position = XMVector3TransformCoord(position, world);
            }
            result.Include(position, std::abs(particle.Size) * particle.Stretch * (emitter->LocalSpace ? worldScale : 1.0f));
        }
        return result;
    }

    void DrawBoundsLine(ImDrawList* draw, XMVECTOR start, XMVECTOR end, FXMMATRIX viewProjection, ImVec2 origin,
                        ImVec2 size, ImU32 color, float thickness)
    {
        auto first = XMVector4Transform(start, viewProjection);
        auto second = XMVector4Transform(end, viewProjection);
        const XMVECTOR planes[] = {XMVectorSet(1, 0, 0, 1),  XMVectorSet(-1, 0, 0, 1), XMVectorSet(0, 1, 0, 1),
                                   XMVectorSet(0, -1, 0, 1), XMVectorSet(0, 0, 1, 0),  XMVectorSet(0, 0, -1, 1)};
        // 同次座標で視錐台をクリップし、カメラ近傍で線が反転するのを防ぐ。
        for (const auto& plane : planes)
        {
            const float a = XMVectorGetX(XMVector4Dot(first, plane));
            const float b = XMVectorGetX(XMVector4Dot(second, plane));
            if (a < 0 && b < 0)
            {
                return;
            }
            if ((a < 0) != (b < 0))
            {
                const auto intersection = XMVectorLerp(first, second, a / (a - b));
                if (a < 0)
                {
                    first = intersection;
                }
                else
                {
                    second = intersection;
                }
            }
        }
        if (XMVectorGetW(first) < 1e-5f || XMVectorGetW(second) < 1e-5f)
        {
            return;
        }
        const auto project = [&](XMVECTOR clip) {
            const float inverseW = 1.0f / XMVectorGetW(clip);
            return ImVec2(origin.x + (XMVectorGetX(clip) * inverseW * 0.5f + 0.5f) * size.x,
                          origin.y + (0.5f - XMVectorGetY(clip) * inverseW * 0.5f) * size.y);
        };
        draw->AddLine(project(first), project(second), color, thickness);
    }

    std::string PathText(const std::filesystem::path& path)
    {
        std::error_code error;
        const auto workingDirectory = std::filesystem::current_path(error);
        const auto relative = error ? path : std::filesystem::relative(path, workingDirectory, error);
        const auto text = (error || relative.empty() ? path : relative).lexically_normal().u8string();
        return std::string(text.begin(), text.end());
    }

    bool HasSpawnModule(const Niagara::System& system, Niagara::ModuleKind kind)
    {
        return std::any_of(system.Emitters.begin(), system.Emitters.end(), [kind](const Niagara::Emitter& emitter) {
            return emitter.Enabled && std::any_of(emitter.Modules.begin(), emitter.Modules.end(),
                [kind](const Niagara::Module& module) { return module.Enabled && module.Kind == kind; });
        });
    }

    void RefreshSpawnLocations(EntityID entity, NiagaraSceneInstance& instance)
    {
        int staticModel = -1;
        if (HasSpawnModule(instance.System, Niagara::ModuleKind::StaticMeshLocation) &&
            ComponentManager::HasComponent<StaticModelComponent>(entity))
        {
            staticModel = ComponentManager::GetComponentUnchecked<StaticModelComponent>(entity).ModelId;
        }
        if (staticModel != instance.SpawnSurfaceModelId)
        {
            instance.SpawnSurface.clear();
            instance.SpawnSurfaceModelId = -1;
            if (const auto* model = staticModel >= 0 ? ModelManager::GetStaticModel(staticModel) : nullptr)
            {
                instance.SpawnSurfaceModelId = staticModel;
                float cumulativeArea = 0;
                for (UINT meshIndex = 0; meshIndex < model->GetMeshCount(); ++meshIndex)
                {
                    const auto& mesh = model->GetMeshData(meshIndex);
                    for (size_t i = 0; i + 2 < mesh.CpuIndices.size(); i += 3)
                    {
                        const auto a = mesh.CpuIndices[i], b = mesh.CpuIndices[i + 1], c = mesh.CpuIndices[i + 2];
                        if (a >= mesh.CpuVertices.size() || b >= mesh.CpuVertices.size() || c >= mesh.CpuVertices.size())
                        {
                            continue;
                        }
                        const auto& p0 = mesh.CpuVertices[a].Position;
                        const auto& p1 = mesh.CpuVertices[b].Position;
                        const auto& p2 = mesh.CpuVertices[c].Position;
                        const auto edgeA = XMLoadFloat3(&p1) - XMLoadFloat3(&p0);
                        const auto edgeB = XMLoadFloat3(&p2) - XMLoadFloat3(&p0);
                        const float area = XMVectorGetX(XMVector3Length(XMVector3Cross(edgeA, edgeB))) * 0.5f;
                        if (std::isfinite(area) && area > 1e-10f)
                        {
                            cumulativeArea += area;
                            instance.SpawnSurface.push_back({p0, p1, p2, cumulativeArea});
                        }
                    }
                }
            }
        }
        instance.Runtime.SetStaticSpawnSurface(&instance.SpawnSurface);

        instance.BoneSpawnPoints.clear();
        if (HasSpawnModule(instance.System, Niagara::ModuleKind::SkeletalMeshLocation) &&
            ComponentManager::HasComponent<AnimationModelComponent>(entity))
        {
            const auto& component = ComponentManager::GetComponentUnchecked<AnimationModelComponent>(entity);
            if (auto* model = component.ModelId >= 0 ? ModelManager::GetAnimModel(component.ModelId) : nullptr)
            {
                for (const auto& bone : model->GetBoneNames())
                {
                    XMFLOAT4X4 pose{};
                    if (model->GetBoneGlobalTransform(bone, pose))
                    {
                        instance.BoneSpawnPoints.push_back({pose._41, pose._42, pose._43});
                    }
                }
            }
        }
        instance.Runtime.SetSkeletalSpawnPoints(&instance.BoneSpawnPoints);
    }

    void Restart(NiagaraComponent& component)
    {
        auto& instance = *component.Instance;
        if (instance.Loaded)
        {
            instance.Runtime.Reset(instance.System);
        }
        instance.Playing = component.AutoPlay;
    }

    NiagaraSceneInstance& Prepare(NiagaraComponent& component)
    {
        if (!component.Instance)
        {
            component.Instance = std::make_shared<NiagaraSceneInstance>();
            component.Instance->Playing = component.AutoPlay;
        }
        auto& instance = *component.Instance;
        const auto now = std::chrono::steady_clock::now();
        const bool assetChanged = instance.AssetPath != component.AssetPath;
        if (instance.LoopOverride != component.LoopOverride)
        {
            instance.LoopOverride = component.LoopOverride;
            instance.System.Loop = component.LoopOverride < 0 ? instance.AssetLoop : component.LoopOverride == 1;
            Restart(component);
        }
        if (assetChanged || instance.ReloadRequested || now >= instance.NextFileCheck)
        {
            instance.NextFileCheck = now + std::chrono::seconds(1);
            std::error_code error;
            const auto path = std::filesystem::u8path(component.AssetPath);
            const auto writeTime = std::filesystem::last_write_time(path, error);
            if (assetChanged || instance.ReloadRequested || writeTime != instance.WriteTime ||
                (!instance.Loaded && instance.Error.empty()))
            {
                instance.ReloadRequested = false;
                instance.AssetPath = component.AssetPath;
                instance.LoopOverride = component.LoopOverride;
                instance.WriteTime = writeTime;
                Niagara::System system;
                std::string diagnostic;
                if (Niagara::Load(path, system, diagnostic))
                {
                    instance.AssetLoop = system.Loop;
                    if (component.LoopOverride >= 0)
                    {
                        system.Loop = component.LoopOverride == 1;
                    }
                    instance.System = std::move(system);
                    instance.Loaded = true;
                    instance.Error.clear();
                    Restart(component);
                }
                else
                {
                    instance.Error = diagnostic;
                    // A broken replacement keeps the last valid program for the same asset.
                    if (assetChanged)
                    {
                        instance.Loaded = false;
                    }
                }
            }
        }
        return instance;
    }
}

EntityID NiagaraScene::Create(const std::filesystem::path& path, std::string& error)
{
    Niagara::System system;
    if (!Niagara::Load(path, system, error))
    {
        return g_kINVALID_ENTITY;
    }
    Entity entity = World::CreateEntity();
    if (!entity.IsValid())
    {
        error = "Cannot create an effect: the scene entity limit was reached.";
        return g_kINVALID_ENTITY;
    }
    entity.Add<NameComponent>().Add<TransformComponent>().Add<NiagaraComponent>();
    entity.SetName(system.Name + " " + std::to_string(entity.GetID()));
    auto& transform = entity.Get<TransformComponent>();
    XMStoreFloat4x4(&transform.WorldMatrix, XMMatrixIdentity());
    auto& component = entity.Get<NiagaraComponent>();
    component.AssetPath = PathText(path.lexically_normal());
    component.Instance = std::make_shared<NiagaraSceneInstance>();
    auto& instance = *component.Instance;
    instance.AssetPath = component.AssetPath;
    instance.AssetLoop = system.Loop;
    instance.System = std::move(system);
    instance.Loaded = true;
    std::error_code fileError;
    instance.WriteTime = std::filesystem::last_write_time(path, fileError);
    instance.NextFileCheck = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    Restart(component);
    error.clear();
    return entity.GetID();
}

bool NiagaraScene::SetUserFloat(EntityID entity, const std::string& name, float value)
{
    if (!Registry::IsAlive(entity) || !ComponentManager::HasComponent<NiagaraComponent>(entity))
    {
        return false;
    }
    auto& component = ComponentManager::GetComponentUnchecked<NiagaraComponent>(entity);
    return component.Instance && component.Instance->Loaded && component.Instance->Runtime.SetUserFloat(name, value);
}

void NiagaraScene::Update()
{
    const bool playing = ProjectManager::IsPlaying();
    const uint64_t session = ProjectManager::GetPlaySession();
    const float delta = World::GetDeltaTime();
    const EntityID camera = Camera::GetCameraEntity();
    const bool hasCamera = camera != g_kINVALID_ENTITY && Registry::IsAlive(camera) &&
                           ComponentManager::HasComponent<TransformComponent>(camera);
    XMFLOAT3 cameraPosition{};
    if (hasCamera)
    {
        const auto& matrix = ComponentManager::GetComponentUnchecked<TransformComponent>(camera).WorldMatrix;
        cameraPosition = {matrix._41, matrix._42, matrix._43};
    }
    const Niagara::SceneDepthSnapshot* depth = nullptr;
    bool sampledDepth = false;
    ComponentManager::ForEach<NiagaraComponent, TransformComponent>(
        [&](EntityID entity, NiagaraComponent& component, TransformComponent& transform) {
            auto& instance = Prepare(component);
            if (instance.PlaySession != session || instance.WasPlaying != playing)
            {
                instance.PlaySession = session;
                instance.WasPlaying = playing;
                Restart(component);
            }
            instance.Runtime.SetTransform(transform.WorldMatrix);
            instance.Runtime.SetCameraPosition(hasCamera ? &cameraPosition : nullptr);
            if (!instance.Loaded || !component.Enabled || ProjectManager::IsPaused())
            {
                return;
            }
            if (!playing && !component.PreviewInEditor)
            {
                return;
            }
            if (HasSpawnModule(instance.System, Niagara::ModuleKind::SceneDepthCollision))
            {
                if (!sampledDepth)
                {
                    depth = UpdateDepthSnapshot(camera);
                    sampledDepth = true;
                }
                instance.Runtime.SetSceneDepth(depth);
            }
            else
            {
                instance.Runtime.SetSceneDepth(nullptr);
            }
            RefreshSpawnLocations(entity, instance);
            if (HasSpawnModule(instance.System, Niagara::ModuleKind::MatterSpawnRate))
            {
                const auto* sample = Science::MatterSimulation::Sample(entity);
                constexpr auto liquid = static_cast<size_t>(Science::MatterState::Liquid);
                instance.Runtime.SetMatterInput(
                    sample ? Niagara::MatterSpawn::FromValues(sample->TemperatureK, sample->HeatFlowW,
                                                              sample->ReactionRateMolPerS, sample->MassKg,
                                                              sample->PhaseMassKg[liquid])
                           : Niagara::MatterSpawn::Input{});
            }
            if (instance.Runtime.Seeking())
            {
                instance.Runtime.UpdateSeek();
            }
            else if (instance.Playing && std::isfinite(delta) && delta > 0.0f)
            {
                const float rate =
                    std::isfinite(component.PlaybackRate) ? std::clamp(component.PlaybackRate, 0.0f, 16.0f) : 1.0f;
                instance.Runtime.Advance(delta * rate);
            }
        });
}

bool NiagaraScene::HasDrawableParticles()
{
    bool hasParticles = false;
    ComponentManager::ForEach<NiagaraComponent, TransformComponent>(
        [&hasParticles](EntityID entity, NiagaraComponent& component, TransformComponent&) {
            if (hasParticles)
            {
                return;
            }
            if (!EditorVisibility::IsHidden(entity) && component.Enabled && component.Instance &&
                component.Instance->Loaded && !component.Instance->Runtime.Particles().empty())
            {
                hasParticles = true;
            }
        });
    return hasParticles;
}

void NiagaraScene::Draw()
{
    ComponentManager::ForEach<NiagaraComponent, TransformComponent>(
        [](EntityID entity, NiagaraComponent& component, TransformComponent& transform) {
            if (!EditorVisibility::IsHidden(entity) && component.Enabled && component.Instance &&
                component.Instance->Loaded)
            {
                const auto& instance = *component.Instance;
                NiagaraRenderer::DrawScene(instance.System, instance.Runtime.Particles(),
                                           XMLoadFloat4x4(&transform.WorldMatrix));
            }
        });
}

void NiagaraScene::DrawBoundsGrid(ImDrawList* draw, ImVec2 origin, ImVec2 size, EntityID selected)
{
    if (!draw || size.x <= 0 || size.y <= 0 || ProjectManager::IsPlaying() ||
        !ComponentManager::HasComponent<NiagaraComponent>(selected) ||
        !ComponentManager::HasComponent<TransformComponent>(selected) || EditorVisibility::IsHidden(selected))
    {
        return;
    }
    auto& component = ComponentManager::GetComponentUnchecked<NiagaraComponent>(selected);
    const auto& instance = Prepare(component);
    if (!instance.Loaded || !instance.ShowBoundsGrid)
    {
        return;
    }
    const auto& transform = ComponentManager::GetComponentUnchecked<TransformComponent>(selected);
    const auto bounds = CalculateBounds(instance, XMLoadFloat4x4(&transform.WorldMatrix));
    XMMATRIX view, projection;
    Camera::GetCameraMatrices(Camera::GetCameraEntity(), view, projection);
    const auto viewProjection = view * projection;
    const ImU32 edgeColor = IM_COL32(242, 176, 67, 235);
    const ImU32 gridColor = IM_COL32(242, 176, 67, 75);
    draw->PushClipRect(origin, {origin.x + size.x, origin.y + size.y}, true);
    for (int axis = 0; axis < 3; ++axis)
    {
        const int axisBit = 1 << axis;
        const int sideBit = 1 << ((axis + 1) % 3);
        const int otherBit = 1 << ((axis + 2) % 3);
        for (int corner = 0; corner < 8; ++corner)
        {
            if (!(corner & axisBit))
            {
                DrawBoundsLine(draw, BoundsCorner(bounds, corner), BoundsCorner(bounds, corner | axisBit),
                               viewProjection, origin, size, edgeColor, 1.5f);
            }
        }
        for (int division = 1; division < 5; ++division)
        {
            const float fraction = division / 5.0f;
            for (int face = 0; face < 2; ++face)
            {
                const int corner = face ? otherBit : 0;
                const auto start =
                    XMVectorLerp(BoundsCorner(bounds, corner), BoundsCorner(bounds, corner | axisBit), fraction);
                const auto end = XMVectorLerp(BoundsCorner(bounds, corner | sideBit),
                                              BoundsCorner(bounds, corner | sideBit | axisBit), fraction);
                DrawBoundsLine(draw, start, end, viewProjection, origin, size, gridColor, 1.0f);
                const auto crossStart =
                    XMVectorLerp(BoundsCorner(bounds, corner), BoundsCorner(bounds, corner | sideBit), fraction);
                const auto crossEnd = XMVectorLerp(BoundsCorner(bounds, corner | axisBit),
                                                   BoundsCorner(bounds, corner | axisBit | sideBit), fraction);
                DrawBoundsLine(draw, crossStart, crossEnd, viewProjection, origin, size, gridColor, 1.0f);
            }
        }
    }
    draw->PopClipRect();
}

void NiagaraScene::Shutdown()
{
    depthReadbacks = {};
    depthPixels.clear();
    sceneDepth = {};
    depthFence = 0;
    depthCamera = g_kINVALID_ENTITY;
    ComponentManager::ForEachComponent<NiagaraComponent>([](EntityID, NiagaraComponent& component) {
        component.Instance.reset();
    });
}

bool NiagaraScene::DrawInspector(EntityID entity)
{
    if (!ComponentManager::HasComponent<NiagaraComponent>(entity))
    {
        return false;
    }
    auto& component = ComponentManager::GetComponentUnchecked<NiagaraComponent>(entity);
    ImGui::SeparatorText("Niagara");
    ImGui::TextWrapped("Asset: %s", component.AssetPath.c_str());
    if (ImGui::Button("Open in Niagara Editor"))
    {
        ImGuiManager::ShowNiagaraAsset(std::filesystem::u8path(component.AssetPath));
    }
    ImGui::SameLine();
    bool changed = false;
    if (ImGui::Button("Choose effect##NiagaraAsset"))
    {
        std::filesystem::path path;
        if (ProceduralIO::OpenFileDialog(L"Niagara (*.naiagara)\0*.naiagara\0", path))
        {
            component.AssetPath = PathText(path.lexically_normal());
            component.Instance.reset();
            changed = true;
        }
    }
    changed |= ImGui::Checkbox("Enabled##Niagara", &component.Enabled);
    changed |= ImGui::Checkbox("Auto play##Niagara", &component.AutoPlay);
    changed |= ImGui::Checkbox("Preview in editor##Niagara", &component.PreviewInEditor);
    changed |= ImGui::DragFloat("Playback rate##Niagara", &component.PlaybackRate, 0.01f, 0.0f, 16.0f);
    const char* loopModes[] = {"Follow asset", "Once", "Loop"};
    int loop = component.LoopOverride + 1;
    if (ImGui::Combo("Loop##Niagara", &loop, loopModes, IM_ARRAYSIZE(loopModes)))
    {
        component.LoopOverride = loop - 1;
        changed = true;
    }
    auto& instance = Prepare(component);
    ImGui::Checkbox("範囲グリッド##NiagaraBounds", &instance.ShowBoundsGrid);
    if (ImGui::IsItemHovered())
    {
        ImGui::SetTooltip(
            "選択中に標準モジュールの推定範囲と現在の粒子を囲みます。\nカスタムグラフの将来の移動範囲は含まない場合があります。");
    }
    if (ImGui::Button(instance.Playing ? "Pause##NiagaraInstance" : "Play##NiagaraInstance"))
    {
        instance.Playing = !instance.Playing;
    }
    ImGui::SameLine();
    if (ImGui::Button("Restart##NiagaraInstance"))
    {
        Restart(component);
        instance.Playing = true;
    }
    ImGui::SameLine();
    if (ImGui::Button("Reload##NiagaraInstance"))
    {
        instance.ReloadRequested = true;
    }
    if (instance.Loaded && HasSpawnModule(instance.System, Niagara::ModuleKind::MatterSpawnRate) &&
        !Science::MatterSimulation::Sample(entity))
    {
        ImGui::TextWrapped("Matter Spawn Rate: no NaturalScience sample on this object. Emitting 0/s.");
    }
    ImGui::Text("Time: %.2f s | Particles: %zu", instance.Runtime.Time(), instance.Runtime.Particles().size());
    if (!instance.Error.empty())
    {
        ImGui::TextWrapped("%s", instance.Error.c_str());
    }
    if (!instance.Runtime.Diagnostic().empty())
    {
        ImGui::TextWrapped("%s", instance.Runtime.Diagnostic().c_str());
    }
    return changed;
}

