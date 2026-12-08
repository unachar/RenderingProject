#pragma once

#include <vector>
#include <unordered_map>
#include <typeindex>
#include <typeinfo>
#include <memory>
#include "ecs.h"
#include "systembase.h"

class SystemManager
{
  private:
    inline static vector<unique_ptr<SystemBase>> m_Systems;
    inline static vector<SystemBase*> m_DrawableSystems; // Draw をオーバーライドするシステムだけを保持
    inline static unordered_map<type_index, SystemBase*> m_SystemMap;
    inline static vector<uint8_t> m_PlayOnly; // m_Systemsと同じ並び。Init時に1回だけ判定
    inline static uint64_t m_InitGeneration = 0;

  public:
    static bool Init();
    static void Uninit();

    template <typename T> static T* GetSystem()
    {
        static uint64_t cachedGeneration = 0;
        static T* cachedSystem = nullptr;
        if (cachedGeneration != m_InitGeneration)
        {
            cachedGeneration = m_InitGeneration;
            auto it = m_SystemMap.find(type_index(typeid(T)));
            if (it == m_SystemMap.end())
            {
                cachedSystem = nullptr;
            }
            else
            {
                cachedSystem = static_cast<T*>(it->second);
            }
        }
        return cachedSystem;
    }

    static void UpdateSystem();
    static void DrawSystem(RenderPass renderPass, bool receivingPostProcessOnly);
    static void RenderFlow();
};
