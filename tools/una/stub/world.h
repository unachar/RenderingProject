#pragma once
#include "componentmanager.h"

struct World
{
    static float GetDeltaTime() { return 1.0f / 60.0f; }
    static float GetRawDeltaTime() { return 1.0f / 60.0f; }
    static float GetFrameRate() { return 60.0f; }
    static Entity CreateEntity()
    {
        EntityID id = 0;
        while (Registry::IsAlive(id)) ++id;
        Registry::s_Alive[id] = ++Registry::s_Generation;
        return Entity(id);
    }
    static void DestroyEntity(Entity entity)
    {
        Registry::s_Alive.erase(entity.GetID());
        Registry::s_Names.erase(entity.GetID());
        ComponentManager::Storage<TransformComponent>().erase(entity.GetID());
    }
    static std::string GetEntityName(EntityID entity) { return Registry::s_Names.contains(entity) ? Registry::s_Names[entity] : ""; }
    static EntityID FindEntityByName(const std::string& name)
    {
        for (const auto& [id, value] : Registry::s_Names)
            if (value == name) return id;
        return g_kINVALID_ENTITY;
    }
};
