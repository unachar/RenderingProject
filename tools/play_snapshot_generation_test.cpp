// Standalone x64: build with Release includes and ecs.cpp, componentmanager.cpp,
// projectmanager.cpp, /O2 /Gy /Gw, user32.lib /OPT:REF /NODEFAULTLIB:DirectXTex.lib
// /NODEFAULTLIB:assimp-vc143-mt.lib.
// Use the real Play/Stop path. Don't start the renderer, timeline or UNA VM.
#include "pch.h"
#include "world.h"
#include "projectmanager.h"
#include "modelmanager.h"
#include "camera.h"
#include "animator.h"
#include "scriptsystem.h"
#include "timelinesystem.h"

namespace
{
    unsigned failures;
    std::string events;
    EntityID mainCamera = g_kINVALID_ENTITY;
    DayNightCycle::Settings environment;
    void Check(bool ok, const char* reason)
    {
        if (!ok)
        {
            std::fprintf(stderr, "FAIL: %s\n", reason);
            ++failures;
        }
    }

    template<class T> T& Get(EntityID entity)
    {
        return ComponentManager::GetComponentUnchecked<T>(entity);
    }

    void SetRuntimeState(EntityID entity, float marker)
    {
        Get<TransformComponent>(entity).Position.x = marker;
        Get<TransformComponent>(entity).IsDirty = false;
        Get<LightComponent>(entity).Intensity = marker;
        Get<MaterialComponent>(entity).EmissiveIntensity = marker;
        Get<CameraComponent>(entity).Priority = static_cast<int>(marker);
    }

    void AddComponents(EntityID entity, float marker)
    {
        Registry::AddComponent(entity, ComponentType::TRANSFORM, ComponentType::LIGHT,
                               ComponentType::MATERIAL, ComponentType::CAMERA);
        SetRuntimeState(entity, marker);
    }

    EntityID Add(float marker)
    {
        const auto entity = Registry::CreateEntity();
        if (entity == g_kINVALID_ENTITY)
            std::abort();
        AddComponents(entity, marker);
        return entity;
    }

    bool HasValues(EntityID entity, float marker)
    {
        return Get<TransformComponent>(entity).Position.x == marker &&
               Get<LightComponent>(entity).Intensity == marker &&
               Get<MaterialComponent>(entity).EmissiveIntensity == marker &&
               Get<CameraComponent>(entity).Priority == static_cast<int>(marker);
    }

    void BeforeRestore()
    {
        events += 'B';
        Check(ProjectManager::IsPlaying(), "before-restore hook play state");
    }
    void AfterRestore()
    {
        events += 'A';
        Check(!ProjectManager::IsPlaying(), "after-restore hook edit state");
    }
}

void World::UnregisterName(EntityID) {}
std::string Una::ApiCatalog::MakeDefaultScriptCode() { return {}; }
DayNightCycle::Settings& DayNightCycle::GetSettings() { return environment; }
EntityID Camera::GetGameCameraEntity() { return mainCamera; }
EntityID Camera::GetEditorCameraEntity() { return g_kINVALID_ENTITY; }
void Camera::NotifyCut() { events += 'C'; }
void Camera::SetMainGameCamera(EntityID entity)
{
    mainCamera = entity;
    events += 'M';
}
void TimeLineSystem::SuspendAudio(bool close) { if (close) events += 'T'; }
void ScriptSystem::OnBeginPlay() { events += 'P'; }
void ScriptSystem::OnStopPlay() { events += 'S'; }
bool Animator::Play(CameraComponent&, bool) { std::abort(); }
void Animator::Update(CameraComponent&, TransformComponent&, float) { std::abort(); }
AnimationModelResource* ModelManager::GetAnimModel(int) { std::abort(); }
void AnimationModelResource::InvalidateAnimationPoseCache() { std::abort(); }
void AnimationModelResource::UpdateBoneMatrices(const std::vector<AnimationPlaybackLayer>&) { std::abort(); }
void AnimationModelResource::UpdateBoneMatrices(const char*, float, const char*, float, float) { std::abort(); }
void AnimationModelResource::ResetBoneMatricesToBindPose() { std::abort(); }

