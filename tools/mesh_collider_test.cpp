// Console regression: use the engine's Release x64 objects and libraries, replacing
// primitivegeometry.obj with this TU to exercise the exact internal capsule generator.
#include "../source/rendering/primitivegeometry.cpp"
#include "physicssystem.h"
#include "projectmanager.h"
#include "transformmath.h"

// Exercise the same dynamic readback as PhysicsSystem::ApplySimulationResults, without a simulation step.
void SetEntityFromBodyTransform(TransformComponent&, const PhysicsComponent&, const PhysicsTransform&);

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

    void CheckFrame(FXMMATRIX actual, CXMMATRIX expected, const char* message)
    {
        for (int row = 0; row < 4; ++row)
            CheckCollider(XMVector3NearEqual(actual.r[row], expected.r[row], XMVectorReplicate(1.0e-4f)), message);
    }

    void CheckColliderPoseConversion()
    {
        PhysicsComponent physics;
        physics.Shape = PhysicsShape::Mesh;
        physics.ColliderCenter = {0.25f, 0.5f, -0.75f};
        const XMFLOAT3 rotations[] = {
            {}, {0.0f, 0.46f, 0.0f}, {0.61f, 0.46f, 0.82f},
            {XMConvertToRadians(1.0f), XM_PIDIV2, XMConvertToRadians(46.0f)},
            {XMConvertToRadians(1.0f), -XM_PIDIV2, XMConvertToRadians(53.0f)},
            {XMConvertToRadians(1.0f), XM_PIDIV2 + 0.00002f, XMConvertToRadians(70.0f)},
            {XMConvertToRadians(3.0f), -XM_PIDIV2 - 0.00002f, XMConvertToRadians(50.0f)},
        };
        for (const auto& r : rotations)
        {
            TransformComponent source;
            source.Position = {3, -2, 1};
            source.Scale = {1.1f, 2.2f, 3.3f};
            source.Rotation = r;
            const XMMATRIX rotation = XMMatrixRotationX(r.x) * XMMatrixRotationY(r.y) * XMMatrixRotationZ(r.z);
            const XMMATRIX world = XMMatrixScalingFromVector(XMLoadFloat3(&source.Scale)) * rotation *
                                   XMMatrixTranslationFromVector(XMLoadFloat3(&source.Position));
            const auto shape = ComputeColliderGeometry(physics, source);
            CheckFrame(XMMatrixRotationQuaternion(XMLoadFloat4(&shape.Rotation)), rotation, "preview rotation order");
            const XMVECTOR center = XMVector3TransformCoord(XMLoadFloat3(&physics.ColliderCenter), world);
            CheckCollider(XMVector3NearEqual(XMLoadFloat3(&shape.Center), center, XMVectorReplicate(1.0e-4f)),
                          "preview offset must rotate and scale once");

            // At a pole the Euler angles are not unique. Compare the reconstructed frame, not their values.
            TransformComponent restored;
            restored.Scale = source.Scale;
            SetEntityFromBodyTransform(restored, physics, {shape.Center, shape.Rotation});
            CheckFrame(TransformMath::World(restored), world, "dynamic collider round trip");
        }
    }
}

int main()
{
    CheckColliderPoseConversion();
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

    transform.Rotation = {0.61f, 0.46f, 0.82f};
    auto checkLiveRotation = [&] {
        CheckFrame(XMMatrixRotationQuaternion(XMLoadFloat4(&pose.Rotation)), TransformMath::RotationXYZ(transform.Rotation),
                   "live backend rotation differs from the render frame");
    };
    // UNA writes pose and velocity directly, but scale and settings wait for the next physics update.
    auto checkRuntimeEdits = [&] {
        auto update = [&] {
            system.Update();
            refresh();
        };
        auto checkHeight = [&](float expected) {
            float height = cache.Wire.BoxHalfExtent ? cache.Wire.BoxHalfExtent->y : 0.0f;
            for (const auto& point : cache.Wire.Positions)
                height = (std::max)(height, point.y);
            CheckCollider(std::abs(height - expected) < 0.05f, "runtime collider used a stale scale");
        };

        const auto initial = cache.Body;
        const auto original = transform;
        transform.Position.x += 2.0f;
        transform.Rotation.y += 0.25f;
        system.SyncRuntimeBodyTransform(id);
        update();
        checkLiveRotation();
        CheckCollider(cache.Body == initial, "pose write rebuilt the body");

        const XMFLOAT3 linear{1, 2, 3}, angular{0.25f, 0.5f, -0.5f};
        system.ApplyRuntimeVelocity(id, linear, angular);
        update();
        XMFLOAT3 v{}, w{};
        CheckCollider(cache.Body == initial && system.GetRuntimeVelocity(id, v, w) &&
                          TransformMath::Same(linear, v) && TransformMath::Same(angular, w),
                      "velocity write rebuilt the body or lost motion");

        transform = original;
        transform.Scale.y = 2.0f;
        system.SyncRuntimeBodyTransform(id);
        update();
        CheckCollider(cache.Body != initial, "pose write masked a pending scale change");
        checkHeight(2.0f);

        const auto scaled = cache.Body;
        transform.Scale = original.Scale;
        system.ApplyRuntimeVelocity(id, {}, {});
        update();
        CheckCollider(cache.Body != scaled, "velocity write masked a pending scale change");
        checkHeight(1.0f);
    };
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
        checkLiveRotation();
        checkRuntimeEdits();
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
        checkLiveRotation();
        checkRuntimeEdits();
        ProjectManager::Stop();
        system.Update();
        std::puts("PhysX preview / runtime fallback: PASS");
    }
    physics.UsePhysicsEngine = PhysicsEngine::Bullet;
    transform.Rotation = {};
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
