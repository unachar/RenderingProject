#include "pch.h"
#include "projectmanager.h"
#include "proceduralscene.h"
#include "modelmanager.h"
#include "world.h"
#include "animator.h"
#include "camera.h"
#include "timelinesystem.h"
#include "scriptsystem.h"
#include "gpuscene/gpuscenechanges.h"

void ProjectManager::Init()
{
    s_State = ProjectPlayState::Edit;
    s_RuntimeSnapshots.clear();
    s_PlaySession = 0;
}

void ProjectManager::Uninit()
{
    s_RuntimeSnapshots.clear();
    s_State = ProjectPlayState::Edit;
}

void ProjectManager::CaptureRuntimeState()
{
    s_EditorDayNight = DayNightCycle::GetSettings();
    s_EditorFog = LocalHeightFog::GetVolumes();
    s_RuntimeSnapshots.clear();
    const auto& entities = Registry::GetEntities();
    for (EntityID entity = 0; entity < static_cast<EntityID>(entities.size()); ++entity)
    {
        if (!entities[entity].IsAlive || ComponentManager::HasComponent<TerrainChunkComponent>(entity))
        {
            continue;
        }

        RuntimeSnapshot snapshot{};
        snapshot.Owner = Registry::GetEntityRef(entity);
        snapshot.HasTransform = ComponentManager::HasComponent<TransformComponent>(entity);
        if (snapshot.HasTransform)
        {
            snapshot.Transform = ComponentManager::GetComponentUnchecked<TransformComponent>(entity);
        }
        snapshot.HasAnimation = ComponentManager::HasComponent<AnimationModelComponent>(entity);
        if (snapshot.HasAnimation)
        {
            snapshot.Animation = ComponentManager::GetComponentUnchecked<AnimationModelComponent>(entity);
        }
        snapshot.HasCamera = ComponentManager::HasComponent<CameraComponent>(entity);
        if (snapshot.HasCamera)
        {
            snapshot.Camera = ComponentManager::GetComponentUnchecked<CameraComponent>(entity);
        }
        snapshot.HasPostProcess = ComponentManager::HasComponent<PostProcessComponent>(entity);
        if (snapshot.HasPostProcess)
        {
            snapshot.PostProcess = ComponentManager::GetComponentUnchecked<PostProcessComponent>(entity);
        }
        snapshot.HasTimeline = ComponentManager::HasComponent<TimelineComponent>(entity);
        if (snapshot.HasTimeline)
        {
            snapshot.Timeline = ComponentManager::GetComponentUnchecked<TimelineComponent>(entity);
        }
        snapshot.HasProceduralMotion = ComponentManager::HasComponent<ProceduralMotionComponent>(entity);
        if (snapshot.HasProceduralMotion)
        {
            snapshot.ProceduralMotion = ComponentManager::GetComponentUnchecked<ProceduralMotionComponent>(entity);
        }
        snapshot.HasLight = ComponentManager::HasComponent<LightComponent>(entity);
        if (snapshot.HasLight)
        {
            snapshot.Light = ComponentManager::GetComponentUnchecked<LightComponent>(entity);
        }
        snapshot.HasMaterial = ComponentManager::HasComponent<MaterialComponent>(entity);
        if (snapshot.HasMaterial)
        {
            snapshot.Material = ComponentManager::GetComponentUnchecked<MaterialComponent>(entity);
        }
        s_RuntimeSnapshots.push_back(move(snapshot));
    }
}

