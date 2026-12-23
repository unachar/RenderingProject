#pragma once
#include "ecs.h"
#ifdef UNA_EDITOR_STUB
#include "scripting/scriptcomponent.h"
#endif
#include <map>

enum class ComponentType { TRANSFORM, PHYSICS, LIGHT, MATERIAL, CAMERA, MOVE, ANIMATION_MODEL, NAME, SCRIPT };

struct TransformComponent
{
    DirectX::XMFLOAT3 Position{}, Rotation{}, Scale{1, 1, 1};
    EntityID Parent = g_kINVALID_ENTITY;
    bool IsDirty = false;
};
struct PhysicsComponent
{
    DirectX::XMFLOAT3 Velocity{}, AngularVelocity{};
    float Mass = 1, Friction = 0.5f, Restitution = 0, GravityFactor = 1;
    bool UsePhysics = false, UseGravity = true;
    uint32_t SettingsRevision = 0;
};
struct LightComponent
{
    DirectX::XMFLOAT4 Color{1, 1, 1, 1};
    DirectX::XMFLOAT3 Direction{0, -1, 0};
    float Intensity = 1, Range = 10, InnerAngle = 0, OuterAngle = 1;
    bool IsActive = true;
};
struct MaterialComponent
{
    DirectX::XMFLOAT4 BaseColor{1, 1, 1, 1};
    DirectX::XMFLOAT3 EmissiveColor{}, ToonOutlineColor{};
    float Metallic = 0, Roughness = 0.5f, Alpha = 1, EmissiveIntensity = 0, ToonOutlineWidth = 0;
    bool LiveSurfaceOverride = false;
};
struct CameraComponent
{
    DirectX::XMFLOAT3 Target{}, Up{0, 1, 0};
    float Fov = 1, NearClip = 0.1f, FarClip = 1000;
    int Priority = 0;
};
struct MoveComponent
{
    DirectX::XMFLOAT3 Direction{};
    float Speed = 1, RotationSpeed = 1;
    bool CanMove = true;
};
struct AnimationModelComponent
{
    std::string CurrentAnimation;
    float Speed = 1, CurrentTime = 0, BlendRate = 0;
    bool IsPlaying = false;
};

struct NameComponent
{
    std::string Name;
};

struct ComponentManager
{
    template <typename T> static std::map<EntityID, T>& Storage()
    {
        static std::map<EntityID, T> storage;
        return storage;
    }
    template <typename T> static bool HasComponent(EntityID entity) { return Storage<T>().contains(entity); }
    template <typename T> static T& GetComponentUnchecked(EntityID entity) { return Storage<T>()[entity]; }
    template <typename T> static std::vector<EntityID> GetDenseEntities()
    {
        std::vector<EntityID> entities;
        for (const auto& [id, component] : Storage<T>()) entities.push_back(id);
        return entities;
    }
    static void AddComponent(EntityID entity, ComponentType type)
    {
        switch (type)
        {
            case ComponentType::TRANSFORM: Storage<TransformComponent>()[entity]; break;
            case ComponentType::PHYSICS: Storage<PhysicsComponent>()[entity]; break;
            case ComponentType::LIGHT: Storage<LightComponent>()[entity]; break;
            case ComponentType::MATERIAL: Storage<MaterialComponent>()[entity]; break;
            case ComponentType::CAMERA: Storage<CameraComponent>()[entity]; break;
            case ComponentType::MOVE: Storage<MoveComponent>()[entity]; break;
            case ComponentType::ANIMATION_MODEL: Storage<AnimationModelComponent>()[entity]; break;
            case ComponentType::SCRIPT:
#ifdef UNA_EDITOR_STUB
                Storage<ScriptComponent>()[entity];
#endif
                break;
            default: break;
        }
    }
};

template <typename T> Entity& Entity::Add()
{
    ComponentManager::Storage<T>()[m_Id];
    return *this;
}
