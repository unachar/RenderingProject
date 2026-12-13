#include "pch.h"
#include "physicsbackend.h"

#include <PxPhysicsAPI.h>
#include <map>
#include <thread>
#include <unordered_map>

using namespace physx;

PxVec3 ToPx(const XMFLOAT3& value)
{
    return PxVec3(value.x, value.y, value.z);
}

PxQuat ToPx(const XMFLOAT4& value)
{
    PxQuat result(value.x, value.y, value.z, value.w);
    return result.getNormalized();
}

PxTransform ToPx(const PhysicsTransform& value)
{
    return PxTransform(ToPx(value.Position), ToPx(value.Rotation));
}

PhysicsTransform FromPx(const PxTransform& value)
{
    return {{value.p.x, value.p.y, value.p.z}, {value.q.x, value.q.y, value.q.z, value.q.w}};
}

PxFilterFlags PhysicsFilterShader(PxFilterObjectAttributes attributes0, PxFilterData filterData0,
                                  PxFilterObjectAttributes attributes1, PxFilterData filterData1,
                                  PxPairFlags& pairFlags, const void*, PxU32)
{
    // トリガーにも Collision Layer / Mask を効かせる（Bullet / Jolt と同じ）
    if ((filterData0.word0 & filterData1.word1) == 0 || (filterData1.word0 & filterData0.word1) == 0)
    {
        return PxFilterFlag::eSUPPRESS;
    }
    if (PxFilterObjectIsTrigger(attributes0) || PxFilterObjectIsTrigger(attributes1))
    {
        pairFlags = PxPairFlag::eTRIGGER_DEFAULT;
        return PxFilterFlag::eDEFAULT;
    }
    // 接触の開始・継続・終了と接触点を、スクリプトの OnCollision 系へ渡すために通知させる
    pairFlags = PxPairFlag::eCONTACT_DEFAULT | PxPairFlag::eDETECT_CCD_CONTACT | PxPairFlag::eNOTIFY_TOUCH_FOUND |
                PxPairFlag::eNOTIFY_TOUCH_PERSISTS | PxPairFlag::eNOTIFY_TOUCH_LOST |
                PxPairFlag::eNOTIFY_CONTACT_POINTS;
    return PxFilterFlag::eDEFAULT;
}

// PhysX の接触・トリガー通知から「いま接触している組」を覚えておく。
// 通知は fetchResults を呼んだスレッドで届くので、ロックは要らない。
class PhysXContactTracker final : public PxSimulationEventCallback
{
    using PairKey = pair<uint64_t, uint64_t>; // 2 つの UserData（小さい順）
    map<PairKey, PhysicsContact> m_Contacts{};

    static PairKey MakeKey(uint64_t first, uint64_t second)
    {
        return {min(first, second), max(first, second)};
    }