int main()
{
    Registry::Init();
    ProjectManager::Init();
    ProjectManager::s_BeforeRestore = BeforeRestore;
    ProjectManager::s_AfterRestore = AfterRestore;
    const auto stable = Add(10);
    const auto recycled = Add(20);
    const auto restored = Add(30);
    const auto removed = Add(40);
    const auto terrain = Add(50);
    ComponentManager::AddComponent(terrain, ComponentTypeTraits<TerrainChunkComponent>::value());
    environment.Hours = 7;
    LocalHeightFog::Add();
    LocalHeightFog::GetMutableVolumes()[0].Density = 0.6f;
    const auto playSession = ProjectManager::GetPlaySession();
    ProjectManager::Play();
    Check(ProjectManager::GetPlaySession() != playSession, "play session did not start");

    SetRuntimeState(stable, 11);
    Registry::AddComponent(stable, ComponentType::PROCEDURAL_MOTION);
    SetRuntimeState(terrain, 51);
    Registry::DestroyEntity(recycled);
    Check(Add(21) == recycled, "expected FIFO reuse of deleted ID");
    Registry::AddComponent(recycled, ComponentType::PROCEDURAL_MOTION);
    Registry::DestroyEntity(restored);
    Check(Registry::RestoreEntity(restored), "explicit restore");
    AddComponents(restored, 31);
    Registry::DestroyEntity(removed);
    environment.Hours = 18;
    LocalHeightFog::Clear();
    GpuSceneChanges::Take();

    ProjectManager::TogglePause();
    Check(ProjectManager::IsPaused(), "fixture paused playback");
    ProjectManager::Stop();
    Check(events == "PTSBCA", "Play/Stop hooks and camera cut order");
    Check(HasValues(stable, 10) && Get<TransformComponent>(stable).IsDirty, "same lifetime restored");
    Check(!ComponentManager::HasComponent<ProceduralMotionComponent>(stable), "temporary motion not removed");
    Check(HasValues(recycled, 21) && !Get<TransformComponent>(recycled).IsDirty &&
              ComponentManager::HasComponent<ProceduralMotionComponent>(recycled), "recycled ID was rolled back");
    Check(HasValues(restored, 31), "explicit new-generation restore was rolled back");
    Check(HasValues(terrain, 51), "terrain chunks must be omitted from snapshots");
    Check(!Registry::IsAlive(removed), "deleted entity was implicitly resurrected");
    Check(environment.Hours == 7 && LocalHeightFog::GetVolumes().size() == 1 &&
              LocalHeightFog::GetVolumes()[0].Density == 0.6f, "editor environment restore");
    const auto changes = GpuSceneChanges::Take();
    Check(changes.Changed.size() == 1 && changes.Changed.front().first == stable, "stale GPU notifications");

    ProjectManager::Play();
    Registry::Init();
    Check(Add(100) == stable, "fixture should reuse ID after registry reset");
    GpuSceneChanges::Take();
    ProjectManager::Stop();
    Check(HasValues(stable, 100) && GpuSceneChanges::Take().Changed.empty(), "reset generation inherited old snapshot");
    // Play With Camera must restore the original camera only if it is still the same entity.
    Registry::Init();
    const auto previousCamera = Add(101);
    const auto playCamera = Add(102);
    mainCamera = previousCamera;
    ProjectManager::PlayWithCamera(playCamera);
    Check(mainCamera == playCamera, "used requested play camera");
    events.clear();
    ProjectManager::Stop();
    Check(mainCamera == previousCamera && events == "TSBMCA", "live previous camera not restored");

    ProjectManager::PlayWithCamera(playCamera);
    Registry::DestroyEntity(previousCamera);
    Check(Add(103) == previousCamera, "expected previous camera ID to be reused");
    events.clear();
    ProjectManager::Stop();
    Check(mainCamera == playCamera && events == "TSBCA", "reused camera ID wrongly rebound on stop");
    ProjectManager::Uninit();

    if (!failures)
        std::puts("Play/Stop snapshot identity regression passed");
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
