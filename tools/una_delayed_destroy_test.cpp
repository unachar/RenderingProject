// Standalone regression. Compile with Release x64 includes, /Gy /O2, ecs.cpp,
// unagameservices.cpp, componentmanager.cpp and world.cpp; link with /OPT:REF.
#include "pch.h"
#include "world.h"
#include "unagameservices.h"
#include "physicssystem.h"
#include "renderbenchmark.h"
#include "renderingvalidation.h"
#include "unaapi.h"

// Isolate startup defaults and renderer switches; the ECS and timers are real.
std::string Una::ApiCatalog::MakeDefaultScriptCode() { return {}; }
bool RenderBenchmark::IsEnabled() { return false; }
bool RenderingValidation::IsEnabled() { return false; }

// No physics backend is started in this test. Changing gravity would be unexpected.
void PhysicsSystem::SetGravity(const XMFLOAT3&) { std::abort(); }

int main()
{
    using namespace Una::GameServices;
    int failures = 0;
    auto check = [&](bool passed, const char* what) {
        if (!passed)
        {
            std::fprintf(stderr, "FAIL: %s\n", what);
            ++failures;
        }
    };

    Registry::Init();
    const EntityID first = Registry::CreateEntity();
    DestroyEntityAfter(first, 1.0f);
    AdvanceFrame(0.25f);
    Registry::DestroyEntity(first);
    const EntityID replacement = Registry::CreateEntity();
    check(replacement == first, "fixture must recycle the original ID");
    AdvanceFrame(0.75f);
    check(Registry::IsAlive(replacement), "new occupant survives old occupant's timer");

    Registry::Init();
    const EntityID restored = Registry::CreateEntity();
    DestroyEntityAfter(restored, 0.5f);
    Registry::DestroyEntity(restored);
    check(Registry::RestoreEntity(restored), "explicit restoration succeeds");
    AdvanceFrame(0.5f);
    check(Registry::IsAlive(restored), "restored occupant survives old timer");

    Registry::Init();
    DestroyEntityAfter(Registry::CreateEntity(), 0.5f);
    Registry::Init();
    const EntityID afterInit = Registry::CreateEntity();
    AdvanceFrame(0.5f);
    check(Registry::IsAlive(afterInit), "registry reset cannot revive timers");

    Registry::Init();
    const EntityID stop = Registry::CreateEntity();
    DestroyEntityAfter(stop, 0.25f);
    ResetPlaySession();
    AdvanceFrame(1.0f);
    check(Registry::IsAlive(stop), "play reset cancels timers");
    DestroyEntityAfter(stop, 1.0f);
    DestroyEntityAfter(stop, 0.5f);
    AdvanceFrame(0.25f);
    check(Registry::IsAlive(stop), "timer does not fire early");
    AdvanceFrame(0.25f);
    check(!Registry::IsAlive(stop), "earliest timer expires on time");
    const EntityID next = Registry::CreateEntity();
    AdvanceFrame(0.5f);
    check(Registry::IsAlive(next), "duplicate timer cannot destroy next occupant");
    Registry::Init();
    const EntityID immediate = Registry::CreateEntity();
    DestroyEntityAfter(g_kINVALID_ENTITY, 0.0f);
    DestroyEntityAfter(immediate, -1.0f);
    check(Registry::IsAlive(immediate), "non-positive delay is still deferred");
    AdvanceFrame(0.0f);
    check(!Registry::IsAlive(immediate), "non-positive delay expires next frame");
    Registry::Init();
    const EntityID stale = Registry::CreateEntity();
    const EntityID future = Registry::CreateEntity();
    const EntityID due = Registry::CreateEntity();
    DestroyEntityAfter(stale, 10.0f);
    DestroyEntityAfter(future, 0.5f);
    DestroyEntityAfter(due, 0.25f);
    DestroyEntityAfter(due, 0.25f);
    Registry::DestroyEntity(stale);
    AdvanceFrame(0.25f);
    check(Registry::IsAlive(future) && !Registry::IsAlive(due), "mixed batch dispatch");
    AdvanceFrame(0.25f);
    check(!Registry::IsAlive(future), "pending timer survives queue compaction");
    if (failures == 0)
        std::puts("UNA delayed destroy: PASS");
    return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
