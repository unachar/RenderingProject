// Standalone x64: compile with ecs.cpp, componentmanager.cpp and movementsystem.cpp
// using the project's Release includes, /O2 /Gy /Gw; link user32.lib /OPT:REF.
// --bench times only MovementSystem + SceneHierarchy + draining the CPU change queue.
#include "pch.h"
#include "world.h"
#include "camera.h"
#include "movementsystem.h"
#include "scenehierarchy.h"
#include "unaapi.h"

namespace
{
    float deltaTime = 1.0f / 60.0f;
    EntityID activeCamera = g_kINVALID_ENTITY;
}

float World::GetDeltaTime() { return deltaTime; }
EntityID Camera::GetCameraEntity() { return activeCamera; }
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

    template <typename T> T& Get(EntityID id) { return ComponentManager::GetComponentUnchecked<T>(id); }

    EntityID AddMover()
    {
        const auto id = Registry::CreateEntity();
        Check(id != g_kINVALID_ENTITY, "fixture capacity");
        Registry::AddComponent(id, ComponentType::INPUT_CTRL, ComponentType::MOVE, ComponentType::TRANSFORM);
        Get<InputComponent>(id).IsActive = true;
        Get<MoveComponent>(id).Speed = 2.0f;
        return id;
    }

    size_t Tick()
    {
        MovementSystem{}.Update();
        SceneHierarchy::Update();
        return GpuSceneChanges::Take().Changed.size();
    }

    void CheckDirections()
    {
        Registry::Init();
        const auto id = AddMover();
        Tick();
        auto& input = Get<InputComponent>(id);
        auto& position = Get<TransformComponent>(id).Position;
        for (unsigned mask = 0; mask < 64; ++mask)
        {
            input.MoveLeft = (mask & 1) != 0;
            input.MoveRight = (mask & 2) != 0;
            input.MoveUp = (mask & 4) != 0;
            input.MoveDown = (mask & 8) != 0;
            input.MoveForward = (mask & 16) != 0;
            input.MoveBackward = (mask & 32) != 0;
            const auto before = position;
            Check(Tick() == (mask ? 1u : 0u), "unexpected notification count");
            constexpr float xDelta[] = {0, -2, 2, 2};
            constexpr float yzDelta[] = {0, 2, -2, -2};
            Check(position.x - before.x == xDelta[mask & 3] && position.y - before.y == yzDelta[(mask >> 2) & 3] &&
                      position.z - before.z == yzDelta[mask >> 4],
                  "direction or simultaneous-key priority changed");
        }
    }

    void Verify()
    {
        Registry::Init();
        const auto parent = AddMover();
        const auto child = AddMover();
        const auto body = AddMover();
        Registry::AddComponent(body, ComponentType::PHYSICS);
        Registry::AddComponent(parent, ComponentType::CAMERA);
        activeCamera = parent;
        auto& camera = Get<CameraComponent>(parent);
        camera.Target = {1, 0, 0};
        auto& input = Get<InputComponent>(parent);
        auto& pose = Get<TransformComponent>(parent);
        auto& velocity = Get<PhysicsComponent>(body).Velocity;
        velocity = {1, 2, 3};
        Check(SceneHierarchy::SetParent(child, parent), "parent setup");
        Check(Tick() == 3 && !pose.IsDirty, "first frame still resolves new transforms");
        input.RotateUp = true;
        Check(Tick() == 0, "idle movers dirtied transform/bounds");
        Check(velocity.x == 1 && velocity.y == 2 && velocity.z == 3, "idle velocity changed");

        pose.Position.y = 3;
        pose.IsDirty = true;
        Check(Tick() == 2 && Get<TransformComponent>(child).Position.y == 3, "lost external dirty/parent update");
        camera.Target.y = 3;
        Get<MoveComponent>(parent).UseCameraRelativeMovement = true;
        input.MoveForward = true;
        Check(Tick() == 2 && pose.Position.x == 2 && camera.Target.x == 3, "camera-relative move and target");
        camera.LockOnTarget = body;
        Check(Tick() == 2 && pose.Position.x == 4 && camera.Target.x == 3, "locked target moved");
        input.MoveForward = false;
        Check(Tick() == 0, "movement release caused another update");

        auto& bodyInput = Get<InputComponent>(body);
        bodyInput.MoveLeft = bodyInput.MoveRight = true;
        input.MoveUp = true;
        deltaTime = 0;
        Check(Tick() == 1 && velocity.x == 3 && pose.Position.y == 3, "zero dt must still apply physics input");
        deltaTime = 1.0f / 60.0f;
        Get<MoveComponent>(body).CanMove = false;
        Get<MoveComponent>(parent).Speed = 0;
        Check(Tick() == 0 && velocity.x == 3, "disabled or zero-speed mover dirtied transform");
        input.IsActive = false;
        Get<MoveComponent>(parent).Speed = 2;
        Check(Tick() == 0, "inactive mover dirtied transform");
    }

    void Benchmark(unsigned stride)
    {
        Registry::Init();
        activeCamera = g_kINVALID_ENTITY;
        constexpr unsigned count = 3000;
        for (unsigned i = 0; i < count; ++i)
        {
            const auto id = AddMover();
            Get<InputComponent>(id).MoveForward = stride != 0 && i % stride == 0;
        }
        for (int i = 0; i < 8; ++i)
        {
            Tick();
        }
        std::array<double, 101> samples{};
        size_t changes = 0;
        for (auto& sample : samples)
        {
            const auto start = std::chrono::steady_clock::now();
            changes = Tick();
            sample = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count();
        }
        std::sort(samples.begin(), samples.end());
        std::printf("movers=%u active=%u changed=%zu median=%.1f us\n", count, stride ? count / stride : 0,
                    changes, samples[samples.size() / 2]);
    }
}

int main(int argc, char** argv)
{
    if (argc == 2 && std::strcmp(argv[1], "--bench") == 0)
    {
        for (unsigned stride : {0u, 10u, 1u})
        {
            Benchmark(stride);
        }
    }
    CheckDirections();
    Verify();
    std::puts("movement idle regression passed");
}
