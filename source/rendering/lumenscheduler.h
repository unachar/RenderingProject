#pragma once
#include <algorithm>
#include <cstdint>
#include <vector>

namespace Lumen
{
    constexpr uint32_t InvalidSlot = ~0u;

    inline bool LightingChangeRequiresReset(bool changed, uint32_t quietFrames)
    {
        return changed && quietFrames >= 8;
    }

    inline bool HasFreshLighting(uint32_t sequence, uint32_t lastUpdate, uint32_t maximumAge)
    {
        return sequence - lastUpdate <= maximumAge;
    }

    inline bool CanReuseSurfaceLighting(uint32_t sequence, uint32_t lastUpdate, uint32_t lastSceneChange,
                                        bool changingScene)
    {
        return changingScene ? HasFreshLighting(sequence, lastUpdate, 8)
                             : sequence - lastUpdate <= sequence - lastSceneChange;
    }

    struct Input
    {
        uint64_t Owner = 0;
        uint64_t Revision = 0;
        float Distance = 0;
    };

    struct Work
    {
        uint32_t Instance = 0;
        uint32_t Slot = 0;
    };

    struct Schedule
    {
        std::vector<uint32_t> Slots;
        std::vector<Work> Captures;
        std::vector<Work> Updates;
    };

    // 所有関係は TLAS の並べ替え後も維持する。検索マップには取得済みタイルだけを載せる。
    class Scheduler
    {
      public:
        explicit Scheduler(uint32_t capacity = 128) : m_Entries(capacity)
        {
            InitializeLookupTables(capacity);
        }

        void Prepare(const std::vector<Input>& inputs, uint32_t captureBudget, uint32_t lightingBudget,
                     Schedule& result)
        {
            result.Slots.assign(inputs.size(), InvalidSlot);
            result.Captures.clear();
            result.Updates.clear();
            const size_t capacity = m_Entries.size();
            if (capacity == 0)
            {
                return;
            }
            m_Desired.clear();
            if (m_Desired.capacity() < inputs.size())
            {
                m_Desired.reserve(inputs.size());
            }
            for (uint32_t i = 0; i < inputs.size(); ++i)
            {
                if (inputs[i].Owner != 0)
                {
                    m_Desired.push_back(i);
                }
            }
            // 同距離のタイブレークをインデックス順にして、stable_sort と同じ決定的な順位を保ちつつ
            // 上位 capacity 件だけを整列する（一時バッファ確保を避ける）。
            const auto compareByDistance = [&](uint32_t a, uint32_t b) {
                if (inputs[a].Distance != inputs[b].Distance)
                {
                    return inputs[a].Distance < inputs[b].Distance;
                }
                return a < b;
            };
            if (m_Desired.size() > capacity)
            {
                std::partial_sort(m_Desired.begin(), m_Desired.begin() + capacity, m_Desired.end(), compareByDistance);
                m_Desired.resize(capacity);
            }
            else
            {
                std::sort(m_Desired.begin(), m_Desired.end(), compareByDistance);
            }

            if (m_TableMask == 0)
            {
                InitializeLookupTables(static_cast<uint32_t>(capacity));
            }
            std::fill(m_DesiredOwnerKeys.begin(), m_DesiredOwnerKeys.end(), 0ull);
            for (uint32_t instance : m_Desired)
            {
                InsertKey(m_DesiredOwnerKeys, inputs[instance].Owner);
            }

            std::fill(m_ResidentOwnerKeys.begin(), m_ResidentOwnerKeys.end(), 0ull);
            for (uint32_t slot = 0; slot < capacity; ++slot)
            {
                auto& entry = m_Entries[slot];
                entry.Instance = InvalidSlot;
                if (entry.Owner == 0)
                {
                    continue;
                }
                if (!ContainsKey(m_DesiredOwnerKeys, entry.Owner))
                {
                    entry = {};
                }
                else
                {
                    InsertOwnerSlot(entry.Owner, slot);
                }
            }

            uint32_t freeSlotCursor = 0;
            for (uint32_t instance : m_Desired)
            {
                const auto& input = inputs[instance];
                uint32_t slot = FindOwnerSlot(input.Owner);
                if (slot == InvalidSlot)
                {
                    while (freeSlotCursor < capacity && m_Entries[freeSlotCursor].Owner != 0)
                    {
                        ++freeSlotCursor;
                    }
                    if (freeSlotCursor >= capacity)
                    {
                        continue;
                    }
                    slot = freeSlotCursor;
                    ++freeSlotCursor;
                    InsertOwnerSlot(input.Owner, slot);
                }
                auto& entry = m_Entries[slot];
                if (entry.Owner != input.Owner || entry.Revision != input.Revision)
                {
                    entry.Ready = false;
                }
                entry.Owner = input.Owner;
                entry.Revision = input.Revision;
                entry.Instance = instance;
                if (!entry.Ready && result.Captures.size() < captureBudget)
                {
                    result.Captures.push_back({instance, slot});
                    entry.Ready = true;
                }
                if (entry.Ready)
                {
                    result.Slots[instance] = slot;
                }
            }

            m_UpdatedSlots.assign(capacity, 0u);
            for (uint32_t scanned = 0; scanned < capacity && result.Updates.size() < lightingBudget; ++scanned)
            {
                const uint32_t slot = m_Next % static_cast<uint32_t>(capacity);
                ++m_Next;
                const auto& entry = m_Entries[slot];
                if (entry.Ready && entry.Instance != InvalidSlot && m_UpdatedSlots[slot] == 0u)
                {
                    m_UpdatedSlots[slot] = 1u;
                    result.Updates.push_back({entry.Instance, slot});
                }
            }
        }