    static uint64_t UserDataOf(const PxActor* actor)
    {
        return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(actor->userData));
    }

  public:
    void onContact(const PxContactPairHeader& header, const PxContactPair* pairs, PxU32 pairCount) override
    {
        // 削除済みのアクターには触れない（削除時に RemoveUserData で消している）
        if (header.flags & (PxContactPairHeaderFlag::eREMOVED_ACTOR_0 | PxContactPairHeaderFlag::eREMOVED_ACTOR_1))
        {
            return;
        }
        const uint64_t userData0 = UserDataOf(header.actors[0]);
        const uint64_t userData1 = UserDataOf(header.actors[1]);
        const PairKey key = MakeKey(userData0, userData1);
        for (PxU32 pairIndex = 0; pairIndex < pairCount; ++pairIndex)
        {
            const PxContactPair& pair = pairs[pairIndex];
            if (pair.flags & (PxContactPairFlag::eREMOVED_SHAPE_0 | PxContactPairFlag::eREMOVED_SHAPE_1))
            {
                continue;
            }
            if (pair.events & PxPairFlag::eNOTIFY_TOUCH_LOST)
            {
                m_Contacts.erase(key);
                continue;
            }

            PhysicsContact contact{};
            contact.UserDataA = userData0;
            contact.UserDataB = userData1;
            PxContactPairPoint points[1];
            if (pair.contactCount > 0 && pair.extractContacts(points, 1) > 0)
            {
                contact.Point = {points[0].position.x, points[0].position.y, points[0].position.z};
                // PhysX の法線は 2 番目の形状から 1 番目へ向かう（= B→A）
                contact.Normal = {points[0].normal.x, points[0].normal.y, points[0].normal.z};
            }
            m_Contacts[key] = contact;
        }
    }

    void onTrigger(PxTriggerPair* pairs, PxU32 count) override
    {
        for (PxU32 index = 0; index < count; ++index)
        {
            const PxTriggerPair& pair = pairs[index];
            if (pair.flags &
                (PxTriggerPairFlag::eREMOVED_SHAPE_TRIGGER | PxTriggerPairFlag::eREMOVED_SHAPE_OTHER))
            {
                continue;
            }
            const uint64_t userData0 = UserDataOf(pair.triggerActor);
            const uint64_t userData1 = UserDataOf(pair.otherActor);
            const PairKey key = MakeKey(userData0, userData1);
            if (pair.status == PxPairFlag::eNOTIFY_TOUCH_LOST)
            {
                m_Contacts.erase(key);
                continue;
            }
            // トリガーは接触点を持たないので、2 つのアクターの中点と、相手からトリガーへの向きで代用する
            const PxVec3 triggerPosition = pair.triggerActor->is<PxRigidActor>()->getGlobalPose().p;
            const PxVec3 otherPosition = pair.otherActor->is<PxRigidActor>()->getGlobalPose().p;
            const PxVec3 midpoint = (triggerPosition + otherPosition) * 0.5f;
            PxVec3 normal = triggerPosition - otherPosition;
            normal = normal.magnitudeSquared() > 1.0e-12f ? normal.getNormalized() : PxVec3(0.0f, 1.0f, 0.0f);

            PhysicsContact contact{};
            contact.UserDataA = userData0;
            contact.UserDataB = userData1;
            contact.Point = {midpoint.x, midpoint.y, midpoint.z};
            contact.Normal = {normal.x, normal.y, normal.z};
            contact.IsTrigger = true;
            m_Contacts[key] = contact;
        }
    }

    void onConstraintBreak(PxConstraintInfo*, PxU32) override {}
    void onWake(PxActor**, PxU32) override {}
    void onSleep(PxActor**, PxU32) override {}
    void onAdvance(const PxRigidBody* const*, const PxTransform*, const PxU32) override {}

    // 削除したボディの接触を消す
    void RemoveUserData(uint64_t userData)
    {
        erase_if(m_Contacts, [userData](const auto& entry) {
            return entry.second.UserDataA == userData || entry.second.UserDataB == userData;
        });
    }

    void Clear()
    {
        m_Contacts.clear();
    }

    void CopyTo(vector<PhysicsContact>& outContacts) const
    {
        for (const auto& [key, contact] : m_Contacts)
        {
            outContacts.push_back(contact);
        }
    }
};

class PhysXPhysicsBackend final : public IPhysicsBackend
{
    struct BodyRecord
    {
        PxRigidActor* Actor = nullptr;
        float GravityFactor = 1.0f;
    };

    PhysXContactTracker m_ContactTracker{}; // シーンより先に作り、後に壊す（シーンが参照する）
    PxDefaultAllocator m_Allocator{};
    PxDefaultErrorCallback m_ErrorCallback{};
    PxFoundation* m_Foundation = nullptr;
    PxPhysics* m_Physics = nullptr;
    PxDefaultCpuDispatcher* m_Dispatcher = nullptr;
    PxScene* m_Scene = nullptr;
    PxMaterial* m_DefaultMaterial = nullptr;
    unordered_map<PhysicsBodyHandle, BodyRecord> m_Bodies{};
    unordered_map<PhysicsJointHandle, PxD6Joint*> m_Joints{};
    PhysicsBodyHandle m_NextBody = 1;
    PhysicsJointHandle m_NextJoint = 1;
    XMFLOAT3 m_Gravity = {0.0f, -9.81f, 0.0f};

