#include "pch.h"
#include "physicsbackend.h"

#include <btBulletDynamicsCommon.h>
#include <BulletDynamics/ConstraintSolver/btGeneric6DofSpring2Constraint.h>
#include <BulletCollision/CollisionShapes/btConvexHullShape.h>
#include <LinearMath/btConvexHullComputer.h>
#include <unordered_map>

namespace
{
    template<typename Scalar>
    PhysicsMeshDebugWire BulletHullWire(const Scalar* points, int stride, int count)
    {
        PhysicsMeshDebugWire wire;
        if (count < 2)
            return wire;

        btConvexHullComputer hull;
        hull.compute(points, stride, count, 0.0f, 0.0f);
        wire.Positions.reserve(hull.vertices.size());
        for (int i = 0; i < hull.vertices.size(); ++i)
        {
            const btVector3& v = hull.vertices[i];
            wire.Positions.push_back({static_cast<float>(v.x()), static_cast<float>(v.y()), static_cast<float>(v.z())});
        }
        // The hull returns each undirected edge twice. Keep only one direction.
        for (int i = 0; i < hull.edges.size(); ++i)
        {
            const auto& edge = hull.edges[i];
            if (edge.getSourceVertex() < edge.getTargetVertex())
                wire.Edges.push_back({static_cast<uint32_t>(edge.getSourceVertex()),
                                      static_cast<uint32_t>(edge.getTargetVertex())});
        }
        return wire;
    }
}

btVector3 ToBt(const XMFLOAT3& value)
{
    return btVector3(value.x, value.y, value.z);
}

btQuaternion ToBt(const XMFLOAT4& value)
{
    return btQuaternion(value.x, value.y, value.z, value.w);
}

btTransform ToBt(const PhysicsTransform& value)
{
    return btTransform(ToBt(value.Rotation), ToBt(value.Position));
}

PhysicsTransform FromBt(const btTransform& value)
{
    const btVector3& p = value.getOrigin();
    const btQuaternion& q = value.getRotation();
    return {{p.x(), p.y(), p.z()}, {q.x(), q.y(), q.z(), q.w()}};
}

class BulletPhysicsBackend final : public IPhysicsBackend
{
    struct BodyRecord
    {
        unique_ptr<btCollisionShape> Shape{};
        unique_ptr<btDefaultMotionState> MotionState{};
        unique_ptr<btRigidBody> Body{};
    };

    unique_ptr<btDefaultCollisionConfiguration> m_CollisionConfiguration{};
    unique_ptr<btCollisionDispatcher> m_Dispatcher{};
    unique_ptr<btBroadphaseInterface> m_Broadphase{};
    unique_ptr<btSequentialImpulseConstraintSolver> m_Solver{};
    unique_ptr<btDiscreteDynamicsWorld> m_World{};
    unordered_map<PhysicsBodyHandle, BodyRecord> m_Bodies{};
    unordered_map<PhysicsJointHandle, unique_ptr<btTypedConstraint>> m_Joints{};
    PhysicsBodyHandle m_NextBody = 1;
    PhysicsJointHandle m_NextJoint = 1;

  public:
    ~BulletPhysicsBackend() override
    {
        Shutdown();
    }

    const char* GetName() const override
    {
        return "Bullet";
    }

    bool Init() override
    {
        m_CollisionConfiguration = make_unique<btDefaultCollisionConfiguration>();
        m_Dispatcher = make_unique<btCollisionDispatcher>(m_CollisionConfiguration.get());
        m_Broadphase = make_unique<btDbvtBroadphase>();
        m_Solver = make_unique<btSequentialImpulseConstraintSolver>();
        m_World = make_unique<btDiscreteDynamicsWorld>(m_Dispatcher.get(), m_Broadphase.get(), m_Solver.get(),
                                                       m_CollisionConfiguration.get());
        m_World->setGravity(btVector3(0.0f, -9.81f, 0.0f));
        m_World->getSolverInfo().m_numIterations = 10;
        return true;
    }

    void Shutdown() override
    {
        if (m_World)
        {
            for (auto& [handle, constraint] : m_Joints)
            {
                m_World->removeConstraint(constraint.get());
            }
            for (auto& [handle, record] : m_Bodies)
            {
                m_World->removeRigidBody(record.Body.get());
            }
        }
        m_Joints.clear();
        m_Bodies.clear();
        m_World.reset();
        m_Solver.reset();
        m_Broadphase.reset();
        m_Dispatcher.reset();
        m_CollisionConfiguration.reset();
        m_NextBody = 1;
        m_NextJoint = 1;
    }

