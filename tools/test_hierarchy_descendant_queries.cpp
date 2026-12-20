// c++ -std=c++20 -O2 tools/test_hierarchy_descendant_queries.cpp -o /tmp/descendants && /tmp/descendants
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <numeric>
#include <random>
#include "../source/ecs/entityhierarchy.h"

using namespace EntityHierarchy;
using List = std::vector<Entity>;

static void Check(bool condition, const char* message)
{
    if (!condition)
    {
        std::fprintf(stderr, "%s\n", message);
        std::exit(1);
    }
}

// Simple oracle: follow each candidate until reaching a selected node, terminator, or cycle.
template <class Parent>
static List Reference(const List& selection, const List& candidates, Parent parent)
{
    const std::unordered_set<Entity> selected(selection.begin(), selection.end());
    std::unordered_set<Entity> visited;
    List result;
    for (auto id : candidates)
    {
        visited.clear();
        for (auto p = id; p != None && visited.insert(p).second; p = parent(p))
            if (selected.count(p))
            {
                result.push_back(id);
                break;
            }
    }
    return result;
}

int main()
{
    std::mt19937 rng(0x4dd4u);
    std::size_t comparisons = 0;
    for (int trial = 0; trial < 2000; ++trial)
    {
        constexpr unsigned count = 72;
        // Sparse 32-bit IDs do not imply a dense registry or require every ancestor in candidates.
        const auto key = [](unsigned i) { return i * 59244493u + 3433u; };
        std::unordered_map<Entity, Entity> parents;
        for (unsigned i = 0; i < count; ++i)
        {
            const unsigned limit = (trial % 3 == 0) ? (i + 1) : count;
            parents[key(i)] = rng() % 6 ? key(rng() % limit) : None;
        }
        List candidates, selected;
        for (unsigned i = 0; i < 135; ++i)
            candidates.push_back(rng() % 17 ? key(rng() % count) : None);
        const unsigned selectedCount = rng() % 24;
        for (unsigned i = 0; i < selectedCount; ++i)
            selected.push_back(rng() % 12 ? key(rng() % count) : None);
        auto parent = [&](Entity id) { return parents.at(id); };
        for (int pass = 0; pass < 2; ++pass)
        {
            Check(WithDescendants(selected, candidates, parent) == Reference(selected, candidates, parent),
                  "descendants, duplicates, cycle, or dense order mismatch");
            // Reparent on the next operation: a match cache cannot outlive the query.
            parents[key(rng() % count)] = selected.empty() ? None : selected.front();
            ++comparisons;
        }
    }

    // Every entry can reach the selected node even if the hierarchy has no root.
    const List ring{87, 8, 4, 3, 1, 3, None, 111};
    const auto cyclic = [](Entity id) {
        if (id == 87) return 8u;
        if (id == 8) return 4u;
        if (id == 4) return 3u;
        if (id == 3) return 1u;
        if (id == 1) return 8u;
        return None;
    };
    Check(WithDescendants({1, 1, None}, ring, cyclic) == List({87, 8, 4, 3, 1, 3}), "cycle with selection");
    Check(WithDescendants({111}, ring, cyclic) == List{111}, "unselected cycle");
    Check(WithDescendants({None}, ring, cyclic).empty(), "sentinel becomes selected");

    constexpr std::size_t n = 4096;
    List all(n);
    std::iota(all.begin(), all.end(), 0u);
    for (bool reverse : {false, true})
    {
        if (reverse)
            std::reverse(all.begin(), all.end());
        std::size_t reads = 0;
        const List found = WithDescendants({0}, all, [&](Entity id) {
            ++reads;
            return id == 0 ? None : id - 1;
        });
        Check(found == all, "deep tree ordering changed");
        std::printf("4096-node chain (%s): %zu parent lookups\n", reverse ? "leaf first" : "root first", reads);
        Check(reads <= n * 4, "deep tree repeatedly traversed the same ancestry");
    }
    std::size_t flatReads = 0;
    const List found = WithDescendants({n-1}, all, [&](Entity) { ++flatReads; return None; });
    Check(found == List{n-1} && flatReads <= n, "flat-path work or selection changed");
    // A scene of 3-node prefabs should not allocate ancestor-map entries for its shallow paths.
    std::size_t shallowReads = 0;
    const auto shallow = WithDescendants({0}, all, [&](Entity id) {
        ++shallowReads;
        return id % 3 == 0 ? None : id - 1;
    });
    Check(shallow == List({2, 1, 0}) && shallowReads <= 2*n, "short prefabs or dense order changed");
    std::printf("%zu differential queries, flat tree %zu lookups, shallow prefabs %zu\n",
                comparisons, flatReads, shallowReads);
}
