// Standalone MSVC x64 regression: compile this file, physicssystem.cpp, ecs.cpp and componentmanager.cpp
// with Release includes, /O2 /Gy /Gw /EHsc; link user32.lib /OPT:REF /NODEFAULTLIB:DirectXTex.lib
// /NODEFAULTLIB:assimp-vc143-mt.lib. --bench times Update + TakeContactEvents, not a real physics solver.
#include "pch.h"
#include "world.h"
#include "projectmanager.h"
#include "physicssystem.h"
#include "modelmanager.h"
#include "unaapi.h"
#include <new>
#include <random>

namespace
{
    using Phase = PhysicsContactPhase;
    using Events = std::vector<PhysicsContactEvent>;
    using Pairs = std::remove_cvref_t<decltype(std::declval<PhysicsSystem>().GetTouchingPairs())>;

    std::vector<PhysicsContact> reports;
    float deltaTime = 1.0f / 60.0f;
    int failAfter = -1;
    bool failBackend = false;
    std::function<void()> observeBackend;
    size_t allocations = 0;
    unsigned steps = 0;
    size_t comparedEvents = 0;

    void Check(bool condition, const char* message)
    {
        if (!condition)
        {
            std::fprintf(stderr, "FAIL: %s\n", message);
            std::exit(1);
        }
    }

    // Only the report stream is synthetic. The actual ECS, fixed step, pair map and event queue are exercised.
    struct Backend final : IPhysicsBackend
    {
        const char* GetName() const override
        {
            return "fixture";
        }

        bool Init() override
        {
            return true;
        }

        void Shutdown() override {}

        bool IsAvailable() const override
        {
            return true;
        }

        void SetGravity(const XMFLOAT3&) override {}

        void Step(float) override {}

        PhysicsBodyHandle CreateBody(const PhysicsBodyDesc&) override
        {
            return 1;
        }

        void DestroyBody(PhysicsBodyHandle) override {}

        PhysicsMeshDebugWire ReadMeshDebugWire(PhysicsBodyHandle) const override
        {
            std::abort();
        }

        bool GetBodyTransform(PhysicsBodyHandle, PhysicsTransform&) const override
        {
            std::abort();
        }

        void SetBodyTransform(PhysicsBodyHandle, const PhysicsTransform&, bool) override
        {
            std::abort();
        }

        bool GetBodyVelocity(PhysicsBodyHandle, XMFLOAT3&, XMFLOAT3&) const override
        {
            std::abort();
        }

        void SetBodyVelocity(PhysicsBodyHandle, const XMFLOAT3&, const XMFLOAT3&) override {}

        PhysicsJointHandle CreateJoint(const PhysicsJointDesc&) override
        {
            std::abort();
        }

        void DestroyJoint(PhysicsJointHandle) override
        {
            std::abort();
        }

        void GetActiveContacts(std::vector<PhysicsContact>& output) const override
        {
            if (observeBackend)
            {
                observeBackend();
            }
            output.insert(output.end(), reports.begin(), reports.end());
            if (failBackend)
            {
                throw 42;
            }
        }
    };

    PhysicsContact Contact(uint64_t first, uint64_t second, float sample, bool trigger = false)
    {
        return {first, second, {sample, -sample, 0.0f}, {-0.0f, sample, -1.0f}, trigger};
    }

    bool Same(const PhysicsContactEvent& a, const PhysicsContactEvent& b)
    {
        return a.Phase == b.Phase && a.IsTrigger == b.IsTrigger && a.EntityA == b.EntityA && a.EntityB == b.EntityB &&
               std::memcmp(&a.Point, &b.Point, sizeof(a.Point)) == 0 &&
               std::memcmp(&a.Normal, &b.Normal, sizeof(a.Normal)) == 0;
    }

    // Independent reference: build a fresh map each step and retain only the first sample of each key.
    struct Reference
    {
        Pairs previous;
        Events pending;

        void Step()
        {
            Pairs current;
            auto owner = [](uint64_t data) {
                return static_cast<EntityID>((data & 0x80000000ull) ? data >> 32 : data);
            };
            for (const auto& contact : reports)
            {
                const auto a = owner(contact.UserDataA);
                const auto b = owner(contact.UserDataB);
                if (a == b)
                {
                    continue;
                }
                const auto& n = contact.Normal;
                const auto normal = a < b ? n : XMFLOAT3{-n.x, -n.y, -n.z};
                const PhysicsContactEvent event{Phase::Enter,   contact.IsTrigger, std::min(a, b),
                                                std::max(a, b), contact.Point,     normal};
                current.try_emplace({event.EntityA, event.EntityB, event.IsTrigger}, event);
            }
            for (const auto& [key, event] : current)
            {
                if (pending.size() < 65536)
                {
                    pending.push_back(event);
                    pending.back().Phase = previous.contains(key) ? Phase::Stay : Phase::Enter;
                }
            }
            for (const auto& [key, event] : previous)
            {
                if (!current.contains(key) && pending.size() < 65536)
                {
                    pending.push_back(event);
                    pending.back().Phase = Phase::Exit;
                }
            }
            previous = std::move(current);
        }