    bool IsAvailable() const override
    {
        return m_World != nullptr;
    }

    void SetGravity(const XMFLOAT3& gravity) override
    {
        if (m_World)
        {
            m_World->setGravity(ToBt(gravity));
        }
    }

    void Step(float fixedDeltaTime) override
    {
        if (m_World && fixedDeltaTime > 0.0f)
        {
            m_World->stepSimulation(fixedDeltaTime, 1, fixedDeltaTime);
        }
    }

    PhysicsBodyHandle CreateBody(const PhysicsBodyDesc& desc) override
    {
        if (!m_World)
        {
            return kInvalidPhysicsBody;
        }

        BodyRecord record{};
        switch (desc.Shape)
        {
            case PhysicsShape::Mesh:
                if (!desc.MeshVertices.empty())
                {
                    auto hull = make_unique<btConvexHullShape>();
                    for (const XMFLOAT3& vertex : desc.MeshVertices)
                    {
                        hull->addPoint(ToBt(vertex), false);
                    }
                    hull->recalcLocalAabb();
                    record.Shape = move(hull);
                }
                else
                {
                    record.Shape = make_unique<btBoxShape>(btVector3(max(desc.HalfExtent.x, 0.001f),
                                                                     max(desc.HalfExtent.y, 0.001f),
                                                                     max(desc.HalfExtent.z, 0.001f)));
                }
                break;
            case PhysicsShape::Sphere:
                record.Shape = make_unique<btSphereShape>(max(desc.Radius, 0.001f));
                break;
            case PhysicsShape::Capsule:
                record.Shape = make_unique<btCapsuleShape>(max(desc.Radius, 0.001f), max(desc.Height, 0.001f));
                break;
            case PhysicsShape::Box:
            default:
                record.Shape = make_unique<btBoxShape>(btVector3(
                    max(desc.HalfExtent.x, 0.001f), max(desc.HalfExtent.y, 0.001f), max(desc.HalfExtent.z, 0.001f)));
                break;
        }

        const bool dynamic = desc.BodyType == PhysicsBodyType::Dynamic;
        btScalar mass;
        if (dynamic)
        {
            mass = max(desc.Mass, 0.0001f);
        }
        else
        {
            mass = 0.0f;
        }
        btVector3 inertia(0.0f, 0.0f, 0.0f);
        if (dynamic)
        {
            record.Shape->calculateLocalInertia(mass, inertia);
        }
        record.MotionState = make_unique<btDefaultMotionState>(ToBt(desc.Transform));
        btRigidBody::btRigidBodyConstructionInfo info(mass, record.MotionState.get(), record.Shape.get(), inertia);
        info.m_friction = desc.Friction;
        info.m_restitution = desc.Restitution;
        info.m_linearDamping = desc.LinearDamping;
        info.m_angularDamping = desc.AngularDamping;
        record.Body = make_unique<btRigidBody>(info);
        record.Body->setUserIndex2(static_cast<int>(desc.UserData & 0x7fffffff));
        // UserIndex2 は 31 ビットしか持てないので、接触の報告には 64 ビットの UserData をポインター欄に入れて使う
        record.Body->setUserPointer(reinterpret_cast<void*>(static_cast<uintptr_t>(desc.UserData)));
        if (desc.IsTrigger)
        {
            record.Body->setCollisionFlags(record.Body->getCollisionFlags() |
                                           btCollisionObject::CF_NO_CONTACT_RESPONSE);
        }
        if (!desc.AllowSleeping)
        {
            record.Body->setActivationState(DISABLE_DEACTIVATION);
        }
        if (desc.ContinuousCollision)
        {
            record.Body->setCcdMotionThreshold(max(desc.Radius * 0.5f, 0.01f));
            record.Body->setCcdSweptSphereRadius(max(desc.Radius * 0.2f, 0.005f));
        }
        if (desc.BodyType == PhysicsBodyType::Kinematic)
        {
            record.Body->setCollisionFlags(record.Body->getCollisionFlags() | btCollisionObject::CF_KINEMATIC_OBJECT);
            record.Body->setActivationState(DISABLE_DEACTIVATION);
        }

        const PhysicsBodyHandle handle = m_NextBody++;
        const short group = static_cast<short>(1u << (desc.CollisionLayer & 15u));
        const short mask = static_cast<short>(desc.CollisionMask);
        m_World->addRigidBody(record.Body.get(), group, mask);
        record.Body->setGravity(m_World->getGravity() * desc.GravityFactor);
        m_Bodies.emplace(handle, move(record));
        return handle;
    }

