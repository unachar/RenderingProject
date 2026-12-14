// Standalone x64 test: compile this file, ecs.cpp and componentmanager.cpp with
// the project's Release includes, /O2 /Gy /Gw; link with user32.lib /OPT:REF. Pass --bench
// to time a forced cache miss (not entity setup, mutation, or a whole frame).
#include "pch.h"
#include "world.h"
#include "unaapi.h"
#include <random>

// No scene names or scripts are required by the AABB/OBB fixture.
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

    void Verify()
    {
        std::vector<EntityID> expected;
        for (EntityID id = 0; id < g_kMAX_ENTITIES; ++id)
        {
            if (Registry::IsAlive(id) && Registry::HasComponent(id, ComponentType::AABB) &&
                Registry::HasComponent(id, ComponentType::OBB))
            {
                expected.push_back(id);
            }
        }
        const auto direct = World::GetView<AABBComponent, OBBComponent>();
        const auto dynamic = Registry::GetEntitiesByType(ComponentType::OBB, ComponentType::AABB);
        Check(std::equal(expected.begin(), expected.end(), direct.begin(), direct.end()), "static query mismatch");
        Check(std::equal(expected.begin(), expected.end(), dynamic.begin(), dynamic.end()), "dynamic query mismatch");
    }

    void Populate(unsigned count, unsigned overlap, bool shuffled)
    {
        Registry::Init();
        std::vector<EntityID> ids(count * 2 - overlap);
        for (auto& id : ids)
        {
            id = Registry::CreateEntity();
            Check(id != g_kINVALID_ENTITY, "fixture exceeded capacity");
        }
        if (shuffled)
        {
            std::mt19937 rng(137);
            std::shuffle(ids.begin(), ids.end(), rng);
        }
        for (EntityID id : ids)
        {
            if (id < count)
            {
                Registry::AddComponent(id, ComponentType::AABB);
            }
            if (id >= count - overlap)
            {
                Registry::AddComponent(id, ComponentType::OBB);
            }
        }
        Verify();
    }

    void TestMutations()
    {
        Populate(g_kMAX_ENTITIES, g_kMAX_ENTITIES, true);
        const auto original = World::GetView<AABBComponent, OBBComponent>();
        const std::vector<EntityID> snapshot(original.begin(), original.end());
        Registry::AddComponent(3, ComponentType::MOVE);
        const auto hit = World::GetView<AABBComponent, OBBComponent>();
        Check(&*hit.begin() == &*original.begin(), "unrelated type invalidated query");

        for (EntityID id : {0u, 31u, 32u, 63u, 64u, 127u, 128u, g_kMAX_ENTITIES - 1})
        {
            Registry::RemoveComponent(id, ComponentType::AABB);
        }
        Verify();
        Check(std::equal(snapshot.begin(), snapshot.end(), original.begin(), original.end()), "lost prior buffer");
        Registry::AddComponent(0, ComponentType::AABB);
        Registry::RemoveComponent(127, ComponentType::OBB);
        Registry::DestroyEntity(65);
        Verify();
        Check(Registry::CreateEntity() == 65, "expected ID reuse");
        Registry::AddComponent(65, ComponentType::AABB, ComponentType::OBB);
        Registry::DestroyEntity(42);
        Check(Registry::RestoreEntity(42), "restore failed");
        Registry::AddComponent(42, ComponentType::AABB, ComponentType::OBB);
        Verify();
        Registry::Init();
        Verify();
    }

    void TestChangingSelectivity()
    {
        Populate(512, 0, false);
        // Move 128 to the end of the smaller active list. First match only the final candidate.
        Registry::RemoveComponent(128, ComponentType::AABB);
        Registry::AddComponent(128, ComponentType::AABB, ComponentType::OBB);
        Verify();
        const auto previous = World::GetView<AABBComponent, OBBComponent>();

        // A stale sparse estimate must not truncate a dense result. Include entire 64-ID ranges,
        // holes on both sides, a late match at 511 moved to slot 128, and a long run of initial misses.
        for (EntityID id = 64; id < 320; ++id)
        {
            Registry::AddComponent(id, ComponentType::OBB);
        }
        Registry::AddComponent(511, ComponentType::OBB);
        Verify();
        Check(previous.size() == 1 && *previous.begin() == 128, "sparse snapshot changed");

        for (EntityID id = 64; id < 320; ++id)
        {
            Registry::RemoveComponent(id, ComponentType::OBB);
        }
        Verify();
        Registry::RemoveComponent(511, ComponentType::OBB);
        Verify();
    }

    void Benchmark(unsigned count, unsigned overlap, bool shuffled)
    {
        const uint32_t mask = (1u << ComponentType::AABB) | (1u << ComponentType::OBB);
        const auto stamp = Registry::GetQueryStamp(ComponentType::AABB, ComponentType::OBB);
        Registry::QueryCacheEntry cache;
        const unsigned iterations = (std::max)(16u, 300000u / count);
        std::array<double, 9> samples{};
        uint64_t observed = 0;
        for (auto& sample : samples)
        {
            const auto start = std::chrono::steady_clock::now();
            for (unsigned i = 0; i < iterations; ++i)
            {
                cache.Stamp = UINT64_MAX;
                observed += Registry::GetCachedEntitiesDirect(cache, mask, stamp)->size();
            }
            const auto elapsed = std::chrono::steady_clock::now() - start;
            sample = std::chrono::duration<double, std::nano>(elapsed).count() / iterations;
        }
        Check(observed == uint64_t(overlap) * iterations * samples.size(), "benchmark count mismatch");
        std::sort(samples.begin(), samples.end());
        std::printf("%5u candidates %5u hits %s %10.1f ns/rebuild\n", count, overlap,
                    shuffled ? "shuffled" : "ordered ", samples[samples.size() / 2]);
    }
}

int main(int argc, char** argv)
{
    TestMutations();
    TestChangingSelectivity();
    const bool bench = argc == 2 && std::strcmp(argv[1], "--bench") == 0;
    auto run = [&](unsigned count, unsigned overlap, bool shuffled) {
        Populate(count, overlap, shuffled);
        if (bench)
        {
            Benchmark(count, overlap, shuffled);
        }
    };
    for (unsigned count : {32u, 63u, 64u, 65u, 128u, 256u, 512u, 4096u, g_kMAX_ENTITIES})
    {
        run(count, count, false);
        run(count, count, true);
    }
    for (unsigned overlap : {0u, 32u, 255u, 256u, 257u, 2048u})
    {
        run(8192, overlap, true);
    }
    std::puts("ECS query checks passed.");
}