        void VerifyPairs(const PhysicsSystem& system) const
        {
            const auto& actual = system.GetTouchingPairs();
            Check(actual.size() == previous.size(), "pair count");
            auto it = actual.begin();
            for (const auto& [key, event] : previous)
            {
                Check(it->first == key && Same(it->second, event), "published pair snapshot");
                ++it;
            }
        }

        void Drain(PhysicsSystem& system)
        {
            Events delivered;
            system.TakeContactEvents(delivered);
            Check(std::equal(delivered.begin(), delivered.end(), pending.begin(), pending.end(), Same),
                  "event count, ordering, phase or representative changed");
            comparedEvents += delivered.size();
            pending.clear();
        }

        void Tick(PhysicsSystem& system)
        {
            system.Update();
            Check(system.GetLastSubStepCount() == 1, "expected one fixed step");
            Step();
            VerifyPairs(system);
            ++steps;
        }
    };

    void Verify(PhysicsSystem& system)
    {
        Reference ref;
        system.SetFixedUpdateListener([&](float) {
            ref.VerifyPairs(system);
        });
        observeBackend = [&] {
            ref.VerifyPairs(system);
        };
        constexpr uint64_t bone = (5ull << 32) | 0x80000003ull;
        reports = {Contact(6, 3, 1), Contact(bone, 5, 2),    Contact(0, 2, 3),
                   Contact(3, 6, 4), Contact(6, 3, 5, true), Contact(1, bone, 6)};
        ref.Tick(system);
        reports = {Contact(3, 6, 7, true), Contact(2, 0, 8), Contact(3, 6, 9), Contact(6, 3, 10)};
        ref.Tick(system);
        reports = {Contact(6, 3, 11), Contact(6, 3, 12), Contact(3, 6, 13, true)};
        ref.Tick(system);
        ref.Drain(system);

        // Only the published pairs and pending events are transactional. Retry with no extra elapsed time.
        auto interruptStep = [&](bool backend, int successfulAllocations) {
            failBackend = backend;
            failAfter = successfulAllocations;
            try
            {
                system.Update();
                Check(false, "expected injected failure");
            }
            catch (int value)
            {
                Check(backend && value == 42, "unexpected backend error");
            }
            catch (const std::bad_alloc&)
            {
                Check(!backend, "unexpected allocation failure");
            }
            failBackend = false;
            failAfter = -1;
            ref.VerifyPairs(system);
            ref.Drain(system);
            deltaTime = 0.0f;
        };
        reports = {Contact(3, 6, 14), Contact(3, 6, 15)};
        interruptStep(true, -1);
        interruptStep(false, 0); // Pending queue growth, with no new pairs.
        ref.Tick(system);
        deltaTime = 1.0f / 60.0f;

        // Retain one undelivered event. Fail each MSVC allocation in turn: staging map sentinel,
        // first and second new nodes, then pending queue growth. No change to the published sample.
        reports = {Contact(6, 3, 16), Contact(5, 7, 17), Contact(8, 9, 18)};
        for (int allowed = 0; allowed < 4; ++allowed)
        {
            interruptStep(false, allowed);
        }
        ref.Tick(system);
        deltaTime = 1.0f / 60.0f;
        ref.Drain(system);

        std::mt19937 random(4271);
        for (unsigned i = 0; i < 500; ++i)
        {
            if (i % 4 == 0)
            {
                reports.clear();
                const size_t count = random() % 201;
                for (size_t j = 0; j < count; ++j)
                {
                    const auto a = random() % 30;
                    const auto b = random() % 30;
                    reports.push_back(Contact(a, b, static_cast<float>(j), random() % 2 != 0));
                }
            }
            else if (!reports.empty())
            {
                std::shuffle(reports.begin(), reports.end(), random);
                reports.resize(reports.size() - random() % reports.size());
                reports.front().Point.x = static_cast<float>(i);
            }
            ref.Tick(system);
            if (i % 5 == 0)
            {
                ref.Drain(system);
            }
        }
        reports.clear();
        ref.Tick(system);
        ref.Drain(system);

        // Leave one queue slot, cross the cap in a shrinking step, then mutate the map while full.
        for (unsigned i = 1; i < 4096; ++i)
        {
            reports.push_back(Contact(0, i, static_cast<float>(i)));
        }
        ref.Tick(system);
        reports.push_back(Contact(0, 4096, 4096));
        for (unsigned i = 0; i < 15; ++i)
        {
            ref.Tick(system);
        }
        Check(ref.pending.size() == 65535, "pending cap boundary");
        reports.pop_back();
        ref.Tick(system);
        reports.erase(reports.begin());
        ref.Tick(system);
        reports = {Contact(10000, 9, 22)};
        ref.Tick(system);
        Check(ref.pending.size() == 65536, "pending cap fixture");
        ref.Drain(system);
        reports.clear();
        ref.Tick(system);
        ref.Drain(system);
        system.SetFixedUpdateListener({});
        observeBackend = {};
    }