    void DestroyBody(PhysicsBodyHandle body) override
    {
        auto it = m_Bodies.find(body);
        if (it == m_Bodies.end())
        {
            return;
        }
        if (m_World)
        {
            m_World->removeRigidBody(it->second.Body.get());
        }
        m_Bodies.erase(it);
    }

    PhysicsMeshDebugWire BuildMeshDebugWire(const PhysicsBodyDesc& desc) const override
    {
        if (desc.MeshVertices.empty())
            return IPhysicsBackend::BuildMeshDebugWire(desc);
        return BulletHullWire(&desc.MeshVertices.front().x, sizeof(XMFLOAT3), static_cast<int>(desc.MeshVertices.size()));
    }

    PhysicsMeshDebugWire ReadMeshDebugWire(PhysicsBodyHandle body) const override
    {
        const auto it = m_Bodies.find(body);
        if (it == m_Bodies.end())
            return {};
        const auto& shape = *it->second.Shape;
        if (shape.getShapeType() == CONVEX_HULL_SHAPE_PROXYTYPE)
        {
            const auto& hull = static_cast<const btConvexHullShape&>(shape);
            if (hull.getNumPoints() < 2)
                return {};
            return BulletHullWire(&hull.getUnscaledPoints()[0].getX(), sizeof(btVector3), hull.getNumPoints());
        }
        PhysicsMeshDebugWire wire;
        if (shape.getShapeType() == BOX_SHAPE_PROXYTYPE)
        {
            const btVector3 half = static_cast<const btBoxShape&>(shape).getHalfExtentsWithMargin();
            wire.BoxHalfExtent = XMFLOAT3(static_cast<float>(half.x()), static_cast<float>(half.y()),
                                          static_cast<float>(half.z()));
        }
        return wire;
    }

    bool GetBodyTransform(PhysicsBodyHandle body, PhysicsTransform& transform) const override
    {
        auto it = m_Bodies.find(body);
        if (it == m_Bodies.end())
        {
            return false;
        }
        transform = FromBt(it->second.Body->getWorldTransform());
        return true;
    }

    void SetBodyTransform(PhysicsBodyHandle body, const PhysicsTransform& transform, bool activate) override
    {
        auto it = m_Bodies.find(body);
        if (it == m_Bodies.end())
        {
            return;
        }
        const btTransform worldTransform = ToBt(transform);
        it->second.Body->setWorldTransform(worldTransform);
        it->second.Body->setInterpolationWorldTransform(worldTransform);
        it->second.MotionState->setWorldTransform(worldTransform);
        if (activate)
        {
            it->second.Body->activate(true);
        }
    }

    bool GetBodyVelocity(PhysicsBodyHandle body, XMFLOAT3& linear, XMFLOAT3& angular) const override
    {
        const auto it = m_Bodies.find(body);
        if (it == m_Bodies.end()) return false;
        const auto& v = it->second.Body->getLinearVelocity();
        const auto& w = it->second.Body->getAngularVelocity();
        linear = {v.x(), v.y(), v.z()};
        angular = {w.x(), w.y(), w.z()};
        return true;
    }

    void SetBodyVelocity(PhysicsBodyHandle body, const XMFLOAT3& linearVelocity,
                         const XMFLOAT3& angularVelocity) override
    {
        auto it = m_Bodies.find(body);
        if (it == m_Bodies.end())
        {
            return;
        }
        it->second.Body->setLinearVelocity(ToBt(linearVelocity));
        it->second.Body->setAngularVelocity(ToBt(angularVelocity));
        it->second.Body->activate(true);
    }

