#pragma once
// A tiny stand-in for the engine's ECS. It keeps the names the UNA VM uses, not the storage layout.
#include <DirectXMath.h>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

using EntityID = uint32_t;
inline constexpr EntityID g_kINVALID_ENTITY = UINT32_MAX;

struct Registry
{
    struct EntityRef
    {
        EntityID Id = g_kINVALID_ENTITY;
        uint64_t Generation = 0;
    };
    inline static std::map<EntityID, uint64_t> s_Alive;
    inline static uint64_t s_Generation = 0;
    inline static std::map<EntityID, std::string> s_Names;
    static bool IsAlive(EntityID entity) { return s_Alive.contains(entity); }
    static EntityRef GetEntityRef(EntityID entity)
    {
        return IsAlive(entity) ? EntityRef{entity, s_Alive[entity]} : EntityRef{};
    }
    static bool IsCurrent(const EntityRef& ref) { return IsAlive(ref.Id) && s_Alive[ref.Id] == ref.Generation; }
};

class Entity
{
  public:
    explicit Entity(EntityID id) : m_Id(id) {}
    EntityID GetID() const { return m_Id; }
    void SetName(const std::string& name) { Registry::s_Names[m_Id] = name; }
    template <typename T> Entity& Add(); // Defined in componentmanager.h

  private:
    EntityID m_Id;
};
