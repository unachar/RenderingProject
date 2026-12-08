#pragma once
#include <algorithm>
#include <cstdint>
#include <unordered_set>
#include <vector>

namespace EntityHierarchy
{
    using Entity = uint32_t;
    inline constexpr Entity None = UINT32_MAX;

    template <typename ParentLookup> bool IsDescendant(Entity entity, Entity ancestor, ParentLookup parent)
    {
        // Floyd の循環検出を使い、ヒープ確保なしで祖先探索と循環打ち切りを行う。
        Entity slow = parent(entity);
        Entity fast = slow;
        while (slow != None)
        {
            if (slow == ancestor)
            {
                return true;
            }
            slow = parent(slow);
            if (fast != None)
            {
                fast = parent(fast);
                if (fast == ancestor)
                {
                    return true;
                }
                if (fast != None)
                {
                    fast = parent(fast);
                    if (fast == ancestor)
                    {
                        return true;
                    }
                }
                if (fast != None && fast == slow)
                {
                    return false;
                }
            }
        }
        return false;
    }

    template <typename ParentLookup> bool CanReparent(Entity entity, Entity candidate, ParentLookup parent)
    {
        Entity slow = candidate;
        Entity fast = candidate;
        while (slow != None)
        {
            if (slow == entity)
            {
                return false;
            }
            slow = parent(slow);
            if (fast != None)
            {
                fast = parent(fast);
                if (fast == entity)
                {
                    return false;
                }
                if (fast != None)
                {
                    fast = parent(fast);
                    if (fast == entity)
                    {
                        return false;
                    }
                }
                if (fast != None && fast == slow)
                {
                    return false;
                }
            }
        }
        return true;
    }

    template <typename ParentLookup>
    std::vector<Entity> SelectionRoots(const std::vector<Entity>& selected, ParentLookup parent)
    {
        std::vector<Entity> roots;
        roots.reserve(selected.size());
        const std::unordered_set<Entity> selectedSet(selected.begin(), selected.end());
        for (Entity entity : selected)
        {
            bool ancestorSelected = false;
            Entity slow = parent(entity);
            Entity fast = slow;
            while (slow != None)
            {
                if (selectedSet.count(slow) != 0)
                {
                    ancestorSelected = true;
                    break;
                }
                slow = parent(slow);
                if (fast != None)
                {
                    fast = parent(fast);
                    if (fast != None && selectedSet.count(fast) != 0)
                    {
                        ancestorSelected = true;
                        break;
                    }
                    if (fast != None)
                    {
                        fast = parent(fast);
                        if (fast != None && selectedSet.count(fast) != 0)
                        {
                            ancestorSelected = true;
                            break;
                        }
                    }
                    if (fast != None && fast == slow)
                    {
                        break;
                    }
                }
            }
            if (!ancestorSelected)
            {
                roots.push_back(entity);
            }
        }
        return roots;
    }

    template <typename ParentLookup>
    std::vector<Entity> WithDescendants(const std::vector<Entity>& selected, const std::vector<Entity>& all,
                                        ParentLookup parent)
    {
        std::vector<Entity> result;
        if (selected.empty())
        {
            return result;
        }
        result.reserve(selected.size());
        const std::unordered_set<Entity> selectedSet(selected.begin(), selected.end());
        for (Entity entity : all)
        {
            bool matched = false;
            Entity slow = entity;
            Entity fast = entity;
            while (slow != None)
            {
                if (selectedSet.count(slow) != 0)
                {
                    matched = true;
                    break;
                }
                slow = parent(slow);
                if (fast != None)
                {
                    fast = parent(fast);
                    if (fast != None && selectedSet.count(fast) != 0)
                    {
                        matched = true;
                        break;
                    }
                    if (fast != None)
                    {
                        fast = parent(fast);
                        if (fast != None && selectedSet.count(fast) != 0)
                        {
                            matched = true;
                            break;
                        }
                    }
                    if (fast != None && fast == slow)
                    {
                        break;
                    }
                }
            }
            if (matched)
            {
                result.push_back(entity);
            }
        }
        return result;
    }
}