    PhysicsJointHandle CreateJoint(const PhysicsJointDesc& desc) override
    {
        auto bodyA = m_Bodies.find(desc.BodyA);
        auto bodyB = m_Bodies.find(desc.BodyB);
        if (!m_World || bodyA == m_Bodies.end() || bodyB == m_Bodies.end())
        {
            return kInvalidPhysicsJoint;
        }

        const btTransform worldFrame = ToBt(desc.Frame);
        const btTransform frameA = bodyA->second.Body->getWorldTransform().inverse() * worldFrame;
        const btTransform frameB = bodyB->second.Body->getWorldTransform().inverse() * worldFrame;
        auto joint =
            make_unique<btGeneric6DofSpring2Constraint>(*bodyA->second.Body, *bodyB->second.Body, frameA, frameB);
        joint->setLinearLowerLimit(ToBt(desc.LinearLimitMin));
        joint->setLinearUpperLimit(ToBt(desc.LinearLimitMax));
        joint->setAngularLowerLimit(ToBt(desc.AngularLimitMin));
        joint->setAngularUpperLimit(ToBt(desc.AngularLimitMax));
        const float linearSpring[3] = {desc.LinearSpring.x, desc.LinearSpring.y, desc.LinearSpring.z};
        const float angularSpring[3] = {desc.AngularSpring.x, desc.AngularSpring.y, desc.AngularSpring.z};
        for (int axis = 0; axis < 3; ++axis)
        {
            if (linearSpring[axis] > 0.0f)
            {
                joint->enableSpring(axis, true);
                joint->setStiffness(axis, linearSpring[axis]);
            }
            if (angularSpring[axis] > 0.0f)
            {
                joint->enableSpring(axis + 3, true);
                joint->setStiffness(axis + 3, angularSpring[axis]);
            }
        }

        const PhysicsJointHandle handle = m_NextJoint++;
        m_World->addConstraint(joint.get(), true);
        m_Joints.emplace(handle, move(joint));
        return handle;
    }

    void DestroyJoint(PhysicsJointHandle joint) override
    {
        auto it = m_Joints.find(joint);
        if (it == m_Joints.end())
        {
            return;
        }
        if (m_World)
        {
            m_World->removeConstraint(it->second.get());
        }
        m_Joints.erase(it);
    }

    void GetActiveContacts(vector<PhysicsContact>& outContacts) const override
    {
        if (!m_Dispatcher)
        {
            return;
        }
        // Bullet は接触中の組ごとに接触マニフォールドを持ち、眠っている間も保持する
        const btCollisionDispatcher& dispatcher = *m_Dispatcher;
        const int manifoldCount = dispatcher.getNumManifolds();
        for (int manifoldIndex = 0; manifoldIndex < manifoldCount; ++manifoldIndex)
        {
            const btPersistentManifold* manifold = dispatcher.getManifoldByIndexInternal(manifoldIndex);
            if (!manifold || manifold->getNumContacts() == 0)
            {
                continue;
            }

            // 最も深くめり込んでいる点を代表点にする
            int deepestIndex = 0;
            for (int pointIndex = 1; pointIndex < manifold->getNumContacts(); ++pointIndex)
            {
                if (manifold->getContactPoint(pointIndex).getDistance() <
                    manifold->getContactPoint(deepestIndex).getDistance())
                {
                    deepestIndex = pointIndex;
                }
            }
            const btManifoldPoint& point = manifold->getContactPoint(deepestIndex);
            const btCollisionObject* bodyA = manifold->getBody0();
            const btCollisionObject* bodyB = manifold->getBody1();

            PhysicsContact contact{};
            contact.UserDataA = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(bodyA->getUserPointer()));
            contact.UserDataB = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(bodyB->getUserPointer()));
            const btVector3& position = point.getPositionWorldOnB();
            contact.Point = {position.x(), position.y(), position.z()};
            // m_normalWorldOnB は B の表面から A へ向かう向き
            contact.Normal = {point.m_normalWorldOnB.x(), point.m_normalWorldOnB.y(), point.m_normalWorldOnB.z()};
            contact.IsTrigger = ((bodyA->getCollisionFlags() | bodyB->getCollisionFlags()) &
                                 btCollisionObject::CF_NO_CONTACT_RESPONSE) != 0;
            outContacts.push_back(contact);
        }
    }
};

unique_ptr<IPhysicsBackend> CreateBulletPhysicsBackend()
{
    return make_unique<BulletPhysicsBackend>();
}
