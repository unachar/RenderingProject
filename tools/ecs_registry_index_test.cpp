// Standalone x64: build with ecs.cpp and componentmanager.cpp, Release includes,
// /O2 /Gy /Gw; link user32.lib /OPT:REF /NODEFAULTLIB:DirectXTex.lib.
#include "pch.h"
#include "world.h"
#include "unaapi.h"

void World::UnregisterName(EntityID) {}
std::string Una::ApiCatalog::MakeDefaultScriptCode() { return {}; }

static_assert(std::is_same_v<EntityID, uint32_t>);
static_assert(std::is_same_v<decltype(Registry::EntityRef::Id), EntityID>);
static_assert(std::is_same_v<decltype(Registry::EntityRef::Generation), uint64_t>);
static_assert(std::is_same_v<decltype(Registry::GetActiveEntities(ComponentType::AABB)),
                             const std::vector<EntityID>&>);

namespace
{
    void Check(bool ok, const char* reason)
    {
        if (!ok)
        {
            std::fprintf(stderr, "FAIL: %s\n", reason);
            std::exit(1);
        }
    }

    void VerifyLists(const std::vector<EntityID>& aabbs, const std::vector<EntityID>& obbs)
    {
        Check(aabbs == Registry::GetActiveEntities(ComponentType::AABB), "AABB active order");
        Check(obbs == Registry::GetActiveEntities(ComponentType::OBB), "OBB active order");
        Check(aabbs == ComponentManager::GetDenseEntities<AABBComponent>(), "AABB dense order");
        Check(obbs == ComponentManager::GetDenseEntities<OBBComponent>(), "OBB dense order");
        std::vector<EntityID> sortedAabbs(aabbs);
        std::vector<EntityID> sortedObbs(obbs);
        std::sort(sortedAabbs.begin(), sortedAabbs.end());
        std::sort(sortedObbs.begin(), sortedObbs.end());
        std::vector<EntityID> both;
        std::set_intersection(sortedAabbs.begin(), sortedAabbs.end(), sortedObbs.begin(), sortedObbs.end(),
                              std::back_inserter(both));
        const auto direct = World::GetView<AABBComponent, OBBComponent>();
        const auto dynamic = Registry::GetEntitiesByType(ComponentType::AABB, ComponentType::OBB);
        Check(std::equal(direct.begin(), direct.end(), both.begin(), both.end()), "typed query order/content");
        Check(std::equal(dynamic.begin(), dynamic.end(), both.begin(), both.end()), "dynamic query order/content");
    }

    void VerifySceneDestroy(bool retarget)
    {
        Registry::Init();
        for (EntityID i = 0; i < 516; ++i)
        {
            Registry::AddComponent(Registry::CreateEntity(), ComponentType::NAME, ComponentType::TRANSFORM,
                                   ComponentType::MESH, ComponentType::AABB, ComponentType::MATERIAL,
                                   ComponentType::ANIMATION_MODEL);
        }
        auto gaze = [](EntityID owner) -> LookAtRuntime& {
            return ComponentManager::GetComponentUnchecked<AnimationModelComponent>(owner).LookAt;
        };
        for (EntityID id : {512u, 513u, 514u, 515u})
        {
            auto& look = gaze(id);
            look.Active = true;
            look.Tracking = id != 513;
            look.Owner = 0; // A copied pose can still refer to an old owner.
            look.Target = id == 512 ? 515 : 159;
            look.State.Angles[1].Yaw = 9.0f;
        }
        bool released = false;
        if (retarget)
        {
            // A deleter observes the exact cancellation boundary and creates new bindings.
            gaze(514).Target = 168;
            ComponentManager::GetComponentUnchecked<AnimationModelComponent>(159).PoseOwner =
                std::shared_ptr<AnimationModelResource>(nullptr, [&](AnimationModelResource*) {
                    Check(!gaze(515).Tracking && gaze(514).Tracking && gaze(514).Target == 168, "early or late gaze clear");
                    gaze(514).Target = 167;
                    gaze(515).Tracking = true;
                    gaze(515).Target = 166;
                    released = true;
                });
        }
        std::vector<EntityID> ids{g_kINVALID_ENTITY, g_kMAX_ENTITIES, 800, 0, 0};
        std::vector<EntityID> expected;
        for (EntityID id = 0; id < 512; ++id)
        {
            ids.push_back(id);
            expected.push_back(id);
        }
        GpuSceneChanges::Take();
        Registry::DestroySceneEntities(ids);
        const auto changes = GpuSceneChanges::Take();
        Check(changes.Destroyed == expected && changes.Changed.empty() && released == retarget, "scene removal order");
        Check(gaze(512).Tracking && gaze(512).Target == 515 && !gaze(513).Tracking && gaze(513).Target == 159,
              "excluded target or nontracking gaze changed");
        for (EntityID id : {514u, 515u})
        {
            const auto& look = gaze(id);
            Check(!look.Tracking && look.Target == g_kINVALID_ENTITY && look.Active && look.State.Angles[1].Yaw == 9.0f,
                  "swapped owner, deleted target or eased return state");
        }
        for (EntityID id : expected)
        {
            Check(Registry::CreateEntity() == id, "scene FIFO reuse");
        }
    }