    size_t Benchmark(PhysicsSystem& system, unsigned count, bool timed, unsigned churn = 0, unsigned duplicates = 1,
                     bool dropCapacity = false)
    {
        reports.clear();
        for (unsigned i = 1; i <= count; ++i)
        {
            for (unsigned j = 0; j < duplicates; ++j)
            {
                reports.push_back(Contact(0, i, static_cast<float>(i + j)));
            }
        }
        std::shuffle(reports.begin(), reports.end(), std::mt19937{83});
        Events events;
        auto tick = [&] {
            for (unsigned i = 0; i < churn; ++i)
            {
                reports[i].UserDataB ^= 8192;
            }
            system.Update();
            system.TakeContactEvents(events);
            Check(events.size() == count + churn || events.size() == count, "benchmark count");
            if (dropCapacity)
            {
                Events{}.swap(events);
            }
        };
        system.ResetSimulation();
        for (unsigned i = 0; i < 5; ++i)
        {
            tick();
        }
        const auto before = allocations;
        tick();
        const auto used = allocations - before;
        std::printf("%5u pairs, %4u churn, x%u, %s: %zu allocations/step", count, churn, duplicates,
                    dropCapacity ? "fresh" : "reuse", used);
        if (timed)
        {
            std::array<double, 9> samples{};
            const unsigned iterations = std::max(8u, 50000u / std::max(count, 1u));
            for (auto& sample : samples)
            {
                const auto start = std::chrono::steady_clock::now();
                for (unsigned i = 0; i < iterations; ++i)
                {
                    tick();
                }
                const auto duration = std::chrono::steady_clock::now() - start;
                sample = std::chrono::duration<double, std::micro>(duration).count() / iterations;
            }
            std::sort(samples.begin(), samples.end());
            std::printf(", %.3f us/step", samples[samples.size() / 2]);
        }
        std::puts("");
        return used;
    }
}

// Count ordinary C++ heap allocations in this single-threaded executable only.
void* operator new(size_t bytes)
{
    ++allocations;
    if (failAfter != 0)
    {
        if (failAfter > 0)
        {
            --failAfter;
        }
        if (auto* ptr = std::malloc(std::max<size_t>(bytes, 1)))
        {
            return ptr;
        }
    }
    throw std::bad_alloc{};
}

void operator delete(void* ptr) noexcept
{
    std::free(ptr);
}

void operator delete(void* ptr, size_t) noexcept
{
    std::free(ptr);
}

float World::GetRawDeltaTime()
{
    return deltaTime;
}

void World::UnregisterName(EntityID) {}

void ProjectManager::Play()
{
    s_State = ProjectPlayState::Playing;
    ++s_PlaySession;
}

std::string Una::ApiCatalog::MakeDefaultScriptCode()
{
    return {};
}

std::unique_ptr<IPhysicsBackend> CreateBulletPhysicsBackend()
{
    return std::make_unique<Backend>();
}

std::unique_ptr<IPhysicsBackend> CreateJoltPhysicsBackend()
{
    return {};
}

std::unique_ptr<IPhysicsBackend> CreatePhysXPhysicsBackend()
{
    return {};
}

StaticModelResource* ModelManager::GetStaticModel(int)
{
    std::abort();
}

AnimationModelResource* ModelManager::GetAnimModel(int)
{
    std::abort();
}

bool AnimationModelResource::GetBoneGlobalTransform(const string&, XMFLOAT4X4&)
{
    std::abort();
}

bool AnimationModelResource::GetBoneBindGlobalTransform(const string&, XMFLOAT4X4&)
{
    std::abort();
}

bool AnimationModelResource::SetBoneGlobalTransform(const string&, const XMFLOAT4X4&, bool)
{
    std::abort();
}

void AnimationModelResource::CommitPhysicsPose()
{
    std::abort();
}

int main(int argc, char** argv)
{
    Registry::Init();
    const EntityID id = Registry::CreateEntity();
    Registry::AddComponent(id, ComponentType::PHYSICS, ComponentType::TRANSFORM);
    auto& body = ComponentManager::GetComponentUnchecked<PhysicsComponent>(id);
    body.UsePhysics = true;
    body.BodyType = PhysicsBodyType::Static;
    ProjectManager::Play();
    PhysicsSystem system;
    system.Init();
    Verify(system);
    std::printf("%u steps, %zu events matched reference.\n", steps, comparedEvents);
    const bool timed = argc == 2 && std::strcmp(argv[1], "--bench") == 0;
    size_t total = 0;
    for (unsigned count : {0u, 1u, 32u, 3000u})
    {
        total += Benchmark(system, count, timed);
    }
    if (timed)
    {
        Benchmark(system, 3000, timed, 0, 1, true);
        Benchmark(system, 3000, timed, 150);
        Benchmark(system, 3000, timed, 3000);
        Benchmark(system, 375, timed, 0, 8);
    }
    system.Uninit();
    Check(total == 0, "stable pairs must reuse storage after warmup");
}
