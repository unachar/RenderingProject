#pragma once
#include "componentmanager.h"
namespace SceneHierarchy
{
    inline EntityID Parent(EntityID entity)
    {
        return ComponentManager::HasComponent<TransformComponent>(entity)
                   ? ComponentManager::GetComponentUnchecked<TransformComponent>(entity).Parent
                   : g_kINVALID_ENTITY;
    }
    inline bool SetParent(EntityID entity, EntityID parent)
    {
        ComponentManager::GetComponentUnchecked<TransformComponent>(entity).Parent = parent;
        return true;
    }
}