  public:
    const char* GetName() const override
    {
        return "PhysX";
    }

    bool Init() override
    {
        m_Foundation = PxCreateFoundation(PX_PHYSICS_VERSION, m_Allocator, m_ErrorCallback);
        if (!m_Foundation)
        {
            return false;
        }
        PxTolerancesScale scale{};
        m_Physics = PxCreatePhysics(PX_PHYSICS_VERSION, *m_Foundation, scale, true, nullptr);
        if (!m_Physics)
        {
            Shutdown();
            return false;
        }

        PxSceneDesc sceneDesc(scale);
        sceneDesc.gravity = ToPx(m_Gravity);
        m_Dispatcher = PxDefaultCpuDispatcherCreate(max(1u, thread::hardware_concurrency() / 2u));
        sceneDesc.cpuDispatcher = m_Dispatcher;
        sceneDesc.filterShader = PhysicsFilterShader;
        sceneDesc.simulationEventCallback = &m_ContactTracker;
        sceneDesc.flags |= PxSceneFlag::eENABLE_CCD;
        m_Scene = m_Physics->createScene(sceneDesc);
        m_DefaultMaterial = m_Physics->createMaterial(0.5f, 0.5f, 0.0f);
        if (!m_Scene || !m_DefaultMaterial)
        {
            Shutdown();
            return false;
        }
        return true;
    }

    void Shutdown() override
    {
        for (auto& [handle, joint] : m_Joints)
        {
            joint->release();
        }
        m_Joints.clear();
        for (auto& [handle, record] : m_Bodies)
        {
            record.Actor->release();
        }
        m_Bodies.clear();
        if (m_DefaultMaterial)
        {
            m_DefaultMaterial->release();
        }
        if (m_Scene)
        {
            m_Scene->release();
        }
        if (m_Dispatcher)
        {
            m_Dispatcher->release();
        }
        if (m_Physics)
        {
            m_Physics->release();
        }
        if (m_Foundation)
        {
            m_Foundation->release();
        }
        m_ContactTracker.Clear();
        m_DefaultMaterial = nullptr;
        m_Scene = nullptr;
        m_Dispatcher = nullptr;
        m_Physics = nullptr;
        m_Foundation = nullptr;
        m_NextBody = 1;
        m_NextJoint = 1;
    }

    bool IsAvailable() const override
    {
        return m_Scene != nullptr;
    }

    void SetGravity(const XMFLOAT3& gravity) override
    {
        m_Gravity = gravity;
        if (m_Scene)
        {
            m_Scene->setGravity(ToPx(gravity));
        }
    }

    void Step(float fixedDeltaTime) override
    {
        if (!m_Scene || fixedDeltaTime <= 0.0f)
        {
            return;
        }
        for (const auto& [handle, record] : m_Bodies)
        {
            if (record.GravityFactor == 1.0f)
            {
                continue;
            }
            PxRigidDynamic* dynamic = record.Actor->is<PxRigidDynamic>();
            if (!dynamic || dynamic->getRigidBodyFlags().isSet(PxRigidBodyFlag::eKINEMATIC) ||
                dynamic->getActorFlags().isSet(PxActorFlag::eDISABLE_GRAVITY))
            {
                continue;
            }
            const float adjustment = record.GravityFactor - 1.0f;
            dynamic->addForce(ToPx(m_Gravity) * adjustment, PxForceMode::eACCELERATION);
        }
        m_Scene->simulate(fixedDeltaTime);
        m_Scene->fetchResults(true);
    }

