#pragma once
#include <iostream>
#include <vector>
#include <array>
#include <bit>
#include <bitset>
#include <queue>
#include <unordered_map>
#include <string>
#include <typeindex>
#include <cstdint>
#include <algorithm>
#include <intrin.h>
#include "rendering/gpuscene/gpuscenechanges.h"
#include <windows.h>
#include <DirectXMath.h>
#include <wrl.h>

static constexpr uint32_t g_kMAX_ENTITIES = 16384;
static constexpr uint32_t g_kMAX_COMPONENTS = 32;
static constexpr uint32_t g_kINVALID_ENTITY = UINT32_MAX;

using EntityID = uint32_t;
using ComponentMask = bitset<g_kMAX_COMPONENTS>;
using ComponentTypeID = uint32_t;
using CachedEntityList = const vector<EntityID>*;

class Entity;
class Registry;

struct ComponentType
{
    static constexpr ComponentTypeID MAX = g_kMAX_COMPONENTS;
    static const ComponentType TRANSFORM;
    static const ComponentType MESH;
    static const ComponentType INPUT_CTRL;
    static const ComponentType AABB;
    static const ComponentType OBB;
    static const ComponentType CAMERA;
    static const ComponentType ANIMATION_MODEL;
    static const ComponentType SHADER;
    static const ComponentType STATIC_MODEL;
    static const ComponentType MATERIAL;
    static const ComponentType PHYSICS;
    static const ComponentType POST_PROCESS;
    static const ComponentType NAME;
    static const ComponentType MOVE;
    static const ComponentType SPRITE;
    static const ComponentType LIGHT;
    static const ComponentType SUN;
    static const ComponentType INSTANCING;
    static const ComponentType LOD;
    static const ComponentType TIMELINE;
    static const ComponentType PROCEDURAL_TERRAIN;
    static const ComponentType PROCEDURAL_MOTION;
    static const ComponentType NIAGARA;
    static const ComponentType SCRIPT;

    ComponentTypeID Value = MAX;

    constexpr ComponentType() = default;

    constexpr ComponentType(ComponentTypeID value) : Value(value) {}

    constexpr operator ComponentTypeID() const
    {
        return Value;
    }
};

class ComponentTypeRegistry
{
  private:
    static unordered_map<type_index, ComponentTypeID>& TypeIds();
    static vector<void (*)(EntityID)>& CreateCallbacks();
    static vector<void (*)(EntityID)>& ClearCallbacks();
    static vector<void (*)()>& ResetCallbacks();
    static ComponentTypeID& NextTypeId();

  public:
    template <typename T> static ComponentType GetType();

    static void CreateComponent(EntityID entity, ComponentType type);
    static void ClearComponent(EntityID entity, ComponentType type);
    static void ResetComponents();
};

class EntityView
{
  private:
    CachedEntityList m_Entities;

  public:
    explicit EntityView(CachedEntityList entities) : m_Entities(entities) {}

    using const_iterator = vector<EntityID>::const_iterator;

    const_iterator begin() const
    {
        if (m_Entities)
        {
            return m_Entities->begin();
        }
        return Empty().begin();
    }

    const_iterator end() const
    {
        if (m_Entities)
        {
            return m_Entities->end();
        }
        return Empty().end();
    }

    size_t size() const
    {
        if (m_Entities)
        {
            return m_Entities->size();
        }
        return 0;
    }

    bool empty() const
    {
        return size() == 0;
    }

  private:
    static const vector<EntityID>& Empty()
    {
        static const vector<EntityID> empty;
        return empty;
    }
};

struct EntityData
{
    bool IsAlive = false;
    ComponentMask Mask;
};