    void VerifyCapacity()
    {
        Registry::Init();
        constexpr auto last = g_kMAX_ENTITIES - 1;
        std::vector<EntityID> aabbs;
        std::vector<EntityID> obbs;
        for (EntityID i = 0; i < g_kMAX_ENTITIES; ++i)
        {
            const EntityID id = Registry::CreateEntity();
            Check(id == i, "maximum sequential capacity");
            Registry::AddComponent(id, ComponentType::AABB, ComponentType::OBB);
            aabbs.push_back(id);
            obbs.push_back(id);
        }
        Check(Registry::CreateEntity() == g_kINVALID_ENTITY, "entity capacity unchanged");
        VerifyLists(aabbs, obbs);
        const auto querySnapshot = World::GetView<AABBComponent, OBBComponent>();
        const auto oldOwner = Registry::GetEntityRef(last);
        GpuSceneChanges::Take();

        // The largest dense index moves to the first slot, is removed again, then reuses the final slot.
        Registry::RemoveComponent(0, ComponentType::AABB);
        aabbs.front() = aabbs.back();
        aabbs.pop_back();
        VerifyLists(aabbs, obbs);
        Check(querySnapshot.size() == g_kMAX_ENTITIES && *querySnapshot.begin() == 0, "snapshot buffer lost");
        Registry::RemoveComponent(last, ComponentType::AABB);
        aabbs.front() = aabbs.back();
        aabbs.pop_back();
        Registry::AddComponent(0, ComponentType::AABB);
        aabbs.push_back(0);
        Registry::AddComponent(last, ComponentType::AABB);
        aabbs.push_back(last);
        VerifyLists(aabbs, obbs);
        const auto componentChanges = GpuSceneChanges::Take();
        Check(componentChanges.Changed == GpuSceneChanges::ChangeList{
                  {0, GpuSceneDirtyFlags::All}, {last, GpuSceneDirtyFlags::All}},
              "GPU notifications changed");

        Registry::DestroyEntity(last);
        aabbs.pop_back();
        obbs.pop_back();
        Registry::DestroyEntity(1);
        aabbs[1] = aabbs.back();
        aabbs.pop_back();
        obbs[1] = obbs.back();
        obbs.pop_back();
        VerifyLists(aabbs, obbs);
        Check(!Registry::IsCurrent(oldOwner) && Registry::RestoreEntity(last), "restore of final ID");
        Registry::AddComponent(last, ComponentType::AABB, ComponentType::OBB);
        aabbs.push_back(last);
        obbs.push_back(last);
        Check(Registry::CreateEntity() == 1, "FIFO skips an explicitly restored ID");
        Registry::AddComponent(1, ComponentType::AABB, ComponentType::OBB);
        aabbs.push_back(1);
        obbs.push_back(1);
        Check(!Registry::IsCurrent(oldOwner) && Registry::CreateEntity() == g_kINVALID_ENTITY,
              "restoration generation or capacity");
        VerifyLists(aabbs, obbs);
        const auto entityChanges = GpuSceneChanges::Take();
        Check(entityChanges.Destroyed == std::vector<EntityID>{last, 1} &&
                  entityChanges.Changed == GpuSceneChanges::ChangeList{
                      {1, GpuSceneDirtyFlags::All}, {last, GpuSceneDirtyFlags::All}},
              "destroy and reuse notifications changed");

        const auto resetReference = Registry::GetEntityRef(0);
        Registry::Init();
        VerifyLists({}, {});
        Check(GpuSceneChanges::Take().ResetScene && Registry::CreateEntity() == 0, "clear and reuse after world reset");
        Check(!Registry::IsCurrent(resetReference), "reset preserved stale generation");
        Registry::AddComponent(0, ComponentType::OBB);
        Registry::AddComponent(0, ComponentType::OBB); // no duplicate index
        Registry::RemoveComponent(g_kINVALID_ENTITY, ComponentType::OBB);
        VerifyLists({}, {0});
        Registry::DestroyEntity(0);
        VerifyLists({}, {});
    }
}

int main()
{
    VerifyCapacity();
    VerifySceneDestroy(false);
    VerifySceneDestroy(true);
    std::puts("Registry index capacity and mutation checks passed.");
}
