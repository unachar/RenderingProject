#pragma once
#include <algorithm>
#include <cstdint>
#include <unordered_map>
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

    struct TransformSelection
    {
        std::vector<Entity> Roots;     // Apply the delta once per independent selection.
        std::vector<Entity> Affected;  // Refresh lights in dense storage order.
        std::vector<Entity> UndoOrder; // Keep the active root first and its descendants next.
    };

    // Batch all selected subtrees in one traversal. Do not retain this map across edits:
    // reparenting changes ancestry without necessarily changing the ECS component stamp.
    template <typename ParentLookup>
    TransformSelection BuildTransformSelection(const std::vector<Entity>& selected, const std::vector<Entity>& all,
                                               ParentLookup parent)
    {
        TransformSelection result;
        std::unordered_map<Entity, size_t> groups;
        for (Entity root : SelectionRoots(selected, parent))
        {
            if (groups.emplace(root, result.Roots.size()).second)
                result.Roots.push_back(root);
        }
        if (result.Roots.empty())
            return result;

        const size_t unrelated = result.Roots.size();
        std::vector<std::vector<Entity>> descendants(result.Roots.size());
        std::vector<Entity> path;
        for (Entity entity : all)
        {
            auto known = groups.find(entity);
            size_t group = unrelated;
            if (known != groups.end())
                group = known->second;
            else
            {
                path.clear();
                for (Entity node = parent(entity); node != None; node = parent(node))
                {
                    // An in-progress entry also terminates a malformed cycle. Only
                    // cache ancestors, not every leaf of a large, mostly flat scene.
                    const auto [it, inserted] = groups.try_emplace(node, unrelated);
                    if (!inserted)
                    {
                        group = it->second;
                        break;
                    }
                    path.push_back(node);
                }
                for (Entity node : path)
                    groups[node] = group;
            }
            if (group == unrelated)
                continue;
            result.Affected.push_back(entity);
            if (entity != result.Roots[group])
                descendants[group].push_back(entity);
        }
        result.UndoOrder.reserve(result.Affected.size());
        for (size_t group = 0; group < result.Roots.size(); ++group)
        {
            result.UndoOrder.push_back(result.Roots[group]);
            const auto& children = descendants[group];
            result.UndoOrder.insert(result.UndoOrder.end(), children.begin(), children.end());
        }
        return result;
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
        // 親階層は編集で変わるため、分類はこの呼び出し内だけで共有する。
        std::unordered_set<Entity> multiSelection;
        if (selected.size() > 1)
            multiSelection.insert(selected.begin(), selected.end());
        const auto isSelected = [&](Entity id) {
            return selected.size() == 1 ? id == selected.front() : multiSelection.count(id) != 0;
        };
        std::unordered_map<Entity, bool> ancestorCache;
        std::vector<Entity> path;
        for (Entity entity : all)
        {
            bool matched = false;
            Entity node = entity;
            // 浅いプレハブや平坦なシーンではキャッシュ項目を作らない。
            for (unsigned hop = 0; node != None && hop < 3; ++hop)
            {
                if (isSelected(node))
                {
                    matched = true;
                    break;
                }
                node = parent(node);
            }
            if (!matched && node != None)
            {
                path.clear();
                for (; node != None; node = parent(node))
                {
                    if (isSelected(node))
                    {
                        matched = true;
                        break;
                    }
                    const auto [it, inserted] = ancestorCache.try_emplace(node, false);
                    if (!inserted)
                    {
                        // 探索中のノードに戻った場合は、選択を含まない循環。
                        matched = it->second;
                        break;
                    }
                    path.push_back(node);
                }
                if (matched)
                    for (Entity ancestor : path)
                        ancestorCache.find(ancestor)->second = true;
            }
            if (matched)
            {
                result.push_back(entity);
            }
        }
        return result;
    }
}
