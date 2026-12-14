// Standalone x64: build with ecs.cpp, componentmanager.cpp, transformsystem.cpp and the project's Release
// includes, /O2 /Gy /Gw, user32.lib /OPT:REF /NODEFAULTLIB:DirectXTex.lib.
// --bench times only SceneHierarchy::Update (eight warmups, then 101 samples).
#include "pch.h"
#include "world.h"
#include "scenehierarchy.h"
#include "transformsystem.h"
#include "unaapi.h"
#include <bit>
#include <random>

void World::UnregisterName(EntityID) {}
std::string Una::ApiCatalog::MakeDefaultScriptCode() { return {}; }

namespace
{
    using UpdateFn = void (*)();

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

    void UpdateRuntime()
    {
        TransformSystem{}.Update();
    }

    void Step(UpdateFn update, std::initializer_list<EntityID> expected)
    {
        update();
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

    void VerifyHierarchy(UpdateFn update)
    {
        Registry::Init();
        const auto leaf = Add(), root = Add(), branch = Add();
        Check(SceneHierarchy::SetParent(leaf, branch) && SceneHierarchy::SetParent(branch, root), "parenting");
        GpuSceneChanges::Take();
        Step(update, {leaf, root, branch});
        Step(update, {});
        const auto saved = Pose(branch);
        Pose(root).Position.x = 3;
        Pose(root).IsDirty = true;
        Pose(root).HasPreviousWorld = true;
        Pose(root).PreviousWorldMatrix = Pose(root).WorldMatrix;
        Step(update, {leaf, root, branch});
        Check(Pose(leaf).WorldMatrix._41 == 3 && Pose(root).PreviousWorldMatrix._41 == 0, "inheritance/history");

        // Restoring a saved child changes its parent frame, even when the parent itself is clean.
        Pose(branch) = saved;
        Step(update, {branch});
        Check(Pose(branch).WorldMatrix._41 == 3 && Pose(leaf).WorldMatrix._41 == 3, "restore parent frame");
        Check(SceneHierarchy::SetParent(leaf, root), "reparent");
        Pose(leaf).Position.y = 7;
        Pose(leaf).IsDirty = true;
        Step(update, {leaf});
        Check(Pose(leaf).WorldMatrix._42 == 7, "dirty child with stationary parent");
        Registry::DestroyEntity(root);
        GpuSceneChanges::Take();
        Step(update, {});
        Check(!Pose(leaf).HasParentWorld && Pose(leaf).Parent == g_kINVALID_ENTITY &&
                  !Pose(branch).HasParentWorld && Pose(branch).Parent == g_kINVALID_ENTITY, "orphan cleanup");
        Check(Registry::RestoreEntity(root), "restore entity");
        Registry::AddComponent(root, ComponentType::TRANSFORM);
        GpuSceneChanges::Take();
        Step(update, {root});
        Check(Pose(leaf).WorldMatrix._41 == 3, "restored id inherited a stale edge");

        Pose(leaf).HasParentWorld = true;
        Pose(branch).Parent = g_kMAX_ENTITIES;
        Step(update, {});
        Check(!Pose(leaf).HasParentWorld && Pose(branch).Parent == g_kINVALID_ENTITY, "invalid parent frame");
        Pose(leaf).Parent = branch;
        Pose(branch).Parent = leaf;
        Step(update, {});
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

    void VerifySparseWork(unsigned childCount)
    {
        constexpr unsigned count = 3000;
        Registry::Init();
        for (unsigned i = 0; i < count; ++i)
        {
            const auto id = Add();
            if (i != 0 && i <= childCount)
            {
                Check(SceneHierarchy::SetParent(id, 0), "worklist fixture parent");
            }
        }
        SceneHierarchy::Update();
        GpuSceneChanges::Take();
        ComponentManager::ForEachComponent<TransformComponent>([](EntityID, TransformComponent& transform) {
            transform.HasPreviousWorld = true;
        });

        size_t sparseReads = 0;
        size_t denseReads = 0;
        auto sparseAt = [&](EntityID id) -> TransformComponent& {
            ++sparseReads;
            return Pose(id);
        };
        auto denseAt = [&](size_t index) -> TransformComponent& {
            ++denseReads;
            return ComponentStorage<TransformComponent>::DenseData()[index];
        };
        const auto notify = [](EntityID) {
            Check(false, "clean transform notified");
        };
        const auto& ids = ComponentManager::GetDenseEntities<TransformComponent>();
        EntityHierarchy::UpdateTransforms(ids, sparseAt, SceneHierarchy::Parent, notify, denseAt,
                                          SceneHierarchy::HasTransform);
        Check(sparseReads == childCount * 3u, "runtime spent sparse lookups reading roots");
        Check(denseReads == count, "first pass did not read each dense transform exactly once");
    }

    void Mix(uint64_t& hash, uint32_t value)
    {
        hash = (hash ^ value) * 1099511628211ull;
    }

    void Mix(uint64_t& hash, const XMFLOAT3& value)
    {
        Mix(hash, std::bit_cast<uint32_t>(value.x));
        Mix(hash, std::bit_cast<uint32_t>(value.y));
        Mix(hash, std::bit_cast<uint32_t>(value.z));
    }

    void Mix(uint64_t& hash, const XMFLOAT4X4& matrix)
    {
        for (const auto& row : matrix.m)
        {
            for (float value : row)
            {
                Mix(hash, std::bit_cast<uint32_t>(value));
            }
        }
    }

    void TraceStep(UpdateFn update, uint64_t& hash)
    {
        update();
        // Verify insertion order as well as the public dirty list that Take sorts by ID.
        const auto& queued = GpuSceneChanges::Pending().Changed;
        Mix(hash, static_cast<uint32_t>(queued.size()));
        for (const auto& [entity, flags] : queued)
        {
            Mix(hash, entity);
            Mix(hash, static_cast<uint32_t>(flags));
        }
        GpuSceneChanges::Take();
        for (const auto entity : ComponentManager::GetDenseEntities<TransformComponent>())
        {
            const auto& pose = Pose(entity);
            Mix(hash, entity);
            Mix(hash, pose.Parent);
            Mix(hash, pose.IsDirty);
            Mix(hash, pose.HasParentWorld);
            Mix(hash, pose.HasPreviousWorld);
            Mix(hash, pose.HasAffineWorld);
            Mix(hash, pose.Position);
            Mix(hash, pose.Rotation);
            Mix(hash, pose.Scale);
            Mix(hash, pose.AffinePosition);
            Mix(hash, pose.AffineRotation);
            Mix(hash, pose.AffineScale);
            Mix(hash, pose.WorldMatrix);
            Mix(hash, pose.PreviousWorldMatrix);
            Mix(hash, pose.ParentWorldMatrix);
        }
    }

    void TraceMutations(UpdateFn update, uint64_t& hash, unsigned seed)
    {
        constexpr unsigned count = 768;
        Registry::Init();
        for (unsigned i = 0; i < count; ++i)
        {
            Add();
        }
        std::mt19937 random(seed);
        auto sample = [&]() {
            return static_cast<float>(int(random() % 513u) - 256) * (1.0f / 64.0f);
        };
        for (unsigned i = 0; i < 1440; ++i)
        {
            const EntityID id = random() % count;
            const EntityID parent = random() % count;
            const auto action = random() % 10;
            if (action == 0)
            {
                Registry::DestroyEntity(id);
            }
            else if (!Registry::IsAlive(id))
            {
                Check(Registry::RestoreEntity(id), "restore destroyed ID");
                Registry::AddComponent(id, ComponentType::TRANSFORM);
            }
            else if (!ComponentManager::HasComponent<TransformComponent>(id))
            {
                Registry::AddComponent(id, ComponentType::TRANSFORM);
            }
            else
            {
                auto& pose = Pose(id);
                switch (action)
                {
                    case 1:
                        Registry::RemoveComponent(id, ComponentType::TRANSFORM);
                        break;
                    case 2:
                        pose.Parent = parent;
                        break;
                    case 3:
                        pose.Parent = id; // Malformed cycle.
                        break;
                    case 4:
                        pose.Parent = g_kMAX_ENTITIES + parent;
                        break;
                    case 5:
                        SceneHierarchy::SetParent(id, parent);
                        break;
                    case 6:
                        SceneHierarchy::SetParent(id, g_kINVALID_ENTITY);
                        pose.HasParentWorld = true; // Simulate a stale restored frame.
                        break;
                    case 7:
                        pose.PreviousWorldMatrix = pose.WorldMatrix;
                        pose.HasPreviousWorld = !pose.HasPreviousWorld;
                        break;
                    default:
                        pose.Position = {sample(), sample(), sample()};
                        pose.Rotation = {sample(), sample(), sample()};
                        pose.Scale = {sample(), sample(), sample()};
                        pose.IsDirty = true;
                        break;
                }
            }
            if (i % 3 == 0)
            {
                GpuSceneChanges::Take();
                TraceStep(update, hash);
            }
        }
    }

    void TraceDeepCycle(UpdateFn update, uint64_t& hash)
    {
        constexpr unsigned count = 4096;
        Registry::Init();
        for (unsigned i = 0; i < count; ++i)
        {
            Add();
        }
        for (EntityID id = 0; id + 1 < count; ++id)
        {
            Pose(id).Parent = id + 1;
            Pose(id).Position = {1, 2, 3};
        }
        GpuSceneChanges::Take();
        TraceStep(update, hash);
        Pose(count - 1).Position.x = 2;
        Pose(count - 1).IsDirty = true;
        TraceStep(update, hash);
        Pose(count - 1).Parent = count / 2;
        TraceStep(update, hash);
        Registry::DestroyEntity(count / 2);
        GpuSceneChanges::Take();
        TraceStep(update, hash);
        Check(Add() == count / 2, "FIFO entity reuse in deep chain");
        GpuSceneChanges::Take();
        TraceStep(update, hash);
    }

    void VerifyRuntimeParity()
    {
        auto trace = [](UpdateFn update) {
            uint64_t hash = 1469598103934665603ull;
            for (auto seed : {302u, 7291u, 91566u, 1200403u})
            {
                TraceMutations(update, hash, seed);
            }
            TraceDeepCycle(update, hash);
            return hash;
        };
        const uint64_t manual = trace(SceneHierarchy::Update);
        const uint64_t runtime = trace(UpdateRuntime);
        Check(manual == runtime, "runtime pose, notification order or cycle recovery differs from manual path");
        std::printf("Manual/runtime parity: 1,925 updates (5,760 mutations), hash %016llx\n",
                    static_cast<unsigned long long>(runtime));
    }

    void Benchmark(UpdateFn update, const char* name, unsigned count, unsigned childStride, unsigned dirtyStride)
    {
        Registry::Init();
        for (unsigned i = 0; i < count; ++i)
        {
            const auto id = Add();
            if (childStride != 0 && i != 0 && i % childStride != 0)
            {
                Check(SceneHierarchy::SetParent(id, i - i % childStride), "benchmark parent");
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
        const unsigned changed = dirtyStride == 0 ? 0 : (childStride != 0 ? count : count / dirtyStride);
        for (int pass = -8; pass < static_cast<int>(samples.size()); ++pass)
        {
            for (unsigned i = 0; dirtyStride != 0 && i < count; i += dirtyStride)
            {
                Pose(i).Position.x += 1;
                Pose(i).IsDirty = true;
            }
            const auto start = std::chrono::steady_clock::now();
            update();
            const auto elapsed = std::chrono::steady_clock::now() - start;
            Check(GpuSceneChanges::Take().Changed.size() == changed, "benchmark notification count");
            if (pass >= 0)
            {
                samples[pass] = std::chrono::duration<double, std::micro>(elapsed).count();
            }
        }
        std::sort(samples.begin(), samples.end());
        std::printf("%s n=%u group=%u dirty-stride=%u changed=%u median=%.1f us p95=%.1f us\n", name, count,
                    childStride, dirtyStride, changed, samples[50], samples[95]);
    }
}

int main(int argc, char** argv)
{
    VerifyHierarchy(SceneHierarchy::Update);
    VerifyHierarchy(UpdateRuntime);
    VerifyRuntimeParity();
    VerifySparseWork(0);
    VerifySparseWork(1);
    VerifySparseWork(127);
    VerifySparseWork(128);
    VerifySparseWork(129);
    VerifySparseWork(2999);
    if (argc == 2 && std::strcmp(argv[1], "--bench") == 0)
    {
        for (unsigned n : {1000u, 3000u, 15000u})
        {
            auto compare = [n](unsigned childStride, unsigned dirtyStride) {
                Benchmark(SceneHierarchy::Update, "manual", n, childStride, dirtyStride);
                Benchmark(UpdateRuntime, "runtime", n, childStride, dirtyStride);
            };
            compare(0, 0);
            compare(0, 10);
            compare(0, 1);
            compare(10, 0);
            compare(10, 10);
        }
    }
    else
    {
        VerifyRootLookups();
    }
    std::puts("hierarchy update regression passed");
}
