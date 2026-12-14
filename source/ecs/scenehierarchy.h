#pragma once
#include "componentmanager.h"
#include "hierarchytransforms.h"
#include "transformmath.h"
#include <cassert>
#include <cstring>

namespace SceneHierarchy
{
    inline bool HasTransform(EntityID entity)
    {
        return Registry::IsAlive(entity) && ComponentManager::HasComponent<TransformComponent>(entity);
    }

    inline EntityID Parent(EntityID entity)
    {
        if (!HasTransform(entity))
        {
            return g_kINVALID_ENTITY;
        }
        const EntityID parent = ComponentManager::GetComponentUnchecked<TransformComponent>(entity).Parent;
        if (!HasTransform(parent))
        {
            return g_kINVALID_ENTITY;
        }
        return parent;
    }

    inline std::vector<EntityID> Entities()
    {
        return ComponentManager::GetDenseEntities<TransformComponent>();
    }

    inline void ResetParentFrame(EntityID entity)
    {
        auto& transform = ComponentManager::GetComponentUnchecked<TransformComponent>(entity);
        const EntityID parent = Parent(entity);
        transform.HasParentWorld = parent != g_kINVALID_ENTITY;
        if (transform.HasParentWorld)
        {
            const auto& parentTransform = ComponentManager::GetComponentUnchecked<TransformComponent>(parent);
            DirectX::XMStoreFloat4x4(&transform.ParentWorldMatrix, TransformMath::World(parentTransform));
        }
    }

    inline bool SetParent(EntityID entity, EntityID parent)
    {
        if (!HasTransform(entity) || (parent != g_kINVALID_ENTITY && !HasTransform(parent)) ||
            !EntityHierarchy::CanReparent(entity, parent, Parent))
        {
            return false;
        }
        ComponentManager::GetComponentUnchecked<TransformComponent>(entity).Parent = parent;
        ResetParentFrame(entity);
        return true;
    }

    inline void NotifyTransformChange(EntityID entity)
    {
        GpuSceneChanges::Notify(entity, GpuSceneDirtyFlags::Transform | GpuSceneDirtyFlags::Bounds);
    }

    inline void Update()
    {
        // DenseEntities を直接渡し、毎フレームの vector コピーを省く。
        EntityHierarchy::UpdateTransforms(
            ComponentManager::GetDenseEntities<TransformComponent>(),
            [](EntityID entity) -> TransformComponent& {
                return ComponentManager::GetComponentUnchecked<TransformComponent>(entity);
            },
            Parent, NotifyTransformChange);
    }

    inline void UpdateRuntime()
    {
        const auto& entities = ComponentManager::GetDenseEntities<TransformComponent>();
        auto& transforms = ComponentStorage<TransformComponent>::DenseData();
        assert(transforms.size() == entities.size());
        // ComponentStorage appends and swap-removes these arrays together; no update callback mutates storage.
        EntityHierarchy::UpdateTransforms(
            entities,
            [](EntityID entity) -> TransformComponent& {
                return ComponentManager::GetComponentUnchecked<TransformComponent>(entity);
            },
            Parent, NotifyTransformChange,
            [&](size_t index) -> TransformComponent& {
                assert(index < entities.size() && Registry::IsAlive(entities[index]));
                assert(ComponentStorage<TransformComponent>::Contains(entities[index]));
                return transforms[index];
            },
            HasTransform);
    }
}