void ProjectManager::RestoreRuntimeState()
{
    DayNightCycle::GetSettings() = s_EditorDayNight;
    LocalHeightFog::GetMutableVolumes() = s_EditorFog;
    for (const RuntimeSnapshot& snapshot : s_RuntimeSnapshots)
    {
        // A script can destroy an entity during Play, returning its ID to the free list.
        if (!Registry::IsCurrent(snapshot.Owner))
        {
            continue;
        }
        const EntityID entity = snapshot.Owner.Id;
        if (snapshot.HasTransform && ComponentManager::HasComponent<TransformComponent>(entity))
        {
            auto restored = snapshot.Transform;
            restored.IsDirty = true;
            ComponentManager::GetComponentUnchecked<TransformComponent>(entity) = restored;
        }
        if (snapshot.HasProceduralMotion && ComponentManager::HasComponent<ProceduralMotionComponent>(entity))
        {
            ComponentManager::GetComponentUnchecked<ProceduralMotionComponent>(entity) =
                snapshot.ProceduralMotion;
        }
        else if (!snapshot.HasProceduralMotion &&
                 ComponentManager::HasComponent<ProceduralMotionComponent>(entity))
        {
            ComponentManager::RemoveComponent(entity, ComponentType::PROCEDURAL_MOTION);
        }
        if (snapshot.HasLight && ComponentManager::HasComponent<LightComponent>(entity))
        {
            ComponentManager::GetComponentUnchecked<LightComponent>(entity) = snapshot.Light;
        }
        if (snapshot.HasMaterial && ComponentManager::HasComponent<MaterialComponent>(entity))
        {
            ComponentManager::GetComponentUnchecked<MaterialComponent>(entity) = snapshot.Material;
            GpuSceneChanges::Notify(entity, GpuSceneDirtyFlags::Material);
        }
        if (snapshot.HasAnimation && ComponentManager::HasComponent<AnimationModelComponent>(entity))
        {
            ComponentManager::GetComponentUnchecked<AnimationModelComponent>(entity) = snapshot.Animation;
            AnimationModelResource* model = ModelManager::GetAnimModel(snapshot.Animation.ModelId);
            if (!model)
            {
                continue;
            }

            model->InvalidateAnimationPoseCache();
            if (!snapshot.Animation.ActiveAnimationLayers.empty())
            {
                model->UpdateBoneMatrices(snapshot.Animation.ActiveAnimationLayers);
            }
            else if (!snapshot.Animation.CurrentAnimation.empty())
            {
                const string* nextAnimationSelection = nullptr;
                if (snapshot.Animation.NextAnimation.empty())
                {
                    nextAnimationSelection = &(snapshot.Animation.CurrentAnimation);
                }
                else
                {
                    nextAnimationSelection = &(snapshot.Animation.NextAnimation);
                }
                const string& nextAnimation = *nextAnimationSelection;
                float nextTime;
                if (snapshot.Animation.NextAnimation.empty())
                {
                    nextTime = snapshot.Animation.CurrentTime;
                }
                else
                {
                    nextTime = snapshot.Animation.NextTime;
                }
                model->UpdateBoneMatrices(snapshot.Animation.CurrentAnimation.c_str(), snapshot.Animation.CurrentTime,
                                          nextAnimation.c_str(), nextTime, snapshot.Animation.BlendRate);
            }
            else
            {
                model->ResetBoneMatricesToBindPose();
            }
        }
        if (snapshot.HasCamera && ComponentManager::HasComponent<CameraComponent>(entity))
        {
            ComponentManager::GetComponentUnchecked<CameraComponent>(entity) = snapshot.Camera;
        }
        if (snapshot.HasPostProcess && ComponentManager::HasComponent<PostProcessComponent>(entity))
        {
            ComponentManager::GetComponentUnchecked<PostProcessComponent>(entity) = snapshot.PostProcess;
        }
        if (snapshot.HasTimeline && ComponentManager::HasComponent<TimelineComponent>(entity))
        {
            ComponentManager::GetComponentUnchecked<TimelineComponent>(entity) = snapshot.Timeline;
        }
    }
    s_RuntimeSnapshots.clear();
}

void ProjectManager::Play()
{
    if (s_State != ProjectPlayState::Edit)
    {
        return;
    }
    // ImGui can enter Play after the procedural tick but before drawing the scene.
    ProceduralScene::SetPlanetPreviewEnabled(false);
    CaptureRuntimeState();
    s_Simulating = false;
    s_Ejected = false;
    ++s_PlaySession;
    if (s_PlaySession == 0)
    {
        s_PlaySession = 1;
    }
    s_State = ProjectPlayState::Playing;
    ScriptSystem::OnBeginPlay();
    const EntityID gameCamera = Camera::GetGameCameraEntity();
    if (ComponentManager::HasComponent<CameraComponent>(gameCamera) &&
        ComponentManager::HasComponent<TransformComponent>(gameCamera))
    {
        auto& camera = ComponentManager::GetComponentUnchecked<CameraComponent>(gameCamera);
        if (camera.Animation.PlayOnStart && !camera.Animation.Path.empty() && Animator::Play(camera))
        {
            auto& transform = ComponentManager::GetComponentUnchecked<TransformComponent>(gameCamera);
            Animator::Update(camera, transform, 0.0f);
        }
    }
}

