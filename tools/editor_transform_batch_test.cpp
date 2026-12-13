// Standalone regression: cl /std:c++20 /EHsc /W4 /WX tools\editor_transform_batch_test.cpp
#include "../source/ecs/entityhierarchy.h"
#include <iostream>
#include <numeric>

int main()
{
    using namespace EntityHierarchy;
    // Child before ancestor in dense storage, two independent roots, unrelated cycle, sparse IDs.
    const std::vector<Entity> dense{30, 22, 21, 99, 10, 20, 90, 11};
    const auto parent = [](Entity entity) {
        switch (entity)
        {
            case 30: return 11u;
            case 11: return 10u;
            case 22: return 21u;
            case 21: return 20u;
            case 90: return 99u;
            case 99: return 90u;
            default: return None;
        }
    };
    const auto batch = BuildTransformSelection({30, 20, 10, 20, 11}, dense, parent);
    if (batch.Roots != std::vector<Entity>{20, 10} ||
        batch.Affected != std::vector<Entity>{30, 22, 21, 10, 20, 11} ||
        batch.UndoOrder != std::vector<Entity>{20, 22, 21, 10, 30, 11})
        return 1;
    if (!BuildTransformSelection({}, dense, parent).Affected.empty())
        return 2;
    // A reparent during a drag must enter the next batch, even without a component insertion/removal.
    const auto reparent = [&](Entity id) { return id == 11 ? 20u : parent(id); };
    if (BuildTransformSelection({10}, dense, reparent).Affected != std::vector<Entity>{10})
        return 3;

    std::vector<Entity> entities(3000), roots(100);
    std::iota(entities.begin(), entities.end(), 0u);
    std::iota(roots.begin(), roots.end(), 0u);
    size_t lookups = 0;
    const auto many = BuildTransformSelection(roots, entities, [&](Entity e) {
        ++lookups;
        return e < 100 ? None : e % 100;
    });
    if (many.Roots != roots || many.Affected != entities || many.UndoOrder.size() != entities.size() ||
        lookups > 3 * entities.size())
        return 4;
    std::cout << "3000 entities / 100 roots: " << lookups << " parent lookups\n";
    return 0;
}