    PhysicsBodyHandle CreateBody(const PhysicsBodyDesc& desc) override
    {
        if (!m_Physics || !m_Scene || !m_DefaultMaterial)
        {
            return kInvalidPhysicsBody;
        }

        PxMaterial* material = m_Physics->createMaterial(max(desc.Friction, 0.0f), max(desc.Friction, 0.0f),
                                                         clamp(desc.Restitution, 0.0f, 1.0f));
        if (!material)
        {
            return kInvalidPhysicsBody;
        }
        PxShape* shape = nullptr;
        switch (desc.Shape)
        {
            case PhysicsShape::Sphere:
                shape = m_Physics->createShape(PxSphereGeometry(max(desc.Radius, 0.001f)), *material, true);
                break;
            case PhysicsShape::Capsule:
                shape = m_Physics->createShape(
                    PxCapsuleGeometry(max(desc.Radius, 0.001f), max(desc.Height * 0.5f, 0.001f)), *material, true);
                break;
            case PhysicsShape::Box:
            default:
                shape =
                    m_Physics->createShape(PxBoxGeometry(max(desc.HalfExtent.x, 0.001f), max(desc.HalfExtent.y, 0.001f),
                                                         max(desc.HalfExtent.z, 0.001f)),
                                           *material, true);
                break;
        }
        if (!shape)
        {
            material->release();
            return kInvalidPhysicsBody;
        }
        if (desc.Shape == PhysicsShape::Capsule)
        {

            shape->setLocalPose(PxTransform(PxQuat(PxHalfPi, PxVec3(0.0f, 0.0f, 1.0f))));
        }
        material->release();
        if (desc.IsTrigger)
        {
            // トリガーは押し返しの計算から外し、重なりだけを onTrigger で受け取る
            shape->setFlag(PxShapeFlag::eSIMULATION_SHAPE, false);
            shape->setFlag(PxShapeFlag::eTRIGGER_SHAPE, true);
        }
        shape->setContactOffset(max(0.02f, desc.Radius * 0.02f));
        PxFilterData filter{};
        filter.word0 = 1u << (desc.CollisionLayer & 15u);
        filter.word1 = desc.CollisionMask;
        shape->setSimulationFilterData(filter);

        PxRigidActor* actor = nullptr;
        if (desc.BodyType == PhysicsBodyType::Static)
        {
            actor = m_Physics->createRigidStatic(ToPx(desc.Transform));
        }
        else
        {
            PxRigidDynamic* dynamic = m_Physics->createRigidDynamic(ToPx(desc.Transform));
            if (dynamic)
            {
                dynamic->setLinearDamping(max(desc.LinearDamping, 0.0f));
                dynamic->setAngularDamping(max(desc.AngularDamping, 0.0f));
                dynamic->setRigidBodyFlag(PxRigidBodyFlag::eENABLE_CCD, desc.ContinuousCollision);
                dynamic->setRigidBodyFlag(PxRigidBodyFlag::eKINEMATIC, desc.BodyType == PhysicsBodyType::Kinematic);
                float shaderValue;
                if (desc.AllowSleeping)
                {
                    shaderValue = 0.005f;
                }
                else
                {
                    shaderValue = 0.0f;
                }
                dynamic->setSleepThreshold(shaderValue);
                actor = dynamic;
            }
        }
        if (!actor)
        {
            shape->release();
            return kInvalidPhysicsBody;
        }
        actor->attachShape(*shape);
        shape->release();
        actor->userData = reinterpret_cast<void*>(static_cast<uintptr_t>(desc.UserData));
        if (PxRigidDynamic* dynamic = actor->is<PxRigidDynamic>())
        {
            if (desc.BodyType == PhysicsBodyType::Dynamic)
            {
                // トリガーの形状はシミュレーション用ではないので、慣性の計算に含めるよう明示する
                PxRigidBodyExt::setMassAndUpdateInertia(*dynamic, max(desc.Mass, 0.0001f), nullptr, desc.IsTrigger);
            }
            if (desc.GravityFactor == 0.0f)
            {
                dynamic->setActorFlag(PxActorFlag::eDISABLE_GRAVITY, true);
            }
        }
        m_Scene->addActor(*actor);
        const PhysicsBodyHandle handle = m_NextBody++;
        m_Bodies.emplace(handle, BodyRecord{actor, desc.GravityFactor});
        return handle;
    }

    void DestroyBody(PhysicsBodyHandle body) override
    {
        auto it = m_Bodies.find(body);
        if (it == m_Bodies.end())
        {
            return;
        }
        m_ContactTracker.RemoveUserData(
            static_cast<uint64_t>(reinterpret_cast<uintptr_t>(it->second.Actor->userData)));
        it->second.Actor->release();
        m_Bodies.erase(it);
    }