class Registry
{
  private:
    static vector<EntityData> m_Entities;
    static queue<EntityID> m_FreeList;
    static vector<uint8_t> m_IsFree; // 1 = FreeListに入っていて再利用可能（RestoreEntityでO(1)取り消し）
    static uint32_t m_NextEntityId;
    // Init() でもリセットしない。シーン切り替え前に取得した参照と区別する。
    static uint64_t m_EntityGeneration[g_kMAX_ENTITIES];
    static vector<EntityID> m_ActiveEntities[g_kMAX_COMPONENTS];
    // The positions are private dense indices, not the public EntityID values.
    using ActiveIndex = uint16_t;
    static constexpr ActiveIndex kInvalidActiveIndex = UINT16_MAX;
    static_assert(g_kMAX_ENTITIES <= kInvalidActiveIndex);
    static vector<ActiveIndex> m_EntityToIndex[g_kMAX_COMPONENTS];
    static uint64_t m_StructureVersion;               // 単調増加カウンター
    static uint64_t m_TypeVersion[g_kMAX_COMPONENTS]; // 型ごとの最終変更番号

    static void DestroyAfterLookAtInvalidation(EntityID entity);

    static void TouchType(ComponentTypeID type)
    {
        m_TypeVersion[type] = ++m_StructureVersion;
    }

    // マスクに含まれる型の最終変更番号の最大値。どれか1つでも変わればこの値も変わる。
    static uint64_t MaskStamp(uint32_t mask)
    {
        uint64_t stamp = 0;
        while (mask != 0)
        {
            unsigned long type = 0;
            _BitScanForward(&type, mask);
            mask &= mask - 1;
            stamp = (std::max)(stamp, m_TypeVersion[type]);
        }
        return stamp;
    }

  public:
    struct QueryCacheEntry
    {
        uint64_t Stamp = UINT64_MAX;
        uint32_t Current = 0;
        vector<EntityID> Buffers[2];
    };

  private:
    static QueryCacheEntry& GetOrCreateQueryCacheEntry(uint32_t requiredMask)
    {
        static unordered_map<uint32_t, QueryCacheEntry> queryCache;
        if (queryCache.empty())
        {
            queryCache.reserve(64);
        }
        return queryCache[requiredMask];
    }

    static void OrderQueryResult(vector<EntityID>& result)
    {
        // 生成順のままなら並べ替え不要。少数の一致には固定長ビットマップを使わない。
        if (std::is_sorted(result.begin(), result.end()))
        {
            return;
        }
        constexpr size_t wordCount = (g_kMAX_ENTITIES + 63u) / 64u;
        if (result.size() < wordCount)
        {
            std::sort(result.begin(), result.end());
            return;
        }

        // 1 型の active list には各 ID が高々 1 件。ビットを下位から取り出せば
        // swap-remove 後も昇順になり、作業領域は再構築中だけ 2 KiB で済む。
        std::array<uint64_t, wordCount> present{};
        for (EntityID id : result)
        {
            present[id / 64u] |= uint64_t{1} << (id % 64u);
        }
        auto out = result.begin();
        for (uint32_t word = 0; word < wordCount; ++word)
        {
            if (present[word] == 0)
            {
                continue;
            }
            if (present[word] == UINT64_MAX)
            {
                // A populated range emits consecutive IDs without one bit scan per entity.
                for (uint32_t bit = 0; bit < 64u; ++bit)
                {
                    *out++ = word * 64u + bit;
                }
                continue;
            }
            for (uint64_t bits = present[word]; bits != 0; bits &= bits - 1)
            {
                *out++ = word * 64u + static_cast<EntityID>(std::countr_zero(bits));
            }
        }
    }

    static void FilterLargeQuery(vector<EntityID>& result, const vector<EntityID>& activeList,
                                 uint32_t requiredMask, size_t previousCount)
    {
        const EntityData* entitiesData = m_Entities.data();
        const auto matches = [entitiesData, requiredMask](EntityID entity) {
            const EntityData& data = entitiesData[entity];
            const auto maskBits = static_cast<uint32_t>(data.Mask.to_ulong());
            const bool hasAll = (maskBits & requiredMask) == requiredMask;
            return static_cast<uint32_t>(data.IsAlive) & static_cast<uint32_t>(hasAll);
        };
        auto it = std::find_if(activeList.begin(), activeList.end(), matches);
        // For a previously sparse intersection, skip nonmatches instead of writing a slot for every candidate.
        // Only a hint: switch to compaction after 1/8 of the candidates have matched, even on stale counts.
        const size_t sparseLimit = activeList.size() / 8u;
        if (previousCount != 0 && previousCount < sparseLimit)
        {
            while (it != activeList.end() && result.size() < sparseLimit)
            {
                result.push_back(*it);
                it = std::find_if(it + 1, activeList.end(), matches);
            }
        }
        if (it != activeList.end())
        {
            // Compact into the alternate buffer. A miss leaves its slot available for the next ID.
            size_t count = result.size();
            result.resize(count + static_cast<size_t>(activeList.end() - it));
            for (; it != activeList.end(); ++it)
            {
                result[count] = *it;
                count += matches(*it);
            }
            result.resize(count);
        }
    }