void ProjectManager::Stop()
{
    TimeLineSystem::SuspendAudio(true);
    if (s_State == ProjectPlayState::Edit)
    {
        return;
    }
    ScriptSystem::OnStopPlay();
    if (s_BeforeRestore)
    {
        s_BeforeRestore();
    }
    RestoreRuntimeState();
    if (s_RestoreMainCameraPending)
    {
        // PlayWithCamera で切り替えたメインゲームカメラを戻す（InputComponent の有効状態も戻る）
        s_RestoreMainCameraPending = false;
        if (Registry::IsCurrent(s_RestoreMainCamera))
        {
            Camera::SetMainGameCamera(s_RestoreMainCamera.Id);
        }
        s_RestoreMainCamera = {};
    }
    Camera::NotifyCut();
    s_State = ProjectPlayState::Edit;
    s_Simulating = false;
    s_Ejected = false;
    if (s_AfterRestore)
    {
        s_AfterRestore();
    }
}

void ProjectManager::Simulate()
{
    if (s_State != ProjectPlayState::Edit)
    {
        return;
    }
    Play();
    s_Simulating = true;
    Camera::NotifyCut();
}

void ProjectManager::ToggleEject()
{
    if (s_State == ProjectPlayState::Edit || s_Simulating)
    {
        return;
    }
    s_Ejected = !s_Ejected;
    Camera::NotifyCut();
}

void ProjectManager::PlayFromEditorView()
{
    if (s_State != ProjectPlayState::Edit)
    {
        return;
    }
    const EntityID editorCamera = Camera::GetEditorCameraEntity();
    const bool hasEditorView = ComponentManager::HasComponent<TransformComponent>(editorCamera);
    const TransformComponent editorTransform =
        hasEditorView ? ComponentManager::GetComponentUnchecked<TransformComponent>(editorCamera) : TransformComponent{};
    Play(); // ここでカメラの状態を記録するので、下で動かしても停止で元に戻る
    const EntityID gameCamera = Camera::GetGameCameraEntity();
    if (!hasEditorView || gameCamera == g_kINVALID_ENTITY || gameCamera == editorCamera ||
        !ComponentManager::HasComponent<TransformComponent>(gameCamera) ||
        !ComponentManager::HasComponent<CameraComponent>(gameCamera))
    {
        return; // ゲームカメラが無い：通常の再生
    }
    auto& transform = ComponentManager::GetComponentUnchecked<TransformComponent>(gameCamera);
    auto& camera = ComponentManager::GetComponentUnchecked<CameraComponent>(gameCamera);
    if (camera.Animation.IsActive)
    {
        return; // カメラアニメーションで動くカメラは、その位置を優先する
    }
    transform.Position = editorTransform.Position;
    transform.Rotation = editorTransform.Rotation;
    transform.IsDirty = true;
    const XMMATRIX rotation = XMMatrixRotationRollPitchYaw(transform.Rotation.x, transform.Rotation.y, 0.0f);
    const XMVECTOR forward = XMVector3TransformNormal(XMVectorSet(0, 0, 1, 0), rotation);
    XMStoreFloat3(&camera.Target, XMVectorAdd(XMLoadFloat3(&transform.Position), forward));
    Camera::NotifyCut();
}

void ProjectManager::PlayWithCamera(EntityID cameraEntity)
{
    if (s_State != ProjectPlayState::Edit || !Registry::IsAlive(cameraEntity) ||
        !ComponentManager::HasComponent<CameraComponent>(cameraEntity) ||
        cameraEntity == Camera::GetEditorCameraEntity())
    {
        return;
    }
    s_RestoreMainCamera = Registry::GetEntityRef(Camera::GetGameCameraEntity());
    s_RestoreMainCameraPending = true;
    Play(); // CameraComponent（IsGameCamera / IsMainGameCamera）はここで記録され、停止で戻る
    Camera::SetMainGameCamera(cameraEntity);
    Camera::NotifyCut();
}

void ProjectManager::TogglePlay()
{
    if (s_State == ProjectPlayState::Edit)
    {
        Play();
    }
    else
    {
        Stop();
    }
}

void ProjectManager::TogglePause()
{
    if (s_State == ProjectPlayState::Playing)
    {
        TimeLineSystem::SuspendAudio();
        s_State = ProjectPlayState::Paused;
    }
    else if (s_State == ProjectPlayState::Paused)
    {
        s_State = ProjectPlayState::Playing;
    }
}