        Schedule Prepare(const std::vector<Input>& inputs, uint32_t captureBudget, uint32_t lightingBudget)
        {
            Schedule result;
            Prepare(inputs, captureBudget, lightingBudget, result);
            return result;
        }

      private:
        struct Entry
        {
            uint64_t Owner = 0;
            uint64_t Revision = 0;
            uint32_t Instance = InvalidSlot;
            bool Ready = false;
        };

        static uint32_t HashOwner(uint64_t owner)
        {
            uint64_t value = owner;
            value ^= value >> 33;
            value *= 0xff51afd7ed558ccdull;
            value ^= value >> 33;
            value *= 0xc4ceb9fe1a85ec53ull;
            value ^= value >> 33;
            return static_cast<uint32_t>(value);
        }

        void InitializeLookupTables(uint32_t capacity)
        {
            uint32_t tableSize = 16;
            const uint32_t minimumSize = capacity * 2 + 1;
            while (tableSize < minimumSize)
            {
                tableSize <<= 1;
            }
            m_TableMask = tableSize - 1;
            m_DesiredOwnerKeys.assign(tableSize, 0ull);
            m_ResidentOwnerKeys.assign(tableSize, 0ull);
            m_ResidentOwnerSlots.assign(tableSize, InvalidSlot);
            m_UpdatedSlots.assign(capacity, 0u);
        }

        void InsertKey(std::vector<uint64_t>& keys, uint64_t owner) const
        {
            uint32_t index = HashOwner(owner) & m_TableMask;
            while (keys[index] != 0 && keys[index] != owner)
            {
                index = (index + 1u) & m_TableMask;
            }
            keys[index] = owner;
        }

        bool ContainsKey(const std::vector<uint64_t>& keys, uint64_t owner) const
        {
            uint32_t index = HashOwner(owner) & m_TableMask;
            while (keys[index] != 0)
            {
                if (keys[index] == owner)
                {
                    return true;
                }
                index = (index + 1u) & m_TableMask;
            }
            return false;
        }

        void InsertOwnerSlot(uint64_t owner, uint32_t slot)
        {
            uint32_t index = HashOwner(owner) & m_TableMask;
            while (m_ResidentOwnerKeys[index] != 0 && m_ResidentOwnerKeys[index] != owner)
            {
                index = (index + 1u) & m_TableMask;
            }
            m_ResidentOwnerKeys[index] = owner;
            m_ResidentOwnerSlots[index] = slot;
        }

        uint32_t FindOwnerSlot(uint64_t owner) const
        {
            uint32_t index = HashOwner(owner) & m_TableMask;
            while (m_ResidentOwnerKeys[index] != 0)
            {
                if (m_ResidentOwnerKeys[index] == owner)
                {
                    return m_ResidentOwnerSlots[index];
                }
                index = (index + 1u) & m_TableMask;
            }
            return InvalidSlot;
        }

        std::vector<Entry> m_Entries;
        std::vector<uint32_t> m_Desired;
        std::vector<uint64_t> m_DesiredOwnerKeys;
        std::vector<uint64_t> m_ResidentOwnerKeys;
        std::vector<uint32_t> m_ResidentOwnerSlots;
        std::vector<uint8_t> m_UpdatedSlots;
        uint32_t m_TableMask = 0;
        uint32_t m_Next = 0;
    };
} // 名前空間 Lumen
