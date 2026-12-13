// Console regression: use the engine's Release x64 objects and libraries, replacing
// primitivegeometry.obj with this TU to exercise the exact internal capsule generator.
#include "../source/rendering/primitivegeometry.cpp"
#include "physicssystem.h"
#include "projectmanager.h"

namespace
{
    void CheckCollider(bool ok, const char* message)
    {
        if (!ok)
        {
            std::fprintf(stderr, "FAIL: %s\n", message);
            std::exit(1);
        }
    }
}

int main()
{
    Registry::Init();
    const EntityID id = Registry::CreateEntity();
    Registry::AddComponent(id, ComponentType::MESH, ComponentType::PHYSICS, ComponentType::TRANSFORM);
    auto& mesh = ComponentManager::GetComponentUnchecked<MeshComponent>(id);
    auto& transform = ComponentManager::GetComponentUnchecked<TransformComponent>(id);
    auto& physics = ComponentManager::GetComponentUnchecked<PhysicsComponent>(id);
    physics.UsePhysics = true;
    physics.Shape = PhysicsShape::Mesh;
    physics.BodyType = PhysicsBodyType::Dynamic;
    physics.ColliderSize = {1, 2, 1};

    PhysicsSystem system;
    system.Init();
    PhysicsMeshDebugCache cache;
    PhysicsTransform pose;
    auto refresh = [&] {
        system.UpdateMeshDebugWire(id, physics, ComputeColliderGeometry(physics, transform), cache, pose);
    };
    refresh();
    CheckCollider(cache.Wire.BoxHalfExtent.has_value(), "missing CPU mesh must honestly show the fallback box");

    // terra.scene: Capsule, radius 0.5, height 1, 32 segments and 8 rings per cap.
    const auto vertices = CreateCapsuleVertices(Color::WHITE, 32, 8);
    mesh.PrimitiveType = static_cast<int>(ObjectType::CAPSULE);
    mesh.GeometryHash = 123;
    mesh.NaniteMesh = std::make_shared<StaticMeshData>();
    auto& cpu = *mesh.NaniteMesh;
    for (const auto& vertex : vertices)
    {
        cpu.CpuIndices.push_back(static_cast<uint32_t>(cpu.CpuVertices.size()));
        cpu.CpuVertices.push_back({vertex.Pos, vertex.Normal, vertex.Tex, vertex.Color});
    }

    const auto source = GetColliderMeshSource(id);
    CheckCollider(source.Meshes.size() == 1 && source.Meshes.front().CpuVertices.size() == vertices.size(),
                  "selected mesh must have the actual source triangle list");
    CheckCollider(!ColliderWire::TriangleEdges(source.Meshes.front().CpuIndices, vertices.size(), 12000).empty(),
                  "selected mesh source has no visible edges");

    for (auto engine : {PhysicsEngine::Bullet, PhysicsEngine::Jolt})
    {
        physics.UsePhysicsEngine = engine;
        refresh();
        const auto& wire = cache.Wire;
        std::printf("engine=%d: source=%zu preview=%zu box=%d\n", int(engine), vertices.size(),
                    wire.Edges.size(), wire.BoxHalfExtent.has_value());
        CheckCollider(!wire.BoxHalfExtent && wire.Edges.size() > 12, "preview is not a curved mesh hull");
        for (const auto& [a, b] : wire.Edges)
            CheckCollider(a < wire.Positions.size() && b < wire.Positions.size(), "invalid hull edge");
        const auto preview = wire.Edges;
        ProjectManager::Play();
        ProjectManager::TogglePause();
        system.Update();
        refresh();
        CheckCollider(cache.Body != kInvalidPhysicsBody && !wire.BoxHalfExtent && wire.Edges == preview,
                      "live backend and preview must agree");
        const auto oldBody = cache.Body;
        system.Update();
        refresh();
        CheckCollider(cache.Body == oldBody, "unchanged mesh must reuse the body");

        // A procedural edit can reuse the same allocation and vertex count.
        for (auto& vertex : cpu.CpuVertices)
            vertex.Position.y *= 2.0f;
        ++mesh.GeometryHash;
        system.Update();
        refresh();
        float maxHeight = 0.0f;
        for (const auto& position : wire.Positions)
            maxHeight = (std::max)(maxHeight, position.y);
        CheckCollider(cache.Body != oldBody && maxHeight > 1.95f, "runtime mesh edit used stale hull");
        for (auto& vertex : cpu.CpuVertices)
            vertex.Position.y /= 2.0f;
        ++mesh.GeometryHash;
        ProjectManager::Stop();
        system.Update();
    }
    physics.UsePhysicsEngine = PhysicsEngine::PhysX;
    if (system.IsBackendAvailable(PhysicsEngine::PhysX))
    {
        refresh();
        CheckCollider(cache.Wire.BoxHalfExtent && cache.Wire.Edges.empty(), "PhysX preview must show actual box");
        ProjectManager::Play();
        ProjectManager::TogglePause();
        system.Update();
        refresh();
        CheckCollider(cache.Body != kInvalidPhysicsBody && cache.Wire.BoxHalfExtent && cache.Wire.Edges.empty(),
                      "PhysX runtime lost box fallback");
        ProjectManager::Stop();
        system.Update();
        std::puts("PhysX preview / runtime fallback: PASS");
    }
    physics.UsePhysicsEngine = PhysicsEngine::Bullet;
    transform.Scale = {2, 3, 4};
    physics.ColliderCenter = {0.1f, 0.2f, 0.3f};
    refresh();
    float maxY = 0;
    for (const auto& position : cache.Wire.Positions)
        maxY = (std::max)(maxY, position.y + pose.Position.y);
    CheckCollider(std::abs(maxY - 3.0f) < 0.01f, "center offset or nonuniform scale applied twice");
    system.Uninit();
    std::puts("PASS");
}