    static CachedEntityList RebuildQueryCacheEntry(QueryCacheEntry& entry, uint32_t requiredMask, uint64_t stamp)
    {
        // 最も要素数の少ない型の一覧を起点にする
        uint32_t baseType = g_kMAX_COMPONENTS;
        size_t baseSize = SIZE_MAX;
        for (uint32_t bits = requiredMask; bits != 0; bits &= bits - 1)
        {
            unsigned long type = 0;
            _BitScanForward(&type, bits);
            if (m_ActiveEntities[type].size() < baseSize)
            {
                baseSize = m_ActiveEntities[type].size();
                baseType = type;
            }
        }

        const size_t previousCount = entry.Buffers[entry.Current].size();
        entry.Current ^= 1u;
        auto& result = entry.Buffers[entry.Current];
        result.clear();
        if (baseType < g_kMAX_COMPONENTS)
        {
            const auto& activeList = m_ActiveEntities[baseType];
            result.reserve(activeList.size());
            if (activeList.size() < 64u)
            {
                const EntityData* entitiesData = m_Entities.data();
                for (EntityID entity : activeList)
                {
                    const EntityData& data = entitiesData[entity];
                    const uint32_t maskBits = static_cast<uint32_t>(data.Mask.to_ulong());
                    if (data.IsAlive && (maskBits & requiredMask) == requiredMask)
                    {
                        result.push_back(entity);
                    }
                }
            }
            else
            {
                FilterLargeQuery(result, activeList, requiredMask, previousCount);
            }
            if (result.size() > 1)
            {
                OrderQueryResult(result);
            }
        }
        entry.Stamp = stamp;
        return &result;
    }

    // 複数型のクエリ結果。
    // ・関係する型が変わった時だけ作り直す（無関係なコンポーネントの追加・削除では作り直さない）
    // ・結果はEntityIDの昇順。追加・削除の履歴（swap-remove）に依存しない決定論的な反復順になる
    // ・二重バッファ：反復中に同じクエリが作り直されても、直前に返した配列は壊さない
    static CachedEntityList GetCachedEntities(uint32_t requiredMask)
    {
        QueryCacheEntry& entry = GetOrCreateQueryCacheEntry(requiredMask);
        const uint64_t stamp = MaskStamp(requiredMask);
        if (entry.Stamp == stamp)
        {
            return &entry.Buffers[entry.Current];
        }
        return RebuildQueryCacheEntry(entry, requiredMask, stamp);
    }

  public:
    static uint64_t GetTypeVersion(ComponentTypeID type)
    {
        if (type >= g_kMAX_COMPONENTS)
        {
            return 0;
        }
        return m_TypeVersion[type];
    }

    // テンプレート引数で型が静的に決まる呼び出し元（World::GetView<T...>() 等）向けの高速パス。
    // unordered_map のハッシュ検索とビット走査ループを初回のみに抑え、以降は定数時間（数命令）で返す。
    static CachedEntityList GetCachedEntitiesDirect(QueryCacheEntry& entry, uint32_t requiredMask, uint64_t stamp)
    {
        if (entry.Stamp == stamp)
        {
            return &entry.Buffers[entry.Current];
        }
        return RebuildQueryCacheEntry(entry, requiredMask, stamp);
    }

    static QueryCacheEntry& AcquireQueryCacheEntry(uint32_t requiredMask)
    {
        return GetOrCreateQueryCacheEntry(requiredMask);
    }
    static void Init();

    static bool IsAlive(EntityID entity)
    {
        if (entity >= g_kMAX_ENTITIES)
        {
            return false;
        }
        return m_Entities[entity].IsAlive;
    }