    PhysicsMeshDebugWire ReadMeshDebugWire(PhysicsBodyHandle body) const override
    {
        PhysicsMeshDebugWire wire;
        const auto it = m_Bodies.find(body);
        if (it == m_Bodies.end())
            return wire;
        PxShape* shape = nullptr;
        if (it->second.Actor->getShapes(&shape, 1) == 1 && shape->getGeometry().getType() == PxGeometryType::eBOX)
        {
            const auto& box = static_cast<const PxBoxGeometry&>(shape->getGeometry());
            wire.BoxHalfExtent = XMFLOAT3(box.halfExtents.x, box.halfExtents.y, box.halfExtents.z);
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
        transform = FromPx(it->second.Actor->getGlobalPose());
        return true;
    }

    void SetBodyTransform(PhysicsBodyHandle body, const PhysicsTransform& transform, bool activate) override
    {
        auto it = m_Bodies.find(body);
        if (it == m_Bodies.end())
        {
            return;
        }
        it->second.Actor->setGlobalPose(ToPx(transform), activate);
        if (activate)
        {
            if (PxRigidDynamic* dynamic = it->second.Actor->is<PxRigidDynamic>())
            {
                dynamic->wakeUp();
            }
        }
    }

    bool GetBodyVelocity(PhysicsBodyHandle body, XMFLOAT3& linear, XMFLOAT3& angular) const override
    {
        const auto it = m_Bodies.find(body);
        if (it == m_Bodies.end()) return false;
        const auto* actor = it->second.Actor->is<PxRigidDynamic>();
        if (!actor) return false;
        const auto v = actor->getLinearVelocity();
        const auto w = actor->getAngularVelocity();
        linear = {v.x, v.y, v.z};
        angular = {w.x, w.y, w.z};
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
        if (PxRigidDynamic* dynamic = it->second.Actor->is<PxRigidDynamic>())
        {
            if (!dynamic->getRigidBodyFlags().isSet(PxRigidBodyFlag::eKINEMATIC))
            {
                dynamic->setLinearVelocity(ToPx(linearVelocity));
                dynamic->setAngularVelocity(ToPx(angularVelocity));
                dynamic->wakeUp();
            }
        }
    }

    PhysicsJointHandle CreateJoint(const PhysicsJointDesc& desc) override
    {
        auto bodyA = m_Bodies.find(desc.BodyA);
        auto bodyB = m_Bodies.find(desc.BodyB);
        if (!m_Physics || bodyA == m_Bodies.end() || bodyB == m_Bodies.end())
        {
            return kInvalidPhysicsJoint;
        }
        const PxTransform worldFrame = ToPx(desc.Frame);
        const PxTransform localA = bodyA->second.Actor->getGlobalPose().getInverse() * worldFrame;
        const PxTransform localB = bodyB->second.Actor->getGlobalPose().getInverse() * worldFrame;
        PxD6Joint* joint = PxD6JointCreate(*m_Physics, bodyA->second.Actor, localA, bodyB->second.Actor, localB);
        if (!joint)
        {
            return kInvalidPhysicsJoint;
        }

        const float linearMin[3] = {desc.LinearLimitMin.x, desc.LinearLimitMin.y, desc.LinearLimitMin.z};
        const float linearMax[3] = {desc.LinearLimitMax.x, desc.LinearLimitMax.y, desc.LinearLimitMax.z};
        const float linearSpring[3] = {desc.LinearSpring.x, desc.LinearSpring.y, desc.LinearSpring.z};
        const PxD6Axis::Enum linearAxes[3] = {PxD6Axis::eX, PxD6Axis::eY, PxD6Axis::eZ};
        for (int axis = 0; axis < 3; ++axis)
        {
            PxD6Motion::Enum motion;
            if (linearMax[axis] > linearMin[axis])
            {
                motion = PxD6Motion::eLIMITED;
            }
            else
            {
                motion = PxD6Motion::eLOCKED;
            }
            joint->setMotion(linearAxes[axis], motion);
            if (linearMax[axis] > linearMin[axis])
            {
                PxJointLinearLimitPair limit(linearMin[axis], linearMax[axis],
                                             PxSpring(max(linearSpring[axis], 0.0f), 0.0f));
                joint->setLinearLimit(linearAxes[axis], limit);
            }
        }

        PxD6Motion::Enum motionValue;
        if (desc.AngularLimitMax.x > desc.AngularLimitMin.x)
        {
            motionValue = PxD6Motion::eLIMITED;
        }
        else
        {
            motionValue = PxD6Motion::eLOCKED;
        }
        joint->setMotion(PxD6Axis::eTWIST, motionValue);
        if (desc.AngularLimitMax.x > desc.AngularLimitMin.x)
        {
            joint->setTwistLimit(PxJointAngularLimitPair(desc.AngularLimitMin.x, desc.AngularLimitMax.x,
                                                         PxSpring(max(desc.AngularSpring.x, 0.0f), 0.0f)));
        }
        const bool swingY = desc.AngularLimitMax.y > desc.AngularLimitMin.y;
        const bool swingZ = desc.AngularLimitMax.z > desc.AngularLimitMin.z;
        PxD6Motion::Enum motion3;
        if (swingY)
        {
            motion3 = PxD6Motion::eLIMITED;
        }
        else
        {
            motion3 = PxD6Motion::eLOCKED;
        }
        joint->setMotion(PxD6Axis::eSWING1, motion3);
        PxD6Motion::Enum motion4;
        if (swingZ)
        {
            motion4 = PxD6Motion::eLIMITED;
        }
        else
        {
            motion4 = PxD6Motion::eLOCKED;
        }
        joint->setMotion(PxD6Axis::eSWING2, motion4);
        if (swingY || swingZ)
        {
            float shader3;
            if (swingY)
            {
                shader3 = desc.AngularLimitMin.y;
            }
            else
            {
                shader3 = 0.0f;
            }
            float shader4;
            if (swingY)
            {
                shader4 = desc.AngularLimitMax.y;
            }
            else
            {
                shader4 = 0.0f;
            }
            float shader5;
            if (swingZ)
            {
                shader5 = desc.AngularLimitMin.z;
            }
            else
            {
                shader5 = 0.0f;
            }
            float shader6;
            if (swingZ)
            {
                shader6 = desc.AngularLimitMax.z;
            }
            else
            {
                shader6 = 0.0f;
            }
            joint->setPyramidSwingLimit(PxJointLimitPyramid(
                shader3, shader4, shader5, shader6, PxSpring(max(desc.AngularSpring.y, desc.AngularSpring.z), 0.0f)));
        }
        joint->setAngularDriveConfig(PxD6AngularDriveConfig::eSWING_TWIST);
        if (desc.AngularSpring.x > 0.0f)
        {
            joint->setDrive(PxD6Drive::eTWIST, PxD6JointDrive(desc.AngularSpring.x, 0.0f, PX_MAX_F32));
        }
        if (desc.AngularSpring.y > 0.0f)
        {
            joint->setDrive(PxD6Drive::eSWING1, PxD6JointDrive(desc.AngularSpring.y, 0.0f, PX_MAX_F32));
        }
        if (desc.AngularSpring.z > 0.0f)
        {
            joint->setDrive(PxD6Drive::eSWING2, PxD6JointDrive(desc.AngularSpring.z, 0.0f, PX_MAX_F32));
        }

        const PhysicsJointHandle handle = m_NextJoint++;
        m_Joints.emplace(handle, joint);
        return handle;
    }

    void DestroyJoint(PhysicsJointHandle joint) override
    {
        auto it = m_Joints.find(joint);
        if (it == m_Joints.end())
        {
            return;
        }
        it->second->release();
        m_Joints.erase(it);
    }

    void GetActiveContacts(vector<PhysicsContact>& outContacts) const override
    {
        m_ContactTracker.CopyTo(outContacts);
    }
};

unique_ptr<IPhysicsBackend> CreatePhysXPhysicsBackend()
{
    return make_unique<PhysXPhysicsBackend>();
}
