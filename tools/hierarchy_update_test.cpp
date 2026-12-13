// Standalone x64: build with ecs.cpp + componentmanager.cpp and the project's Release
// includes, /O2 /Gy /Gw, user32.lib /OPT:REF /NODEFAULTLIB:DirectXTex.lib.
// --bench times only SceneHierarchy::Update (eight warmups, then 101 samples).
#include "pch.h"
#include "world.h"
#include "scenehierarchy.h"
#include "unaapi.h"

void World::UnregisterName(EntityID) {}
std::string Una::ApiCatalog::MakeDefaultScriptCode() { return {}; }

namespace
{
    void Check(bool ok, const char* message)
    {
        if (!ok)
        {
            std::fprintf(stderr, "FAIL: %s\n", message);
            std::exit(1);
        }
    }

    TransformComponent& Pose(EntityID id)
    {
        return ComponentManager::GetComponentUnchecked<TransformComponent>(id);
    }

    EntityID Add()
    {
        const auto id = Registry::CreateEntity();
        Check(id != g_kINVALID_ENTITY, "fixture capacity");
        Registry::AddComponent(id, ComponentType::TRANSFORM);
        return id;
    }

    void Step(std::initializer_list<EntityID> expected)
    {
        SceneHierarchy::Update();
        const auto changes = GpuSceneChanges::Take();
        Check(changes.Changed.size() == expected.size(), "unexpected notification count");
        size_t index = 0;
        for (const auto id : expected)
        {
            const auto& change = changes.Changed[index++];
            Check(change.first == id && change.second == (GpuSceneDirtyFlags::Transform | GpuSceneDirtyFlags::Bounds),
                  "changed entity, order or flags");
            Check(!Pose(id).IsDirty, "dirty flag not consumed");
        }
    }

    void VerifyHierarchy()
    {
        Registry::Init();
        const auto leaf = Add(), root = Add(), branch = Add();
        Check(SceneHierarchy::SetParent(leaf, branch) && SceneHierarchy::SetParent(branch, root), "parenting");
        GpuSceneChanges::Take();
        Step({leaf, root, branch});
        Step({});
        const auto saved = Pose(branch);
        Pose(root).Position.x = 3;
        Pose(root).IsDirty = true;
        Pose(root).HasPreviousWorld = true;
        Pose(root).PreviousWorldMatrix = Pose(root).WorldMatrix;
        Step({leaf, root, branch});
        Check(Pose(leaf).WorldMatrix._41 == 3 && Pose(root).PreviousWorldMatrix._41 == 0, "inheritance/history");

        // Restoring a saved child changes its parent frame, even when the parent itself is clean.
        Pose(branch) = saved;
        Step({branch});
        Check(Pose(branch).WorldMatrix._41 == 3 && Pose(leaf).WorldMatrix._41 == 3, "restore parent frame");
        Check(SceneHierarchy::SetParent(leaf, root), "reparent");
        Pose(leaf).Position.y = 7;
        Pose(leaf).IsDirty = true;
        Step({leaf});
        Check(Pose(leaf).WorldMatrix._42 == 7, "dirty child with stationary parent");
        Registry::DestroyEntity(root);
        GpuSceneChanges::Take();
        Step({});
        Check(!Pose(leaf).HasParentWorld && Pose(leaf).Parent == g_kINVALID_ENTITY &&
                  !Pose(branch).HasParentWorld && Pose(branch).Parent == g_kINVALID_ENTITY, "orphan cleanup");
        Check(Registry::RestoreEntity(root), "restore entity");
        Registry::AddComponent(root, ComponentType::TRANSFORM);
        GpuSceneChanges::Take();
        Step({root});
        Check(Pose(leaf).WorldMatrix._41 == 3, "restored id inherited a stale edge");

        Pose(leaf).HasParentWorld = true;
        Pose(branch).Parent = g_kMAX_ENTITIES;
        Step({});
        Check(!Pose(leaf).HasParentWorld && Pose(branch).Parent == g_kINVALID_ENTITY, "invalid parent frame");
        Pose(leaf).Parent = branch;
        Pose(branch).Parent = leaf;
        Step({});
        Check(Pose(leaf).Parent == g_kINVALID_ENTITY && Pose(branch).Parent == leaf, "cycle recovery");
    }

    void VerifyRootLookups()
    {
        Registry::Init();
        for (unsigned i = 0; i < 1000; ++i)
        {
            Add();
        }
        SceneHierarchy::Update();
        GpuSceneChanges::Take();
        size_t lookups = 0;
        EntityHierarchy::UpdateTransforms(ComponentManager::GetDenseEntities<TransformComponent>(), Pose,
            [&](EntityID entity) {
                ++lookups;
                return SceneHierarchy::Parent(entity);
            },
            [](EntityID) { Check(false, "idle root was notified"); });
        Check(lookups == 0, "unparented transforms performed parent lookups");
    }

    void Benchmark(unsigned count, unsigned stride, bool children)
    {
        Registry::Init();
        for (unsigned i = 0; i < count; ++i)
        {
            const auto id = Add();
            if (children && i % 10 != 0)
            {
                Check(SceneHierarchy::SetParent(id, i - i % 10), "benchmark parent");
            }
        }
        SceneHierarchy::Update();
        GpuSceneChanges::Take();
        // SystemManager initializes the history on the first tick. Don't time first-frame parent reconstruction.
        ComponentManager::ForEachComponent<TransformComponent>([](EntityID, TransformComponent& transform) {
            transform.PreviousWorldMatrix = transform.WorldMatrix;
            transform.HasPreviousWorld = true;
        });
        std::array<double, 101> samples{};
        const unsigned changed = stride == 0 ? 0 : (children ? count : count / stride);
        for (int pass = -8; pass < static_cast<int>(samples.size()); ++pass)
        {
            for (unsigned i = 0; stride != 0 && i < count; i += stride)
            {
                Pose(i).Position.x += 1;
                Pose(i).IsDirty = true;
            }
            const auto start = std::chrono::steady_clock::now();
            SceneHierarchy::Update();
            const auto elapsed = std::chrono::steady_clock::now() - start;
            Check(GpuSceneChanges::Take().Changed.size() == changed, "benchmark notification count");
            if (pass >= 0)
            {
                samples[pass] = std::chrono::duration<double, std::micro>(elapsed).count();
            }
        }
        std::sort(samples.begin(), samples.end());
        std::printf("n=%u children=%d stride=%u changed=%u median=%.1f us p95=%.1f us\n",
                    count, int(children), stride, changed, samples[50], samples[95]);
    }
}

int main(int argc, char** argv)
{
    VerifyHierarchy();
    if (argc == 2 && std::strcmp(argv[1], "--bench") == 0)
    {
        for (unsigned n : {1000u, 3000u, 15000u})
        {
            Benchmark(n, 0, false);
            Benchmark(n, 10, false);
            Benchmark(n, 1, false);
            Benchmark(n, 0, true);
            Benchmark(n, 10, true);
        }
    }
    else
    {
        VerifyRootLookups();
    }
    std::puts("hierarchy update regression passed");
}