    // フレームをまたぐ処理では、数値 ID とその世代を一緒に保持する。
    struct EntityRef
    {
        EntityID Id = g_kINVALID_ENTITY;
        uint64_t Generation = 0;
    };

    static EntityRef GetEntityRef(EntityID entity)
    {
        if (!IsAlive(entity))
        {
            return {};
        }
        return {entity, m_EntityGeneration[entity]};
    }

    static bool IsCurrent(const EntityRef& ref)
    {
        return IsAlive(ref.Id) && m_EntityGeneration[ref.Id] == ref.Generation;
    }

    static EntityID CreateEntity();
    static bool RestoreEntity(EntityID entity);
    static void DestroyEntity(EntityID entity);
    // Editor scene switch after Play has stopped. Own the ID snapshot: component removal changes dense lists.
    static void DestroySceneEntities(vector<EntityID> entities);

    static const vector<EntityData>& GetEntities()
    {
        return m_Entities;
    }

    static const vector<EntityID>& GetActiveEntities(ComponentType type)
    {
        return m_ActiveEntities[type];
    }

    // 指定した型の組の最終変更番号。追加・削除があると値が変わる（結果をキャッシュするときの鍵に使う）
    template <typename... ComponentTypes> static uint64_t GetQueryStamp(ComponentTypes... types)
    {
        uint32_t requiredMask = 0;
        ((requiredMask |= (types.Value < g_kMAX_COMPONENTS ? (1u << types.Value) : 0u)), ...);
        return MaskStamp(requiredMask);
    }

    template <typename... ComponentTypes> static EntityView GetEntitiesByType(ComponentTypes... types)
    {
        uint32_t requiredMask = 0;
        ((requiredMask |= (types.Value < g_kMAX_COMPONENTS ? (1u << types.Value) : 0u)), ...);
        if (requiredMask == 0)
        {
            return EntityView(nullptr);
        }
        return EntityView(GetCachedEntities(requiredMask));
    }

    static void AddComponent(EntityID entity, ComponentType type)
    {
        if (entity < g_kMAX_ENTITIES && type.Value < g_kMAX_COMPONENTS && m_Entities[entity].IsAlive &&
            !m_Entities[entity].Mask.test(type))
        {
            ComponentTypeRegistry::CreateComponent(entity, type);
            m_Entities[entity].Mask.set(type);
            m_ActiveEntities[type].push_back(entity);
            m_EntityToIndex[type][entity] = static_cast<ActiveIndex>(m_ActiveEntities[type].size() - 1);
            TouchType(type);
            GpuSceneChanges::Notify(entity);
        }
    }

    template <typename... ComponentTypes> static void AddComponent(EntityID entity, ComponentTypes... types)
    {
        (AddComponent(entity, types), ...);
    }

    static void RemoveComponent(EntityID entity, ComponentType type)
    {
        if (entity < g_kMAX_ENTITIES && type.Value < g_kMAX_COMPONENTS && m_Entities[entity].Mask.test(type))
        {
            ComponentTypeRegistry::ClearComponent(entity, type);
            m_Entities[entity].Mask.reset(type);
            const ActiveIndex targetIdx = m_EntityToIndex[type][entity];
            if (targetIdx != kInvalidActiveIndex)
            {
                EntityID lastEntity = m_ActiveEntities[type].back();
                m_ActiveEntities[type][targetIdx] = lastEntity;
                m_EntityToIndex[type][lastEntity] = targetIdx;
                m_ActiveEntities[type].pop_back();
                m_EntityToIndex[type][entity] = kInvalidActiveIndex;
            }
            TouchType(type);
            GpuSceneChanges::Notify(entity);
        }
    }

    template <typename... ComponentTypes> static void RemoveComponent(EntityID entity, ComponentTypes... types)
    {
        (RemoveComponent(entity, types), ...);
    }

    static bool HasComponent(EntityID entity, ComponentType type)
    {
        if (entity >= g_kMAX_ENTITIES || type.Value >= g_kMAX_COMPONENTS)
        {
            return false;
        }
        return m_Entities[entity].Mask.test(type);
    }
};
