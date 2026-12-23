#include "pch.h"
#include "unavm.h"
#include "componentmanager.h"
#include "world.h"
#include "input.h"
#include "systemmanager.h"
#include "physicssystem.h"
#include "scenehierarchy.h"
#include "camera.h"
#include "transformmath.h"
#include "unagameservices.h"
#include "unavalues.h"
#include "unamatter.h"
#include "science/presentation/naturalsciencecomponent.h"
#include "imguimanager.h"
#include "editorwidgets.h"
#include "rendering/gpuscene/gpuscenechanges.h"
#include <chrono>
#include <cmath>
#include <cstdio>

namespace Una
{
    namespace
    {
        constexpr float kRadToDegFactor = 57.295779513f;
        constexpr float kDegToRadFactor = 0.0174532925f;

        // Scratch storage belongs to each entity. Start small, keeping the high-water
        // mark across calls; these are allocation hints, not script limits.
        constexpr size_t kStackSlack = 32;
        constexpr size_t kInitialCallFrames = 8;

        XMFLOAT3 ToFloat3(const Value& value)
        {
            return {value.VectorValue[0], value.VectorValue[1], value.VectorValue[2]};
        }

        XMVECTOR LoadVector3(const Value& value)
        {
            return XMVectorSet(value.VectorValue[0], value.VectorValue[1], value.VectorValue[2], 0.0f);
        }

        Value MakeFloat3Value(const XMFLOAT3& v)
        {
            return Value::MakeFloat3(v.x, v.y, v.z);
        }

        Value MakeFloat3Value(FXMVECTOR v)
        {
            XMFLOAT3 stored{};
            XMStoreFloat3(&stored, v);
            return MakeFloat3Value(stored);
        }

        bool IsLiveEntity(EntityID entity)
        {
            return entity != g_kINVALID_ENTITY && Registry::IsAlive(entity);
        }

        // Unity の Mathf.Repeat：t を [0, length) に折り返す（負の t も正しく扱う）
        float RepeatFloat(float t, float length)
        {
            if (length <= 0.0f)
            {
                return 0.0f;
            }
            return std::clamp(t - std::floor(t / length) * length, 0.0f, length);
        }

        // 2つの角度（度）の最短差分を [-180, 180] で返す
        float DeltaAngleDegrees(float current, float target)
        {
            float delta = RepeatFloat(target - current, 360.0f);
            if (delta > 180.0f)
            {
                delta -= 360.0f;
            }
            return delta;
        }

        // マウスボタン番号（0=左, 1=右, 2=中）を仮想キーコードへ変換する。範囲外は 0
        int MouseButtonToVirtualKey(int32_t button)
        {
            switch (button)
            {
                case 0:
                    return VK_LBUTTON;
                case 1:
                    return VK_RBUTTON;
                case 2:
                    return VK_MBUTTON;
                default:
                    return 0;
            }
        }

        bool EntityHasUnaComponent(EntityID entity, ValueType componentType)
        {
            if (!Registry::IsAlive(entity))
            {
                return false;
            }
            switch (componentType)
            {
                case ValueType::Transform:
                    return ComponentManager::HasComponent<TransformComponent>(entity);

                case ValueType::Physics:
                    return ComponentManager::HasComponent<PhysicsComponent>(entity);

                case ValueType::Light:
                    return ComponentManager::HasComponent<LightComponent>(entity);

                case ValueType::Material:
                    return ComponentManager::HasComponent<MaterialComponent>(entity);

                case ValueType::Camera:
                    return ComponentManager::HasComponent<CameraComponent>(entity);

                case ValueType::Move:
                    return ComponentManager::HasComponent<MoveComponent>(entity);

                case ValueType::AnimationModel:
                    return ComponentManager::HasComponent<AnimationModelComponent>(entity);

                default:
                    return false;
            }
        }

        bool AddUnaComponentToEntity(EntityID entity, ValueType componentType)
        {
            if (!Registry::IsAlive(entity))
            {
                return false;
            }
            switch (componentType)
            {
                case ValueType::Transform:
                    ComponentManager::AddComponent(entity, ComponentType::TRANSFORM);
                    return true;

                case ValueType::Physics:
                    ComponentManager::AddComponent(entity, ComponentType::PHYSICS);
                    ComponentManager::GetComponentUnchecked<PhysicsComponent>(entity).UsePhysics = true;
                    return true;

                case ValueType::Light:
                    ComponentManager::AddComponent(entity, ComponentType::LIGHT);
                    return true;

                case ValueType::Material:
                    ComponentManager::AddComponent(entity, ComponentType::MATERIAL);
                    return true;

                case ValueType::Camera:
                    ComponentManager::AddComponent(entity, ComponentType::CAMERA);
                    return true;

                case ValueType::Move:
                    ComponentManager::AddComponent(entity, ComponentType::MOVE);
                    return true;

                case ValueType::AnimationModel:
                    ComponentManager::AddComponent(entity, ComponentType::ANIMATION_MODEL);
                    return true;

                default:
                    return false;
            }
        }

        bool IsValueTruthy(const Value& val)
        {
            switch (val.Type)
            {
                case ValueType::Bool:
                    return val.BoolValue;

                case ValueType::Int:
                    return val.IntValue != 0;

                case ValueType::Float:
                    return val.VectorValue[0] != 0.0f;

                case ValueType::Entity:
                    return val.EntityValue != g_kINVALID_ENTITY && Registry::IsAlive(val.EntityValue);

                default:
                    if (IsComponentHandleType(val.Type))
                    {
                        return val.IntValue != 0 && val.EntityValue != g_kINVALID_ENTITY &&
                               EntityHasUnaComponent(val.EntityValue, val.Type);
                    }
                    return false;
            }
        }

        int32_t AllocateTransientString(ScriptRuntimeInstance& instance, std::string text)
        {
            const int32_t idx = static_cast<int32_t>(instance.StringPool.size());
            instance.StringPool.push_back(std::move(text));
            return idx;
        }

        const std::string& GetStringFromPool(const ScriptRuntimeInstance& instance, int32_t index)
        {
            static const std::string kEmpty;
            if (index < 0 || static_cast<size_t>(index) >= instance.StringPool.size())
            {
                return kEmpty;
            }
            return instance.StringPool[static_cast<size_t>(index)];
        }

        void CompactTransientStringsIfNeeded(ScriptRuntimeInstance& instance)
        {
            if (!instance.Program)
            {
                return;
            }
            const size_t literalCount = instance.Program->StringLiterals.size();
            if (instance.StringPool.size() <= literalCount + 128)
            {
                return;
            }

            std::vector<std::string> compacted(instance.Program->StringLiterals.begin(),
                                               instance.Program->StringLiterals.end());
            auto preserve = [&](std::vector<Value>& values) {
                for (Value& value : values)
                {
                    if (value.Type == ValueType::String && value.IntValue >= static_cast<int32_t>(literalCount))
                    {
                        const auto index = value.IntValue;
                        value.IntValue = static_cast<int32_t>(compacted.size());
                        compacted.push_back(GetStringFromPool(instance, index));
                    }
                }
            };
            for (auto& array : instance.Arrays)
            {
                if (array.Type == ValueType::StringArray)
                {
                    preserve(array.Items);
                }
            }
            preserve(instance.Globals);
            preserve(instance.DebugFrame.Values);
            for (auto& task : instance.Tasks)
            {
                preserve(task.Values);
            }
            instance.StringPool = std::move(compacted);
        }

        void SyncTransformMutation(EntityID entity, TransformComponent& transform)
        {
            transform.IsDirty = true;
            GpuSceneChanges::Notify(entity);
            if (ComponentManager::HasComponent<PhysicsComponent>(entity))
            {
                if (PhysicsSystem* physicsSystem = SystemManager::GetSystem<PhysicsSystem>())
                {
                    physicsSystem->SyncRuntimeBodyTransform(entity);
                }
            }
        }

        // The component stores the last requested velocity. Gravity and contacts change the live body.
        PhysicsSystem* ReadVelocity(EntityID entity, const PhysicsComponent& ph, XMFLOAT3& linear, XMFLOAT3& angular)
        {
            auto* system = SystemManager::GetSystem<PhysicsSystem>();
            if (!system || !system->GetRuntimeVelocity(entity, linear, angular))
            {
                linear = ph.Velocity;
                angular = ph.AngularVelocity;
            }
            return system;
        }

        bool ReadComponentField(ScriptRuntimeInstance& instance, const Value& owner, BuiltinFieldId fieldId,
                                Value& outResult, std::string& outError)
        {
            if (Values::ReadLength(instance, owner, outResult))
            {
                return true; // The only field of string and arrays.
            }
            if (IsVectorType(owner.Type))
            {
                switch (fieldId)
                {
                    case BuiltinFieldId::Vector_X:
                        outResult = Value::MakeFloat(owner.VectorValue[0]);
                        return true;

                    case BuiltinFieldId::Vector_Y:
                        outResult = Value::MakeFloat(owner.VectorValue[1]);
                        return true;

                    case BuiltinFieldId::Vector_Z:
                        outResult = Value::MakeFloat(owner.VectorValue[2]);
                        return true;

                    case BuiltinFieldId::Vector_W:
                        outResult = Value::MakeFloat(owner.VectorValue[3]);
                        return true;

                    default:
                        break;
                }
            }

            const EntityID entity = owner.EntityValue;
            if (!IsComponentHandleType(owner.Type) || owner.IntValue == 0 || !EntityHasUnaComponent(entity, owner.Type))
            {
                outError = std::string(GetValueTypeName(owner.Type)) +
                           " コンポーネントが存在しないオブジェクトにアクセスしました（if (auto c = GetComponent<" +
                           GetValueTypeName(owner.Type) + ">()) で確認してください）";
                return false;
            }

            switch (fieldId)
            {
                // Transform
                case BuiltinFieldId::Transform_Position: {
                    const auto& tr = ComponentManager::GetComponentUnchecked<TransformComponent>(entity);
                    outResult = Value::MakeFloat3(tr.Position.x, tr.Position.y, tr.Position.z);
                    return true;
                }

                case BuiltinFieldId::Transform_Rotation: {
                    const auto& tr = ComponentManager::GetComponentUnchecked<TransformComponent>(entity);
                    outResult = Value::MakeFloat3(tr.Rotation.x, tr.Rotation.y, tr.Rotation.z);
                    return true;
                }

                case BuiltinFieldId::Transform_EulerDegrees: {
                    const auto& tr = ComponentManager::GetComponentUnchecked<TransformComponent>(entity);
                    outResult = Value::MakeFloat3(tr.Rotation.x * kRadToDegFactor, tr.Rotation.y * kRadToDegFactor,
                                                  tr.Rotation.z * kRadToDegFactor);
                    return true;
                }

                case BuiltinFieldId::Transform_Scale: {
                    const auto& tr = ComponentManager::GetComponentUnchecked<TransformComponent>(entity);
                    outResult = Value::MakeFloat3(tr.Scale.x, tr.Scale.y, tr.Scale.z);
                    return true;
                }

                // Physics
                case BuiltinFieldId::Physics_UsePhysics:
                    outResult =
                        Value::MakeBool(ComponentManager::GetComponentUnchecked<PhysicsComponent>(entity).UsePhysics);
                    return true;

                case BuiltinFieldId::Physics_Velocity:
                case BuiltinFieldId::Physics_AngularVelocity: {
                    const auto& ph = ComponentManager::GetComponentUnchecked<PhysicsComponent>(entity);
                    XMFLOAT3 linear, angular;
                    ReadVelocity(entity, ph, linear, angular);
                    outResult = MakeFloat3Value(fieldId == BuiltinFieldId::Physics_Velocity ? linear : angular);
                    return true;
                }

                case BuiltinFieldId::Physics_Mass:
                    outResult =
                        Value::MakeFloat(ComponentManager::GetComponentUnchecked<PhysicsComponent>(entity).Mass);
                    return true;

                case BuiltinFieldId::Physics_Friction:
                    outResult =
                        Value::MakeFloat(ComponentManager::GetComponentUnchecked<PhysicsComponent>(entity).Friction);
                    return true;

                case BuiltinFieldId::Physics_Restitution:
                    outResult =
                        Value::MakeFloat(ComponentManager::GetComponentUnchecked<PhysicsComponent>(entity).Restitution);
                    return true;

                case BuiltinFieldId::Physics_UseGravity:
                    outResult =
                        Value::MakeBool(ComponentManager::GetComponentUnchecked<PhysicsComponent>(entity).UseGravity);
                    return true;

                case BuiltinFieldId::Physics_GravityFactor:
                    outResult = Value::MakeFloat(
                        ComponentManager::GetComponentUnchecked<PhysicsComponent>(entity).GravityFactor);
                    return true;

                // Light
                case BuiltinFieldId::Light_Color: {
                    const auto& lt = ComponentManager::GetComponentUnchecked<LightComponent>(entity);
                    outResult = Value::MakeFloat4(lt.Color.x, lt.Color.y, lt.Color.z, lt.Color.w);
                    return true;
                }

                case BuiltinFieldId::Light_Intensity:
                    outResult =
                        Value::MakeFloat(ComponentManager::GetComponentUnchecked<LightComponent>(entity).Intensity);
                    return true;

                case BuiltinFieldId::Light_Range:
                    outResult = Value::MakeFloat(ComponentManager::GetComponentUnchecked<LightComponent>(entity).Range);
                    return true;

                case BuiltinFieldId::Light_Direction: {
                    const auto& lt = ComponentManager::GetComponentUnchecked<LightComponent>(entity);
                    outResult = Value::MakeFloat3(lt.Direction.x, lt.Direction.y, lt.Direction.z);
                    return true;
                }

                case BuiltinFieldId::Light_IsActive:
                    outResult =
                        Value::MakeBool(ComponentManager::GetComponentUnchecked<LightComponent>(entity).IsActive);
                    return true;

                case BuiltinFieldId::Light_InnerAngle:
                    outResult =
                        Value::MakeFloat(ComponentManager::GetComponentUnchecked<LightComponent>(entity).InnerAngle);
                    return true;

                case BuiltinFieldId::Light_OuterAngle:
                    outResult =
                        Value::MakeFloat(ComponentManager::GetComponentUnchecked<LightComponent>(entity).OuterAngle);
                    return true;

                // Material
                case BuiltinFieldId::Material_BaseColor: {
                    const auto& mat = ComponentManager::GetComponentUnchecked<MaterialComponent>(entity);
                    outResult = Value::MakeFloat4(mat.BaseColor.x, mat.BaseColor.y, mat.BaseColor.z, mat.BaseColor.w);
                    return true;
                }

                case BuiltinFieldId::Material_EmissiveColor: {
                    const auto& mat = ComponentManager::GetComponentUnchecked<MaterialComponent>(entity);
                    outResult = Value::MakeFloat3(mat.EmissiveColor.x, mat.EmissiveColor.y, mat.EmissiveColor.z);
                    return true;
                }

                case BuiltinFieldId::Material_EmissiveIntensity:
                    outResult = Value::MakeFloat(
                        ComponentManager::GetComponentUnchecked<MaterialComponent>(entity).EmissiveIntensity);
                    return true;

                case BuiltinFieldId::Material_Metallic:
                    outResult =
                        Value::MakeFloat(ComponentManager::GetComponentUnchecked<MaterialComponent>(entity).Metallic);
                    return true;

                case BuiltinFieldId::Material_Roughness:
                    outResult =
                        Value::MakeFloat(ComponentManager::GetComponentUnchecked<MaterialComponent>(entity).Roughness);
                    return true;

                case BuiltinFieldId::Material_Alpha:
                    outResult =
                        Value::MakeFloat(ComponentManager::GetComponentUnchecked<MaterialComponent>(entity).Alpha);
                    return true;

                case BuiltinFieldId::Material_ToonOutlineWidth:
                    outResult = Value::MakeFloat(
                        ComponentManager::GetComponentUnchecked<MaterialComponent>(entity).ToonOutlineWidth);
                    return true;

                case BuiltinFieldId::Material_ToonOutlineColor: {
                    const auto& mat = ComponentManager::GetComponentUnchecked<MaterialComponent>(entity);
                    outResult =
                        Value::MakeFloat3(mat.ToonOutlineColor.x, mat.ToonOutlineColor.y, mat.ToonOutlineColor.z);
                    return true;
                }

                // Camera
                case BuiltinFieldId::Camera_Position: {
                    const auto& transform = ComponentManager::GetComponentUnchecked<TransformComponent>(entity);
                    outResult = Value::MakeFloat3(transform.Position.x, transform.Position.y, transform.Position.z);
                    return true;
                }

                case BuiltinFieldId::Camera_Target: {
                    const auto& cam = ComponentManager::GetComponentUnchecked<CameraComponent>(entity);
                    outResult = Value::MakeFloat3(cam.Target.x, cam.Target.y, cam.Target.z);
                    return true;
                }

                case BuiltinFieldId::Camera_Up: {
                    const auto& cam = ComponentManager::GetComponentUnchecked<CameraComponent>(entity);
                    outResult = Value::MakeFloat3(cam.Up.x, cam.Up.y, cam.Up.z);
                    return true;
                }

                case BuiltinFieldId::Camera_Fov:
                    outResult = Value::MakeFloat(ComponentManager::GetComponentUnchecked<CameraComponent>(entity).Fov);
                    return true;

                case BuiltinFieldId::Camera_NearClip:
                    outResult =
                        Value::MakeFloat(ComponentManager::GetComponentUnchecked<CameraComponent>(entity).NearClip);
                    return true;

                case BuiltinFieldId::Camera_FarClip:
                    outResult =
                        Value::MakeFloat(ComponentManager::GetComponentUnchecked<CameraComponent>(entity).FarClip);
                    return true;

                case BuiltinFieldId::Camera_Priority:
                    outResult =
                        Value::MakeInt(ComponentManager::GetComponentUnchecked<CameraComponent>(entity).Priority);
                    return true;

                // Move
                case BuiltinFieldId::Move_Direction: {
                    const auto& mv = ComponentManager::GetComponentUnchecked<MoveComponent>(entity);
                    outResult = Value::MakeFloat3(mv.Direction.x, mv.Direction.y, mv.Direction.z);
                    return true;
                }

                case BuiltinFieldId::Move_Speed:
                    outResult = Value::MakeFloat(ComponentManager::GetComponentUnchecked<MoveComponent>(entity).Speed);
                    return true;

                case BuiltinFieldId::Move_RotationSpeed:
                    outResult =
                        Value::MakeFloat(ComponentManager::GetComponentUnchecked<MoveComponent>(entity).RotationSpeed);
                    return true;

                case BuiltinFieldId::Move_CanMove:
                    outResult = Value::MakeBool(ComponentManager::GetComponentUnchecked<MoveComponent>(entity).CanMove);
                    return true;

                // AnimationModel
                case BuiltinFieldId::Animation_Speed:
                    outResult = Value::MakeFloat(
                        ComponentManager::GetComponentUnchecked<AnimationModelComponent>(entity).Speed);
                    return true;

                case BuiltinFieldId::Animation_IsPlaying:
                    outResult = Value::MakeBool(
                        ComponentManager::GetComponentUnchecked<AnimationModelComponent>(entity).IsPlaying);
                    return true;

                case BuiltinFieldId::Animation_CurrentTime:
                    outResult = Value::MakeFloat(
                        ComponentManager::GetComponentUnchecked<AnimationModelComponent>(entity).CurrentTime);
                    return true;

                case BuiltinFieldId::Animation_BlendRate:
                    outResult = Value::MakeFloat(
                        ComponentManager::GetComponentUnchecked<AnimationModelComponent>(entity).BlendRate);
                    return true;

                case BuiltinFieldId::Animation_CurrentAnimation: {
                    const auto& anim = ComponentManager::GetComponentUnchecked<AnimationModelComponent>(entity);
                    const int32_t strIdx = AllocateTransientString(instance, anim.CurrentAnimation);
                    outResult = Value::MakeStringIndex(strIdx);
                    return true;
                }

                default:
                    outError = "未対応のフィールド読み取りです";
                    return false;
            }
        }

        bool WriteComponentField(const ScriptRuntimeInstance& instance, const Value& owner, BuiltinFieldId fieldId,
                                 const Value& rhs, std::string& outError)
        {
            const EntityID entity = owner.EntityValue;
            if (!IsComponentHandleType(owner.Type) || owner.IntValue == 0 || !EntityHasUnaComponent(entity, owner.Type))
            {
                outError = std::string(GetValueTypeName(owner.Type)) +
                           " コンポーネントが存在しないオブジェクトへ書き込もうとしました";
                return false;
            }

            switch (fieldId)
            {
                // Transform
                case BuiltinFieldId::Transform_Position: {
                    auto& tr = ComponentManager::GetComponentUnchecked<TransformComponent>(entity);
                    tr.Position = {rhs.VectorValue[0], rhs.VectorValue[1], rhs.VectorValue[2]};
                    SyncTransformMutation(entity, tr);
                    return true;
                }

                case BuiltinFieldId::Transform_Rotation: {
                    auto& tr = ComponentManager::GetComponentUnchecked<TransformComponent>(entity);
                    tr.Rotation = {rhs.VectorValue[0], rhs.VectorValue[1], rhs.VectorValue[2]};
                    SyncTransformMutation(entity, tr);
                    return true;
                }

                case BuiltinFieldId::Transform_EulerDegrees: {
                    auto& tr = ComponentManager::GetComponentUnchecked<TransformComponent>(entity);
                    tr.Rotation = {rhs.VectorValue[0] * kDegToRadFactor, rhs.VectorValue[1] * kDegToRadFactor,
                                   rhs.VectorValue[2] * kDegToRadFactor};
                    SyncTransformMutation(entity, tr);
                    return true;
                }

                case BuiltinFieldId::Transform_Scale: {
                    auto& tr = ComponentManager::GetComponentUnchecked<TransformComponent>(entity);
                    tr.Scale = {rhs.VectorValue[0], rhs.VectorValue[1], rhs.VectorValue[2]};
                    tr.IsDirty = true;
                    GpuSceneChanges::Notify(entity);
                    return true;
                }

                // Physics
                case BuiltinFieldId::Physics_UsePhysics: {
                    auto& ph = ComponentManager::GetComponentUnchecked<PhysicsComponent>(entity);
                    ph.UsePhysics = rhs.BoolValue;
                    ++ph.SettingsRevision;
                    return true;
                }

                case BuiltinFieldId::Physics_Velocity:
                case BuiltinFieldId::Physics_AngularVelocity: {
                    auto& ph = ComponentManager::GetComponentUnchecked<PhysicsComponent>(entity);
                    XMFLOAT3 linear, angular;
                    auto* system = ReadVelocity(entity, ph, linear, angular);
                    auto& target = fieldId == BuiltinFieldId::Physics_Velocity ? linear : angular;
                    target = {rhs.VectorValue[0], rhs.VectorValue[1], rhs.VectorValue[2]};
                    if (system)
                    {
                        system->ApplyRuntimeVelocity(entity, linear, angular);
                    }
                    else
                    {
                        ph.Velocity = linear;
                        ph.AngularVelocity = angular;
                    }
                    return true;
                }

                case BuiltinFieldId::Physics_Mass: {
                    auto& ph = ComponentManager::GetComponentUnchecked<PhysicsComponent>(entity);
                    ph.Mass = (std::max)(rhs.VectorValue[0], 0.0001f);
                    ++ph.SettingsRevision;
                    return true;
                }

                case BuiltinFieldId::Physics_Friction: {
                    auto& ph = ComponentManager::GetComponentUnchecked<PhysicsComponent>(entity);
                    ph.Friction = (std::max)(rhs.VectorValue[0], 0.0f);
                    ++ph.SettingsRevision;
                    return true;
                }

                case BuiltinFieldId::Physics_Restitution: {
                    auto& ph = ComponentManager::GetComponentUnchecked<PhysicsComponent>(entity);
                    ph.Restitution = std::clamp(rhs.VectorValue[0], 0.0f, 1.0f);
                    ++ph.SettingsRevision;
                    return true;
                }

                case BuiltinFieldId::Physics_UseGravity: {
                    auto& ph = ComponentManager::GetComponentUnchecked<PhysicsComponent>(entity);
                    ph.UseGravity = rhs.BoolValue;
                    ++ph.SettingsRevision;
                    return true;
                }

                case BuiltinFieldId::Physics_GravityFactor: {
                    auto& ph = ComponentManager::GetComponentUnchecked<PhysicsComponent>(entity);
                    ph.GravityFactor = rhs.VectorValue[0];
                    ++ph.SettingsRevision;
                    return true;
                }

                // Light
                case BuiltinFieldId::Light_Color: {
                    auto& lt = ComponentManager::GetComponentUnchecked<LightComponent>(entity);
                    lt.Color = {rhs.VectorValue[0], rhs.VectorValue[1], rhs.VectorValue[2], rhs.VectorValue[3]};
                    EditorWidgets::ApplyLightEntityToRuntime(entity);
                    return true;
                }

                case BuiltinFieldId::Light_Intensity: {
                    auto& lt = ComponentManager::GetComponentUnchecked<LightComponent>(entity);
                    lt.Intensity = (std::max)(rhs.VectorValue[0], 0.0f);
                    EditorWidgets::ApplyLightEntityToRuntime(entity);
                    return true;
                }

                case BuiltinFieldId::Light_Range: {
                    auto& lt = ComponentManager::GetComponentUnchecked<LightComponent>(entity);
                    lt.Range = (std::max)(rhs.VectorValue[0], 0.01f);
                    EditorWidgets::ApplyLightEntityToRuntime(entity);
                    return true;
                }

                case BuiltinFieldId::Light_Direction: {
                    auto& lt = ComponentManager::GetComponentUnchecked<LightComponent>(entity);
                    lt.Direction = {rhs.VectorValue[0], rhs.VectorValue[1], rhs.VectorValue[2]};
                    EditorWidgets::ApplyLightEntityToRuntime(entity);
                    return true;
                }

                case BuiltinFieldId::Light_IsActive: {
                    auto& lt = ComponentManager::GetComponentUnchecked<LightComponent>(entity);
                    lt.IsActive = rhs.BoolValue;
                    EditorWidgets::ApplyLightEntityToRuntime(entity);
                    return true;
                }

                case BuiltinFieldId::Light_InnerAngle: {
                    auto& lt = ComponentManager::GetComponentUnchecked<LightComponent>(entity);
                    lt.InnerAngle = rhs.VectorValue[0];
                    EditorWidgets::ApplyLightEntityToRuntime(entity);
                    return true;
                }

                case BuiltinFieldId::Light_OuterAngle: {
                    auto& lt = ComponentManager::GetComponentUnchecked<LightComponent>(entity);
                    lt.OuterAngle = rhs.VectorValue[0];
                    EditorWidgets::ApplyLightEntityToRuntime(entity);
                    return true;
                }

                // Material
                case BuiltinFieldId::Material_BaseColor: {
                    auto& mat = ComponentManager::GetComponentUnchecked<MaterialComponent>(entity);
                    mat.BaseColor = {rhs.VectorValue[0], rhs.VectorValue[1], rhs.VectorValue[2], rhs.VectorValue[3]};
                    mat.LiveSurfaceOverride = true;
                    GpuSceneChanges::Notify(entity, GpuSceneDirtyFlags::Material);
                    return true;
                }

                case BuiltinFieldId::Material_EmissiveColor: {
                    auto& mat = ComponentManager::GetComponentUnchecked<MaterialComponent>(entity);
                    mat.EmissiveColor = {rhs.VectorValue[0], rhs.VectorValue[1], rhs.VectorValue[2]};
                    mat.LiveSurfaceOverride = true;
                    GpuSceneChanges::Notify(entity, GpuSceneDirtyFlags::Material);
                    return true;
                }

                case BuiltinFieldId::Material_EmissiveIntensity: {
                    auto& mat = ComponentManager::GetComponentUnchecked<MaterialComponent>(entity);
                    mat.EmissiveIntensity = (std::max)(rhs.VectorValue[0], 0.0f);
                    mat.LiveSurfaceOverride = true;
                    GpuSceneChanges::Notify(entity, GpuSceneDirtyFlags::Material);
                    return true;
                }

                case BuiltinFieldId::Material_Metallic: {
                    auto& mat = ComponentManager::GetComponentUnchecked<MaterialComponent>(entity);
                    mat.Metallic = std::clamp(rhs.VectorValue[0], 0.0f, 1.0f);
                    mat.LiveSurfaceOverride = true;
                    GpuSceneChanges::Notify(entity, GpuSceneDirtyFlags::Material);
                    return true;
                }

                case BuiltinFieldId::Material_Roughness: {
                    auto& mat = ComponentManager::GetComponentUnchecked<MaterialComponent>(entity);
                    mat.Roughness = std::clamp(rhs.VectorValue[0], 0.0f, 1.0f);
                    mat.LiveSurfaceOverride = true;
                    GpuSceneChanges::Notify(entity, GpuSceneDirtyFlags::Material);
                    return true;
                }

                case BuiltinFieldId::Material_Alpha: {
                    auto& mat = ComponentManager::GetComponentUnchecked<MaterialComponent>(entity);
                    mat.Alpha = std::clamp(rhs.VectorValue[0], 0.0f, 1.0f);
                    mat.LiveSurfaceOverride = true;
                    GpuSceneChanges::Notify(entity, GpuSceneDirtyFlags::Material);
                    return true;
                }

                case BuiltinFieldId::Material_ToonOutlineWidth: {
                    auto& mat = ComponentManager::GetComponentUnchecked<MaterialComponent>(entity);
                    mat.ToonOutlineWidth = (std::max)(rhs.VectorValue[0], 0.0f);
                    GpuSceneChanges::Notify(entity, GpuSceneDirtyFlags::Material);
                    return true;
                }

                case BuiltinFieldId::Material_ToonOutlineColor: {
                    auto& mat = ComponentManager::GetComponentUnchecked<MaterialComponent>(entity);
                    mat.ToonOutlineColor = {rhs.VectorValue[0], rhs.VectorValue[1], rhs.VectorValue[2]};
                    GpuSceneChanges::Notify(entity, GpuSceneDirtyFlags::Material);
                    return true;
                }

                // Camera
                case BuiltinFieldId::Camera_Position: {
                    auto& transform = ComponentManager::GetComponentUnchecked<TransformComponent>(entity);
                    transform.Position = {rhs.VectorValue[0], rhs.VectorValue[1], rhs.VectorValue[2]};
                    SyncTransformMutation(entity, transform);
                    return true;
                }

                case BuiltinFieldId::Camera_Target: {
                    auto& cam = ComponentManager::GetComponentUnchecked<CameraComponent>(entity);
                    cam.Target = {rhs.VectorValue[0], rhs.VectorValue[1], rhs.VectorValue[2]};
                    return true;
                }

                case BuiltinFieldId::Camera_Up: {
                    auto& cam = ComponentManager::GetComponentUnchecked<CameraComponent>(entity);
                    cam.Up = {rhs.VectorValue[0], rhs.VectorValue[1], rhs.VectorValue[2]};
                    return true;
                }

                case BuiltinFieldId::Camera_Fov:
                    ComponentManager::GetComponentUnchecked<CameraComponent>(entity).Fov =
                        std::clamp(rhs.VectorValue[0], 0.05f, 3.05f);
                    return true;

                case BuiltinFieldId::Camera_NearClip:
                    ComponentManager::GetComponentUnchecked<CameraComponent>(entity).NearClip =
                        (std::max)(rhs.VectorValue[0], 0.001f);
                    return true;

                case BuiltinFieldId::Camera_FarClip:
                    ComponentManager::GetComponentUnchecked<CameraComponent>(entity).FarClip =
                        (std::max)(rhs.VectorValue[0], 0.01f);
                    return true;

                case BuiltinFieldId::Camera_Priority:
                    ComponentManager::GetComponentUnchecked<CameraComponent>(entity).Priority = rhs.IntValue;
                    return true;

                // Move
                case BuiltinFieldId::Move_Direction: {
                    auto& mv = ComponentManager::GetComponentUnchecked<MoveComponent>(entity);
                    mv.Direction = {rhs.VectorValue[0], rhs.VectorValue[1], rhs.VectorValue[2]};
                    return true;
                }

                case BuiltinFieldId::Move_Speed:
                    ComponentManager::GetComponentUnchecked<MoveComponent>(entity).Speed = rhs.VectorValue[0];
                    return true;

                case BuiltinFieldId::Move_RotationSpeed:
                    ComponentManager::GetComponentUnchecked<MoveComponent>(entity).RotationSpeed = rhs.VectorValue[0];
                    return true;

                case BuiltinFieldId::Move_CanMove:
                    ComponentManager::GetComponentUnchecked<MoveComponent>(entity).CanMove = rhs.BoolValue;
                    return true;

                // AnimationModel
                case BuiltinFieldId::Animation_Speed:
                    ComponentManager::GetComponentUnchecked<AnimationModelComponent>(entity).Speed = rhs.VectorValue[0];
                    return true;

                case BuiltinFieldId::Animation_IsPlaying:
                    ComponentManager::GetComponentUnchecked<AnimationModelComponent>(entity).IsPlaying = rhs.BoolValue;
                    return true;

                case BuiltinFieldId::Animation_CurrentTime:
                    ComponentManager::GetComponentUnchecked<AnimationModelComponent>(entity).CurrentTime =
                        (std::max)(rhs.VectorValue[0], 0.0f);
                    return true;

                case BuiltinFieldId::Animation_BlendRate:
                    ComponentManager::GetComponentUnchecked<AnimationModelComponent>(entity).BlendRate =
                        std::clamp(rhs.VectorValue[0], 0.0f, 1.0f);
                    return true;

                case BuiltinFieldId::Animation_CurrentAnimation:
                    ComponentManager::GetComponentUnchecked<AnimationModelComponent>(entity).CurrentAnimation =
                        GetStringFromPool(instance, rhs.IntValue);
                    return true;

                default:
                    outError = "未対応のフィールド書き込みです";
                    return false;
            }
        }
    }

    void VirtualMachine::ResetPlaySession()
    {
        s_PlayTimeSeconds = 0.0f;
        s_CurrentDeltaTime = 1.0f / 60.0f;
        GameServices::ResetPlaySession();
    }

    void VirtualMachine::AdvancePlayTime(float deltaTime)
    {
        s_CurrentDeltaTime = deltaTime;
        s_PlayTimeSeconds += deltaTime;
        GameServices::AdvanceFrame(deltaTime);
    }

    float VirtualMachine::GetPlayTimeSeconds()
    {
        return s_PlayTimeSeconds;
    }

    void VirtualMachine::DestroyRuntimeSpawnedEntities()
    {
        for (const auto& spawned : s_RuntimeSpawnedEntities)
        {
            if (Registry::IsCurrent(spawned))
            {
                World::DestroyEntity(Entity(spawned.Id));
            }
        }
        s_RuntimeSpawnedEntities.clear();
    }

    void VirtualMachine::AppendConsoleLog(ConsoleLogLevel level, EntityID entity, const std::string& message)
    {
        if (s_ConsoleLogs.size() >= kMaxConsoleLogs)
        {
            s_ConsoleLogs.pop_front();
        }
        s_ConsoleLogs.push_back({level, s_PlayTimeSeconds, entity, message});

        const char* prefix = "[UNA]";
        if (level == ConsoleLogLevel::Warning)
        {
            prefix = "[UNA Warning]";
        }
        else if (level == ConsoleLogLevel::Error)
        {
            prefix = "[UNA Error]";
        }
        ImGuiManager::AddLog("%s %s", prefix, message.c_str());
    }

    const std::deque<ConsoleLogEntry>& VirtualMachine::GetConsoleLogs()
    {
        return s_ConsoleLogs;
    }

    void VirtualMachine::ClearConsoleLogs()
    {
        s_ConsoleLogs.clear();
    }

    std::string VirtualMachine::FormatValueToString(const ScriptRuntimeInstance& instance, const Value& value)
    {
        char buffer[128]{};
        switch (value.Type)
        {
            case ValueType::Void:
                return "void";

            case ValueType::Bool:
                if (value.BoolValue)
                {
                    return "true";
                }
                return "false";

            case ValueType::Int:
                std::snprintf(buffer, sizeof(buffer), "%d", value.IntValue);
                return buffer;

            case ValueType::Float:
                std::snprintf(buffer, sizeof(buffer), "%.6g", value.VectorValue[0]);
                return buffer;

            case ValueType::Float2:
                std::snprintf(buffer, sizeof(buffer), "(%.3f, %.3f)", value.VectorValue[0], value.VectorValue[1]);
                return buffer;

            case ValueType::Float3:
                std::snprintf(buffer, sizeof(buffer), "(%.3f, %.3f, %.3f)", value.VectorValue[0], value.VectorValue[1],
                              value.VectorValue[2]);
                return buffer;

            case ValueType::Float4:
                std::snprintf(buffer, sizeof(buffer), "(%.3f, %.3f, %.3f, %.3f)", value.VectorValue[0],
                              value.VectorValue[1], value.VectorValue[2], value.VectorValue[3]);
                return buffer;

            case ValueType::String:
                return GetStringFromPool(instance, value.IntValue);

            case ValueType::Entity:
                if (value.EntityValue == g_kINVALID_ENTITY || !Registry::IsAlive(value.EntityValue))
                {
                    return "Entity(null)";
                }
                std::snprintf(buffer, sizeof(buffer), "Entity(#%u)", value.EntityValue);
                return buffer;

            default:
                if (IsArrayType(value.Type))
                {
                    constexpr size_t shown = 32;
                    const ScriptArray* array = Values::FindArray(instance, value);
                    std::string text = "[";
                    for (size_t i = 0; array && i < (std::min)(array->Items.size(), shown); ++i)
                    {
                        text += (i ? ", " : "") + FormatValueToString(instance, array->Items[i]);
                    }
                    if (array && array->Items.size() > shown)
                    {
                        text += ", ...（全 " + std::to_string(array->Items.size()) + " 個）";
                    }
                    return text + "]";
                }
                if (IsComponentHandleType(value.Type))
                {
                    if (value.IntValue == 0 || value.EntityValue == g_kINVALID_ENTITY)
                    {
                        return std::string(GetValueTypeName(value.Type)) + "(null)";
                    }
                    std::snprintf(buffer, sizeof(buffer), "%s(#%u)", GetValueTypeName(value.Type), value.EntityValue);
                    return buffer;
                }
                return "";
        }
    }

    void VirtualMachine::ApplyPropertyOverrides(ScriptRuntimeInstance& instance,
                                                const std::vector<SerializedPropertyValue>& propertyOverrides)
    {
        if (!instance.Program)
        {
            return;
        }

        for (const auto& prop : instance.Program->EditableProperties)
        {
            if (prop.GlobalSlot >= instance.Globals.size())
            {
                continue;
            }
            for (const auto& saved : propertyOverrides)
            {
                if (saved.Name != prop.Name || saved.Type != prop.Type)
                {
                    continue;
                }

                Value& slotVal = instance.Globals[prop.GlobalSlot];
                slotVal.Type = prop.Type;
                switch (prop.Type)
                {
                    case ValueType::Bool:
                        slotVal.BoolValue = saved.BoolValue;
                        break;

                    case ValueType::Int:
                        slotVal.IntValue = saved.IntValue;
                        break;

                    case ValueType::Float:
                        slotVal.VectorValue[0] = saved.VectorValue.x;
                        break;

                    case ValueType::Float2:
                        slotVal.VectorValue[0] = saved.VectorValue.x;
                        slotVal.VectorValue[1] = saved.VectorValue.y;
                        break;

                    case ValueType::Float3:
                        slotVal.VectorValue[0] = saved.VectorValue.x;
                        slotVal.VectorValue[1] = saved.VectorValue.y;
                        slotVal.VectorValue[2] = saved.VectorValue.z;
                        break;

                    case ValueType::Float4:
                        slotVal.VectorValue[0] = saved.VectorValue.x;
                        slotVal.VectorValue[1] = saved.VectorValue.y;
                        slotVal.VectorValue[2] = saved.VectorValue.z;
                        slotVal.VectorValue[3] = saved.VectorValue.w;
                        break;

                    case ValueType::String:
                        slotVal.IntValue = AllocateTransientString(instance, saved.StringValue);
                        break;

                    case ValueType::Entity:
                        slotVal.EntityValue = saved.EntityValue;
                        slotVal.IntValue = (saved.EntityValue != g_kINVALID_ENTITY) ? 1 : 0;
                        break;

                    default:
                        break;
                }
                break;
            }
        }
    }

    bool VirtualMachine::InitializeInstance(ScriptRuntimeInstance& instance,
                                            const std::shared_ptr<CompiledProgram>& program, EntityID entity,
                                            const std::vector<SerializedPropertyValue>& propertyOverrides)
    {
        instance.Program = program;
        instance.HasRuntimeError = false;
        instance.RuntimeErrorMessage.clear();
        instance.RuntimeErrorLine = 1;
        instance.Started = false;
        instance.GlobalsInitialized = false;

        if (!program)
        {
            return false;
        }

        instance.StringPool = program->StringLiterals;
        instance.Arrays.clear();
        instance.ArrayElements = 0;
        instance.FloatKernels.clear();
        char enableJit[2]{};
        if (GetEnvironmentVariableA("DX12_UNA_FLOAT_JIT", enableJit, sizeof(enableJit)) == 1 && enableJit[0] == '1')
        {
            instance.FloatKernels.resize(program->Functions.size());
            size_t compiledCount = 0;
            for (size_t i = 0; i < program->Functions.size() && compiledCount < 32; ++i)
            {
                auto& kernel = instance.FloatKernels[i];
                kernel = FloatKernel::Compile(*program, program->Functions[i]);
                if (kernel.Code) ++compiledCount;
            }
        }
        instance.Tasks.clear();
        instance.DebugFrame = {};
        instance.Step = instance.Resume = false;
        instance.LastUpdateSteps = 0;
        // Typed from the start: an initializer may call a function that reads a later variable.
        instance.Globals.clear();
        for (const auto& global : program->Globals)
        {
            instance.Globals.push_back(Values::DefaultValue(global.Type));
        }
        instance.CallFrames.clear();
        instance.CallFrames.reserve(kInitialCallFrames);

        if (program->InitGlobalsFunctionIndex >= 0)
        {
            if (!ExecuteFunction(instance, entity, program->InitGlobalsFunctionIndex, nullptr, 0, nullptr))
            {
                return false;
            }
        }
        instance.GlobalsInitialized = true;
        ApplyPropertyOverrides(instance, propertyOverrides);
        return true;
    }

    bool VirtualMachine::InvokeOnStart(ScriptRuntimeInstance& instance, EntityID entity)
    {
        if (!instance.Program || instance.HasCompileError || instance.HasRuntimeError)
        {
            return false;
        }
        instance.Started = true;
        if (instance.Program->OnStartFunctionIndex < 0)
        {
            return true;
        }
        return ExecuteFunction(instance, entity, instance.Program->OnStartFunctionIndex, nullptr, 0, nullptr);
    }

    bool VirtualMachine::InvokeOnUpdate(ScriptRuntimeInstance& instance, EntityID entity, float deltaTime)
    {
        if (!instance.Program || instance.HasCompileError || instance.HasRuntimeError)
        {
            return false;
        }
        if (instance.DebugFrame.Function >= 0 && !instance.Resume && !instance.Step)
        {
            return true;
        }

        const auto beginTime = std::chrono::steady_clock::now();
        instance.LastUpdateSteps = 0;
        if (instance.Program->OnUpdateFunctionIndex < 0 || instance.DebugFrame.Function >= 0)
        {
            CompactTransientStringsIfNeeded(instance);
        }
        bool ok = true;
        if (instance.DebugFrame.Function >= 0)
        {
            ok = ExecuteFunction(instance, entity, instance.DebugFrame.Function, nullptr, 0, nullptr,
                                 &instance.DebugFrame, true);
        }
        else if (instance.Program->OnUpdateFunctionIndex >= 0)
        {
            const Value dtArg = Value::MakeFloat(deltaTime);
            ok = ExecuteFunction(instance, entity, instance.Program->OnUpdateFunctionIndex, &dtArg,
                                 instance.Program->OnUpdateTakesDeltaTime ? 1 : 0, nullptr, nullptr, true);
        }
        // Only run each queued coroutine once per update, including wait(0).
        size_t count = instance.Tasks.size();
        // Rotating a wholly sleeping queue puts every continuation back in its original
        // position. Tick in place in that case. If any is ready, keep the FIFO loop:
        // callbacks may append work, hit the task limit or stop this update on an error.
        const auto stillSleeping = [deltaTime](const SuspendedExecution& task) {
            return (task.Delay - deltaTime) > 0.0f;
        };
        // Newly scheduled coroutines are appended ready. Check the tail before scanning.
        if (count != 0 && ok && instance.DebugFrame.Function < 0 && stillSleeping(instance.Tasks.back()) &&
            std::all_of(instance.Tasks.begin(), instance.Tasks.end() - 1, stillSleeping))
        {
            for (auto& task : instance.Tasks)
                task.Delay -= deltaTime;
            count = 0;
        }
        for (size_t i = 0; ok && instance.DebugFrame.Function < 0 && i < count; ++i)
        {
            auto task = std::move(instance.Tasks.front());
            instance.Tasks.pop_front();
            task.Delay -= deltaTime;
            if (task.Delay > 0)
            {
                instance.Tasks.push_back(std::move(task));
                continue;
            }
            ok = ExecuteFunction(instance, entity, task.Function, nullptr, 0, nullptr, &task);
        }
        const auto endTime = std::chrono::steady_clock::now();
        instance.LastUpdateMicroseconds = std::chrono::duration<double, std::micro>(endTime - beginTime).count();
        return ok;
    }

    bool VirtualMachine::InvokeOnDestroy(ScriptRuntimeInstance& instance, EntityID entity)
    {
        if (!instance.Program || instance.HasCompileError || instance.HasRuntimeError)
        {
            return false;
        }
        if (instance.Program->OnDestroyFunctionIndex < 0)
        {
            return true;
        }
        return ExecuteFunction(instance, entity, instance.Program->OnDestroyFunctionIndex, nullptr, 0, nullptr);
    }

    bool VirtualMachine::InvokeOnFixedUpdate(ScriptRuntimeInstance& instance, EntityID entity, float fixedDeltaTime)
    {
        if (!instance.Program || instance.HasCompileError || instance.HasRuntimeError)
        {
            return false;
        }
        if (instance.Program->OnFixedUpdateFunctionIndex < 0)
        {
            return true;
        }
        if (instance.Program->OnFixedUpdateTakesDeltaTime)
        {
            const Value dtArg = Value::MakeFloat(fixedDeltaTime);
            return ExecuteFunction(instance, entity, instance.Program->OnFixedUpdateFunctionIndex, &dtArg, 1,
                                   nullptr);
        }
        return ExecuteFunction(instance, entity, instance.Program->OnFixedUpdateFunctionIndex, nullptr, 0, nullptr);
    }

    bool VirtualMachine::InvokeContactCallback(ScriptRuntimeInstance& instance, EntityID entity,
                                               ContactCallback callback, EntityID other, const XMFLOAT3& point,
                                               const XMFLOAT3& normal)
    {
        if (!instance.Program || instance.HasCompileError || instance.HasRuntimeError)
        {
            return false;
        }
        const ContactCallbackEntry& entry = instance.Program->GetContactCallback(callback);
        if (entry.FunctionIndex < 0)
        {
            return true;
        }
        // 引数は宣言された数だけ渡す：(other)、(other, point, normal)
        const Value args[3] = {Value::MakeEntity(other), Value::MakeFloat3(point.x, point.y, point.z),
                               Value::MakeFloat3(normal.x, normal.y, normal.z)};
        return ExecuteFunction(instance, entity, entry.FunctionIndex, args, entry.ArgumentCount, nullptr);
    }

    // Rarely needed; kept out of the instruction loop.
    static Value* GrowStack(std::vector<Value>& stack, size_t size)
    {
        stack.resize(size);
        return stack.data();
    }

    bool VirtualMachine::ExecuteFunction(ScriptRuntimeInstance& instance, EntityID selfEntity, int32_t functionIndex,
                                         const Value* args, size_t argCount, Value* outReturnValue,
                                         SuspendedExecution* continuation, bool debugUpdate)
    {
        if (!instance.Program || functionIndex < 0 ||
            static_cast<size_t>(functionIndex) >= instance.Program->Functions.size())
        {
            return false;
        }

        if (!continuation)
        {
            Values::CollectArrays(instance);
            CompactTransientStringsIfNeeded(instance);
        }

        const CompiledProgram& program = *instance.Program;
        const CompiledFunctionInfo& entryFunction = program.Functions[static_cast<size_t>(functionIndex)];

        instance.CallFrames.clear();

        uint32_t frameBase = 0;
        uint32_t stackTop = static_cast<uint32_t>(entryFunction.LocalSlotCount);
        const size_t entrySlots = (std::max)(static_cast<size_t>(stackTop), argCount);
        if (instance.Stack.empty() || entrySlots > instance.Stack.size())
        {
            instance.Stack.resize(entrySlots + kStackSlack);
        }

        for (size_t i = 0; i < argCount; ++i)
        {
            instance.Stack[i] = args[i];
        }

        const Instruction* instructions = program.Instructions.data();
        const size_t instructionCount = program.Instructions.size();
        const Value* constants = program.Constants.data();
        Value* globals = instance.Globals.data();

        uint32_t ip = entryFunction.EntryIp;
        int previousLine = -1;
        const bool stepping = debugUpdate && instance.Step;
        if (continuation)
        {
            ip = continuation->Ip;
            frameBase = continuation->Base;
            stackTop = static_cast<uint32_t>(continuation->Values.size());
            if (instance.Stack.size() < stackTop)
            {
                instance.Stack.resize(stackTop);
            }
            std::copy(continuation->Values.begin(), continuation->Values.end(), instance.Stack.begin());
            instance.CallFrames = std::move(continuation->Frames);
            *continuation = {};
            if (debugUpdate)
            {
                previousLine = instructions[ip].SourceLine;
                instance.Step = instance.Resume = false;
            }
        }
        // Registers are passed by value. Capturing them would force every instruction to go through memory.
        const auto suspend = [&instance](SuspendedExecution& frame, int32_t function, uint32_t resumeIp, uint32_t base,
                                         uint32_t top) {
            frame.Function = function;
            frame.Ip = resumeIp;
            frame.Base = base;
            frame.Values.assign(instance.Stack.begin(), instance.Stack.begin() + top);
            frame.Frames = std::move(instance.CallFrames);
        };
        // One limit covers OnUpdate and every coroutine resumed in the same update.
        const bool shareSteps = debugUpdate || continuation;
        const uint32_t stepLimit =
            shareSteps ? kMaxInstructionsPerCall - (std::min)(instance.LastUpdateSteps, kMaxInstructionsPerCall)
                       : kMaxInstructionsPerCall;
        uint32_t executedSteps = 0;
        const auto finishSteps = [&instance, shareSteps](uint32_t steps) {
            instance.LastUpdateSteps += shareSteps ? steps : 0;
        };
        const bool watchLines = debugUpdate && (instance.BreakLine > 0 || stepping);

        auto raiseRuntimeError = [&](int line, const std::string& message) -> bool {
            instance.HasRuntimeError = true;
            instance.RuntimeErrorLine = line;
            instance.RuntimeErrorMessage = message;
            char formatted[512]{};
            std::snprintf(formatted, sizeof(formatted), "Entity #%u (行 %d): %s", selfEntity, line, message.c_str());
            AppendConsoleLog(ConsoleLogLevel::Error, selfEntity, formatted);
            return false;
        };

        // Kept outside the instance so that each instruction does not have to reload them.
        Value* stack = instance.Stack.data();
        size_t stackCapacity = instance.Stack.size();
        auto ensureStackCapacity = [&](uint32_t neededTop) {
            if (neededTop > stackCapacity)
            {
                stack = GrowStack(instance.Stack, static_cast<size_t>(neededTop) + kStackSlack);
                stackCapacity = static_cast<size_t>(neededTop) + kStackSlack;
            }
        };
        // The right operand of arithmetic and comparisons.
        const auto rightOperand = [&](const Instruction& inst) -> const Value& {
            if (inst.Flags == Instruction::kLocalOperand)
            {
                return stack[frameBase + inst.OperandB];
            }
            return inst.Flags == Instruction::kConstantOperand ? constants[inst.OperandB] : stack[--stackTop];
        };

        while (ip < instructionCount)
        {
            if (watchLines)
            {
                const int line = instructions[ip].SourceLine;
                if (line != previousLine && (stepping || line == instance.BreakLine))
                {
                    finishSteps(executedSteps);
                    suspend(instance.DebugFrame, functionIndex, ip, frameBase, stackTop);
                    return true;
                }
                previousLine = line;
            }
            if (++executedSteps > stepLimit)
            {
                finishSteps(executedSteps);
                return raiseRuntimeError(instructions[ip].SourceLine,
                                         "スクリプトの命令実行数が上限を超えました（無限ループの可能性があります）");
            }

            const Instruction& inst = instructions[ip++];

            switch (inst.Op)
            {
                case OpCode::Nop:
                    break;

                case OpCode::PushConst:
                    ensureStackCapacity(stackTop + 1);
                    stack[stackTop++] = constants[inst.OperandA];
                    break;

                case OpCode::Pop:
                    --stackTop;
                    break;

                case OpCode::Dup:
                    ensureStackCapacity(stackTop + 1);
                    stack[stackTop] = stack[stackTop - 1];
                    ++stackTop;
                    break;

                case OpCode::LoadLocal:
                    ensureStackCapacity(stackTop + 1);
                    stack[stackTop++] = stack[frameBase + inst.OperandA];
                    break;

                case OpCode::StoreLocal:
                    if (inst.OperandB != 0)
                    {
                        stack[frameBase + inst.OperandA] = stack[stackTop - 1];
                    }
                    else
                    {
                        stack[frameBase + inst.OperandA] = stack[--stackTop];
                    }
                    break;

                case OpCode::LoadGlobal:
                    ensureStackCapacity(stackTop + 1);
                    stack[stackTop++] = globals[inst.OperandA];
                    break;

                case OpCode::StoreGlobal:
                    if (inst.OperandB != 0)
                    {
                        globals[inst.OperandA] = stack[stackTop - 1];
                    }
                    else
                    {
                        globals[inst.OperandA] = stack[--stackTop];
                    }
                    break;

                case OpCode::PushSelf:
                    ensureStackCapacity(stackTop + 1);
                    stack[stackTop++] = Value::MakeEntity(selfEntity);
                    break;

                case OpCode::PushSelfTransform:
                    ensureStackCapacity(stackTop + 1);
                    stack[stackTop++] = Value::MakeComponentHandle(
                        ValueType::Transform, selfEntity, EntityHasUnaComponent(selfEntity, ValueType::Transform));
                    break;

                case OpCode::GetComponentSelf: {
                    ensureStackCapacity(stackTop + 1);
                    const ValueType compType = static_cast<ValueType>(inst.OperandA);
                    const bool present = EntityHasUnaComponent(selfEntity, compType);
                    stack[stackTop++] = Value::MakeComponentHandle(compType, selfEntity, present);
                    break;
                }

                case OpCode::HasComponentSelf: {
                    ensureStackCapacity(stackTop + 1);
                    const ValueType compType = static_cast<ValueType>(inst.OperandA);
                    stack[stackTop++] = Value::MakeBool(EntityHasUnaComponent(selfEntity, compType));
                    break;
                }

                case OpCode::AddComponentSelf: {
                    ensureStackCapacity(stackTop + 1);
                    const ValueType compType = static_cast<ValueType>(inst.OperandA);
                    const bool added = AddUnaComponentToEntity(selfEntity, compType);
                    stack[stackTop++] = Value::MakeComponentHandle(compType, selfEntity, added);
                    break;
                }

                case OpCode::GetComponentEntity: {
                    const Value targetEnt = stack[stackTop - 1];
                    const ValueType compType = static_cast<ValueType>(inst.OperandA);
                    const bool present = EntityHasUnaComponent(targetEnt.EntityValue, compType);
                    stack[stackTop - 1] = Value::MakeComponentHandle(compType, targetEnt.EntityValue, present);
                    break;
                }

                case OpCode::HasComponentEntity: {
                    const Value targetEnt = stack[stackTop - 1];
                    const ValueType compType = static_cast<ValueType>(inst.OperandA);
                    stack[stackTop - 1] = Value::MakeBool(EntityHasUnaComponent(targetEnt.EntityValue, compType));
                    break;
                }

                case OpCode::AddComponentEntity: {
                    const Value targetEnt = stack[stackTop - 1];
                    const ValueType compType = static_cast<ValueType>(inst.OperandA);
                    const bool added = AddUnaComponentToEntity(targetEnt.EntityValue, compType);
                    stack[stackTop - 1] = Value::MakeComponentHandle(compType, targetEnt.EntityValue, added);
                    break;
                }

                case OpCode::ConstructFloat2: {
                    if (inst.OperandA == 1)
                    {
                        const float s = stack[stackTop - 1].VectorValue[0];
                        stack[stackTop - 1] = Value::MakeFloat2(s, s);
                    }
                    else
                    {
                        const float y = stack[--stackTop].VectorValue[0];
                        const float x = stack[stackTop - 1].VectorValue[0];
                        stack[stackTop - 1] = Value::MakeFloat2(x, y);
                    }
                    break;
                }

                case OpCode::ConstructFloat3: {
                    if (inst.OperandA == 1)
                    {
                        const float s = stack[stackTop - 1].VectorValue[0];
                        stack[stackTop - 1] = Value::MakeFloat3(s, s, s);
                    }
                    else
                    {
                        const float z = stack[--stackTop].VectorValue[0];
                        const float y = stack[--stackTop].VectorValue[0];
                        const float x = stack[stackTop - 1].VectorValue[0];
                        stack[stackTop - 1] = Value::MakeFloat3(x, y, z);
                    }
                    break;
                }

                case OpCode::ConstructFloat4: {
                    if (inst.OperandA == 1)
                    {
                        const float s = stack[stackTop - 1].VectorValue[0];
                        stack[stackTop - 1] = Value::MakeFloat4(s, s, s, s);
                    }
                    else if (inst.OperandA == 2)
                    {
                        const float w = stack[--stackTop].VectorValue[0];
                        const Value xyz = stack[stackTop - 1];
                        stack[stackTop - 1] =
                            Value::MakeFloat4(xyz.VectorValue[0], xyz.VectorValue[1], xyz.VectorValue[2], w);
                    }
                    else
                    {
                        const float w = stack[--stackTop].VectorValue[0];
                        const float z = stack[--stackTop].VectorValue[0];
                        const float y = stack[--stackTop].VectorValue[0];
                        const float x = stack[stackTop - 1].VectorValue[0];
                        stack[stackTop - 1] = Value::MakeFloat4(x, y, z, w);
                    }
                    break;
                }

                case OpCode::GetMemberField: {
                    const Value owner = stack[stackTop - 1];
                    Value fieldVal{};
                    std::string fieldErr;
                    if (!ReadComponentField(instance, owner, static_cast<BuiltinFieldId>(inst.OperandA), fieldVal,
                                            fieldErr))
                    {
                        return raiseRuntimeError(inst.SourceLine, fieldErr);
                    }
                    stack[stackTop - 1] = fieldVal;
                    break;
                }

                case OpCode::SetMemberField: {
                    const Value rhs = stack[--stackTop];
                    const Value owner = stack[--stackTop];
                    std::string fieldErr;
                    if (!WriteComponentField(instance, owner, static_cast<BuiltinFieldId>(inst.OperandA), rhs,
                                             fieldErr))
                    {
                        return raiseRuntimeError(inst.SourceLine, fieldErr);
                    }
                    if (inst.OperandB != 0)
                    {
                        stack[stackTop++] = rhs;
                    }
                    break;
                }

                case OpCode::SetLocalVecElem: {
                    const float scalar = stack[--stackTop].VectorValue[0];
                    stack[frameBase + inst.OperandA].VectorValue[inst.OperandB & 3u] = scalar;
                    if (inst.Flags != 0)
                    {
                        stack[stackTop++] = Value::MakeFloat(scalar);
                    }
                    break;
                }

                case OpCode::SetGlobalVecElem: {
                    const float scalar = stack[--stackTop].VectorValue[0];
                    globals[inst.OperandA].VectorValue[inst.OperandB & 3u] = scalar;
                    if (inst.Flags != 0)
                    {
                        stack[stackTop++] = Value::MakeFloat(scalar);
                    }
                    break;
                }

                case OpCode::SetCompVecElem: {
                    const float scalar = stack[--stackTop].VectorValue[0];
                    const Value owner = stack[--stackTop];
                    Value currentVec{};
                    std::string err;
                    const BuiltinFieldId fieldId = static_cast<BuiltinFieldId>(inst.OperandA);
                    if (!ReadComponentField(instance, owner, fieldId, currentVec, err))
                    {
                        return raiseRuntimeError(inst.SourceLine, err);
                    }
                    currentVec.VectorValue[inst.OperandB & 3u] = scalar;
                    if (!WriteComponentField(instance, owner, fieldId, currentVec, err))
                    {
                        return raiseRuntimeError(inst.SourceLine, err);
                    }
                    if (inst.Flags != 0)
                    {
                        stack[stackTop++] = Value::MakeFloat(scalar);
                    }
                    break;
                }

                case OpCode::IntToFloat:
                    stack[stackTop - 1] = Value::MakeFloat(static_cast<float>(stack[stackTop - 1].IntValue));
                    break;

                case OpCode::FloatToInt:
                    if (!(stack[stackTop - 1].VectorValue[0] >= -2147483648.0f &&
                          stack[stackTop - 1].VectorValue[0] < 2147483648.0f))
                    {
                        return raiseRuntimeError(inst.SourceLine, "int に変換できない値です");
                    }
                    stack[stackTop - 1] = Value::MakeInt(static_cast<int32_t>(stack[stackTop - 1].VectorValue[0]));
                    break;

                case OpCode::ToBool:
                    stack[stackTop - 1] = Value::MakeBool(IsValueTruthy(stack[stackTop - 1]));
                    break;

                case OpCode::ToString: {
                    const std::string formatted = FormatValueToString(instance, stack[stackTop - 1]);
                    const int32_t strIdx = AllocateTransientString(instance, formatted);
                    stack[stackTop - 1] = Value::MakeStringIndex(strIdx);
                    break;
                }

                case OpCode::NegateInt:
                    if (stack[stackTop - 1].IntValue == INT32_MIN)
                    {
                        return raiseRuntimeError(inst.SourceLine, "整数の符号反転でオーバーフローしました");
                    }
                    stack[stackTop - 1].IntValue = -stack[stackTop - 1].IntValue;
                    break;

                case OpCode::NegateFloat:
                    stack[stackTop - 1].VectorValue[0] = -stack[stackTop - 1].VectorValue[0];
                    break;

                case OpCode::NegateVector:
                    for (uint32_t k = 0; k < inst.OperandA; ++k)
                    {
                        stack[stackTop - 1].VectorValue[k] = -stack[stackTop - 1].VectorValue[k];
                    }
                    break;

                case OpCode::LogicalNot:
                    stack[stackTop - 1] = Value::MakeBool(!stack[stackTop - 1].BoolValue);
                    break;

                case OpCode::AddInt:
                case OpCode::SubInt:
                case OpCode::MulInt:
                case OpCode::DivInt:
                case OpCode::ModInt: {
                    const int64_t b = rightOperand(inst).IntValue;
                    const int64_t a = stack[stackTop - 1].IntValue;
                    if (inst.Op == OpCode::DivInt || inst.Op == OpCode::ModInt)
                    {
                        if (b == 0)
                        {
                            return raiseRuntimeError(inst.SourceLine, "整数 0 による除算または剰余演算が発生しました");
                        }
                        if (a == INT32_MIN && b == -1)
                        {
                            return raiseRuntimeError(inst.SourceLine, "整数の除算でオーバーフローしました");
                        }
                    }
                    int64_t result = 0;
                    switch (inst.Op)
                    {
                        case OpCode::AddInt: result = a + b; break;
                        case OpCode::SubInt: result = a - b; break;
                        case OpCode::MulInt: result = a * b; break;
                        case OpCode::DivInt: result = a / b; break;
                        default: result = a % b; break;
                    }
                    if (result < INT32_MIN || result > INT32_MAX)
                    {
                        return raiseRuntimeError(inst.SourceLine, "整数演算でオーバーフローしました");
                    }
                    stack[stackTop - 1].IntValue = static_cast<int32_t>(result);
                    break;
                }

                case OpCode::AddFloat: {
                    const float b = rightOperand(inst).VectorValue[0];
                    stack[stackTop - 1].VectorValue[0] += b;
                    break;
                }

                case OpCode::SubFloat: {
                    const float b = rightOperand(inst).VectorValue[0];
                    stack[stackTop - 1].VectorValue[0] -= b;
                    break;
                }

                case OpCode::MulFloat: {
                    const float b = rightOperand(inst).VectorValue[0];
                    stack[stackTop - 1].VectorValue[0] *= b;
                    break;
                }

                case OpCode::DivFloat: {
                    const float b = rightOperand(inst).VectorValue[0];
                    if (std::fabs(b) <= 1.0e-20f)
                    {
                        stack[stackTop - 1].VectorValue[0] = 0.0f;
                    }
                    else
                    {
                        stack[stackTop - 1].VectorValue[0] /= b;
                    }
                    break;
                }

                case OpCode::ModFloat: {
                    const float b = stack[--stackTop].VectorValue[0];
                    if (std::fabs(b) <= 1.0e-20f)
                    {
                        stack[stackTop - 1].VectorValue[0] = 0.0f;
                    }
                    else
                    {
                        stack[stackTop - 1].VectorValue[0] = std::fmod(stack[stackTop - 1].VectorValue[0], b);
                    }
                    break;
                }

                case OpCode::AddVec: {
                    const Value& b = rightOperand(inst);
                    for (uint32_t k = 0; k < inst.OperandA; ++k)
                    {
                        stack[stackTop - 1].VectorValue[k] += b.VectorValue[k];
                    }
                    break;
                }

                case OpCode::SubVec: {
                    const Value& b = rightOperand(inst);
                    for (uint32_t k = 0; k < inst.OperandA; ++k)
                    {
                        stack[stackTop - 1].VectorValue[k] -= b.VectorValue[k];
                    }
                    break;
                }

                case OpCode::MulVec: {
                    const Value b = stack[--stackTop];
                    for (uint32_t k = 0; k < inst.OperandA; ++k)
                    {
                        stack[stackTop - 1].VectorValue[k] *= b.VectorValue[k];
                    }
                    break;
                }

                case OpCode::DivVec: {
                    const Value b = stack[--stackTop];
                    for (uint32_t k = 0; k < inst.OperandA; ++k)
                    {
                        if (std::fabs(b.VectorValue[k]) > 1.0e-20f)
                        {
                            stack[stackTop - 1].VectorValue[k] /= b.VectorValue[k];
                        }
                        else
                        {
                            stack[stackTop - 1].VectorValue[k] = 0.0f;
                        }
                    }
                    break;
                }

                case OpCode::MulVecScalar: {
                    const float s = rightOperand(inst).VectorValue[0];
                    for (uint32_t k = 0; k < inst.OperandA; ++k)
                    {
                        stack[stackTop - 1].VectorValue[k] *= s;
                    }
                    break;
                }

                case OpCode::DivVecScalar: {
                    const float s = stack[--stackTop].VectorValue[0];
                    const float inv = (std::fabs(s) > 1.0e-20f) ? (1.0f / s) : 0.0f;
                    for (uint32_t k = 0; k < inst.OperandA; ++k)
                    {
                        stack[stackTop - 1].VectorValue[k] *= inv;
                    }
                    break;
                }

                case OpCode::MulScalarVec: {
                    Value vec = stack[--stackTop];
                    const float s = stack[stackTop - 1].VectorValue[0];
                    for (uint32_t k = 0; k < inst.OperandA; ++k)
                    {
                        vec.VectorValue[k] *= s;
                    }
                    stack[stackTop - 1] = vec;
                    break;
                }

                case OpCode::ConcatString: {
                    const Value rightVal = stack[--stackTop];
                    const Value leftVal = stack[stackTop - 1];
                    std::string combined =
                        GetStringFromPool(instance, leftVal.IntValue) + GetStringFromPool(instance, rightVal.IntValue);
                    const int32_t newIdx = AllocateTransientString(instance, std::move(combined));
                    stack[stackTop - 1] = Value::MakeStringIndex(newIdx);
                    break;
                }

                case OpCode::EqInt: {
                    const int32_t b = rightOperand(inst).IntValue;
                    stack[stackTop - 1] = Value::MakeBool(stack[stackTop - 1].IntValue == b);
                    break;
                }

                case OpCode::NeqInt: {
                    const int32_t b = rightOperand(inst).IntValue;
                    stack[stackTop - 1] = Value::MakeBool(stack[stackTop - 1].IntValue != b);
                    break;
                }

                case OpCode::LtInt: {
                    const int32_t b = rightOperand(inst).IntValue;
                    stack[stackTop - 1] = Value::MakeBool(stack[stackTop - 1].IntValue < b);
                    break;
                }

                case OpCode::LeInt: {
                    const int32_t b = rightOperand(inst).IntValue;
                    stack[stackTop - 1] = Value::MakeBool(stack[stackTop - 1].IntValue <= b);
                    break;
                }

                case OpCode::GtInt: {
                    const int32_t b = rightOperand(inst).IntValue;
                    stack[stackTop - 1] = Value::MakeBool(stack[stackTop - 1].IntValue > b);
                    break;
                }

                case OpCode::GeInt: {
                    const int32_t b = rightOperand(inst).IntValue;
                    stack[stackTop - 1] = Value::MakeBool(stack[stackTop - 1].IntValue >= b);
                    break;
                }

                case OpCode::EqFloat: {
                    const float b = stack[--stackTop].VectorValue[0];
                    stack[stackTop - 1] = Value::MakeBool(stack[stackTop - 1].VectorValue[0] == b);
                    break;
                }

                case OpCode::NeqFloat: {
                    const float b = stack[--stackTop].VectorValue[0];
                    stack[stackTop - 1] = Value::MakeBool(stack[stackTop - 1].VectorValue[0] != b);
                    break;
                }

                case OpCode::LtFloat: {
                    const float b = rightOperand(inst).VectorValue[0];
                    stack[stackTop - 1] = Value::MakeBool(stack[stackTop - 1].VectorValue[0] < b);
                    break;
                }

                case OpCode::LeFloat: {
                    const float b = rightOperand(inst).VectorValue[0];
                    stack[stackTop - 1] = Value::MakeBool(stack[stackTop - 1].VectorValue[0] <= b);
                    break;
                }

                case OpCode::GtFloat: {
                    const float b = rightOperand(inst).VectorValue[0];
                    stack[stackTop - 1] = Value::MakeBool(stack[stackTop - 1].VectorValue[0] > b);
                    break;
                }

                case OpCode::GeFloat: {
                    const float b = rightOperand(inst).VectorValue[0];
                    stack[stackTop - 1] = Value::MakeBool(stack[stackTop - 1].VectorValue[0] >= b);
                    break;
                }

                case OpCode::EqBool: {
                    const bool b = stack[--stackTop].BoolValue;
                    stack[stackTop - 1] = Value::MakeBool(stack[stackTop - 1].BoolValue == b);
                    break;
                }

                case OpCode::NeqBool: {
                    const bool b = stack[--stackTop].BoolValue;
                    stack[stackTop - 1] = Value::MakeBool(stack[stackTop - 1].BoolValue != b);
                    break;
                }

                case OpCode::EqString: {
                    const Value b = stack[--stackTop];
                    const bool same = GetStringFromPool(instance, stack[stackTop - 1].IntValue) ==
                                      GetStringFromPool(instance, b.IntValue);
                    stack[stackTop - 1] = Value::MakeBool(same);
                    break;
                }

                case OpCode::NeqString: {
                    const Value b = stack[--stackTop];
                    const bool diff = GetStringFromPool(instance, stack[stackTop - 1].IntValue) !=
                                      GetStringFromPool(instance, b.IntValue);
                    stack[stackTop - 1] = Value::MakeBool(diff);
                    break;
                }

                case OpCode::EqHandle:
                case OpCode::NeqHandle: {
                    const Value b = stack[--stackTop];
                    const Value a = stack[stackTop - 1];
                    const bool aValid = IsValueTruthy(a);
                    const bool bValid = IsValueTruthy(b);
                    bool equal = false;
                    if (!aValid && !bValid)
                    {
                        equal = true;
                    }
                    else if (aValid && bValid)
                    {
                        equal = (a.EntityValue == b.EntityValue) && (a.Type == b.Type);
                    }
                    if (inst.Op == OpCode::NeqHandle)
                    {
                        equal = !equal;
                    }
                    stack[stackTop - 1] = Value::MakeBool(equal);
                    break;
                }

                case OpCode::EqVec:
                case OpCode::NeqVec: {
                    const Value b = stack[--stackTop];
                    bool equal = true;
                    for (uint32_t k = 0; k < inst.OperandA; ++k)
                    {
                        if (stack[stackTop - 1].VectorValue[k] != b.VectorValue[k])
                        {
                            equal = false;
                            break;
                        }
                    }
                    if (inst.Op == OpCode::NeqVec)
                    {
                        equal = !equal;
                    }
                    stack[stackTop - 1] = Value::MakeBool(equal);
                    break;
                }

                case OpCode::Jump:
                    ip = inst.OperandA;
                    break;

                case OpCode::JumpIfFalse:
                    if (!stack[--stackTop].BoolValue)
                    {
                        ip = inst.OperandA;
                    }
                    break;

                case OpCode::JumpIfTrue:
                    if (stack[--stackTop].BoolValue)
                    {
                        ip = inst.OperandA;
                    }
                    break;

                case OpCode::JumpIfFalsePeek:
                    if (!stack[stackTop - 1].BoolValue)
                    {
                        ip = inst.OperandA;
                    }
                    else
                    {
                        --stackTop;
                    }
                    break;

                case OpCode::JumpIfTruePeek:
                    if (stack[stackTop - 1].BoolValue)
                    {
                        ip = inst.OperandA;
                    }
                    else
                    {
                        --stackTop;
                    }
                    break;

                case OpCode::NewArray: {
                    const auto arrayType = static_cast<ValueType>(inst.OperandA);
                    std::string error;
                    stackTop -= inst.OperandB;
                    const int32_t handle =
                        Values::NewArray(instance, arrayType, stack + stackTop, inst.OperandB, error);
                    if (handle == 0)
                    {
                        return raiseRuntimeError(inst.SourceLine, error);
                    }
                    ensureStackCapacity(stackTop + 1);
                    stack[stackTop++] = Value::MakeArray(arrayType, handle);
                    break;
                }

                case OpCode::NewArraySized: {
                    const auto arrayType = static_cast<ValueType>(inst.OperandA);
                    std::string error;
                    const int32_t handle =
                        Values::NewSizedArray(instance, arrayType, stack[stackTop - 1].IntValue, error);
                    if (handle == 0)
                    {
                        return raiseRuntimeError(inst.SourceLine, error);
                    }
                    stack[stackTop - 1] = Value::MakeArray(arrayType, handle);
                    break;
                }

                case OpCode::LoadElement:
                case OpCode::LoadElementPeek: {
                    std::string error;
                    const Value* element =
                        Values::Element(instance, stack[stackTop - 2], stack[stackTop - 1], error);
                    if (!element)
                    {
                        return raiseRuntimeError(inst.SourceLine, error);
                    }
                    if (inst.Op == OpCode::LoadElement)
                    {
                        stack[stackTop - 2] = *element;
                        --stackTop;
                    }
                    else
                    {
                        ensureStackCapacity(stackTop + 1);
                        stack[stackTop++] = *element;
                    }
                    break;
                }

                case OpCode::StoreElement: {
                    std::string error;
                    Value* element = Values::Element(instance, stack[stackTop - 3], stack[stackTop - 2], error);
                    if (!element)
                    {
                        return raiseRuntimeError(inst.SourceLine, error);
                    }
                    *element = stack[stackTop - 1];
                    stackTop -= 3;
                    if (inst.OperandB != 0)
                    {
                        stack[stackTop] = stack[stackTop + 2];
                        ++stackTop;
                    }
                    break;
                }

                case OpCode::ArrayLength:
                    Values::ReadLength(instance, Value(stack[stackTop - 1]), stack[stackTop - 1]);
                    break;

                case OpCode::InsertVecElem: {
                    const float scalar = stack[--stackTop].VectorValue[0];
                    stack[stackTop - 1].VectorValue[inst.OperandB & 3u] = scalar;
                    break;
                }

                case OpCode::Swizzle: {
                    const Value source = stack[stackTop - 1];
                    Value& target = stack[stackTop - 1];
                    target = Values::DefaultValue(static_cast<ValueType>(static_cast<uint32_t>(ValueType::Float2) +
                                                                         inst.OperandA - 2));
                    for (uint32_t k = 0; k < inst.OperandA; ++k)
                    {
                        target.VectorValue[k] = source.VectorValue[(inst.OperandB >> (2 * k)) & 3u];
                    }
                    break;
                }

                case OpCode::BitAndInt:
                case OpCode::BitOrInt:
                case OpCode::BitXorInt:
                case OpCode::ShiftLeftInt:
                case OpCode::ShiftRightInt: {
                    const int32_t b = stack[--stackTop].IntValue;
                    int32_t& a = stack[stackTop - 1].IntValue;
                    if ((inst.Op == OpCode::ShiftLeftInt || inst.Op == OpCode::ShiftRightInt) && (b < 0 || b > 31))
                    {
                        return raiseRuntimeError(inst.SourceLine, "シフト量には 0〜31 を指定してください");
                    }
                    switch (inst.Op)
                    {
                        case OpCode::BitAndInt: a &= b; break;
                        case OpCode::BitOrInt: a |= b; break;
                        case OpCode::BitXorInt: a ^= b; break;
                        case OpCode::ShiftLeftInt: a = static_cast<int32_t>(static_cast<uint32_t>(a) << b); break;
                        default: a >>= b; break;
                    }
                    break;
                }

                case OpCode::BitNotInt:
                    stack[stackTop - 1].IntValue = ~stack[stackTop - 1].IntValue;
                    break;

                case OpCode::Schedule: {
                    if (instance.Tasks.size() >= 128)
                    {
                        return raiseRuntimeError(inst.SourceLine, "同時実行できる coroutine は128個までです");
                    }
                    const auto& fn = program.Functions[inst.OperandA];
                    auto& task = instance.Tasks.emplace_back();
                    task.Function = static_cast<int32_t>(inst.OperandA);
                    task.Ip = fn.EntryIp;
                    stackTop -= inst.OperandB;
                    task.Values.assign(stack + stackTop, stack + stackTop + inst.OperandB);
                    task.Values.resize(fn.LocalSlotCount);
                    break;
                }
                case OpCode::Wait: {
                    const float seconds = stack[--stackTop].VectorValue[0];
                    if (!std::isfinite(seconds) || seconds < 0 || instance.Tasks.size() >= 128)
                    {
                        return raiseRuntimeError(inst.SourceLine, "wait の時間が無効か、coroutine が上限に達しました");
                    }
                    auto& task = instance.Tasks.emplace_back();
                    task.Delay = seconds;
                    finishSteps(executedSteps);
                    suspend(task, functionIndex, ip, frameBase, stackTop);
                    return true;
                }
                case OpCode::CallUser: {
                    if (instance.CallFrames.size() >= kMaxCallDepth)
                    {
                        return raiseRuntimeError(inst.SourceLine,
                                                 "関数呼び出しのネスト上限を超えました（無限再帰の可能性があります）");
                    }
                    const CompiledFunctionInfo& callee = program.Functions[inst.OperandA];
                    if (!instance.FloatKernels.empty() && !stepping && instance.BreakLine <= 0)
                    {
                        const auto& kernel = instance.FloatKernels[inst.OperandA];
                        if (kernel.Code && executedSteps + kernel.Cost <= stepLimit)
                        {
                            const uint32_t base = stackTop - inst.OperandB;
                            const auto run = reinterpret_cast<FloatKernel::Entry>(kernel.Code.get());
                            const float result = run(stack + base, constants);
                            ensureStackCapacity(base + 1);
                            stack[base] = Value::MakeFloat(result);
                            stackTop = base + 1;
                            executedSteps += kernel.Cost;
                            break;
                        }
                    }
                    instance.CallFrames.push_back({ip, functionIndex, frameBase});
                    frameBase = stackTop - inst.OperandB;
                    stackTop = frameBase + callee.LocalSlotCount;
                    ensureStackCapacity(stackTop + 16);
                    ip = callee.EntryIp;
                    functionIndex = static_cast<int32_t>(inst.OperandA);
                    break;
                }

                case OpCode::Return: {
                    Value returnValue = Value::MakeVoid();
                    if (inst.OperandA != 0)
                    {
                        returnValue = stack[--stackTop];
                    }
                    stackTop = frameBase;
                    if (instance.CallFrames.empty())
                    {
                        finishSteps(executedSteps);
                        if (outReturnValue)
                        {
                            *outReturnValue = returnValue;
                        }
                        return true;
                    }
                    const CallFrame caller = instance.CallFrames.back();
                    instance.CallFrames.pop_back();
                    ip = caller.ReturnIp;
                    functionIndex = caller.FunctionIndex;
                    frameBase = caller.FrameBase;
                    if (inst.OperandA != 0)
                    {
                        stack[stackTop++] = returnValue;
                    }
                    break;
                }

                case OpCode::CallBuiltinStatic: {
                    const BuiltinFunctionId fnId = static_cast<BuiltinFunctionId>(inst.OperandA);
                    const uint32_t argBase = stackTop - inst.OperandB;
                    Value ret = Value::MakeVoid();
                    bool hasRet = true;

                    switch (fnId)
                    {
                        case BuiltinFunctionId::String_FromFloat:
                            ret = Value::MakeStringIndex(AllocateTransientString(
                                instance, Values::FormatFloat(stack[argBase].VectorValue[0], stack[argBase + 1].IntValue)));
                            break;

                        case BuiltinFunctionId::Math_MinInt:
                            ret = Value::MakeInt((std::min)(stack[argBase].IntValue, stack[argBase + 1].IntValue));
                            break;

                        case BuiltinFunctionId::Math_MaxInt:
                            ret = Value::MakeInt((std::max)(stack[argBase].IntValue, stack[argBase + 1].IntValue));
                            break;

                        case BuiltinFunctionId::Math_ClampInt:
                            ret = Value::MakeInt((std::max)(
                                stack[argBase + 1].IntValue,
                                (std::min)(stack[argBase].IntValue, stack[argBase + 2].IntValue)));
                            break;

                        case BuiltinFunctionId::Math_AbsInt:
                            if (stack[argBase].IntValue == INT32_MIN)
                            {
                                return raiseRuntimeError(inst.SourceLine, "整数の絶対値でオーバーフローしました");
                            }
                            ret = Value::MakeInt(std::abs(stack[argBase].IntValue));
                            break;

                        case BuiltinFunctionId::Math_Damp: {
                            const float target = stack[argBase + 1].VectorValue[0];
                            const float exponent = -stack[argBase + 2].VectorValue[0] * stack[argBase + 3].VectorValue[0];
                            ret = Value::MakeFloat(target + (stack[argBase].VectorValue[0] - target) *
                                                                std::exp((std::min)(exponent, 0.0f)));
                            break;
                        }

                        case BuiltinFunctionId::Math_Remap: {
                            const float from = stack[argBase + 1].VectorValue[0];
                            const float range = stack[argBase + 2].VectorValue[0] - from;
                            const float t = std::fabs(range) > 1.0e-20f
                                                ? std::clamp((stack[argBase].VectorValue[0] - from) / range, 0.0f, 1.0f)
                                                : 0.0f;
                            const float to = stack[argBase + 3].VectorValue[0];
                            ret = Value::MakeFloat(to + (stack[argBase + 4].VectorValue[0] - to) * t);
                            break;
                        }

                        case BuiltinFunctionId::Math_PerlinNoise:
                            ret = Value::MakeFloat(
                                Values::PerlinNoise(stack[argBase].VectorValue[0], stack[argBase + 1].VectorValue[0]));
                            break;

                        // Input::
                        case BuiltinFunctionId::Input_IsKeyHeld_Name: {
                            const int vk = ApiCatalog::ResolveVirtualKeyFromName(
                                GetStringFromPool(instance, stack[argBase].IntValue));
                            ret = Value::MakeBool(vk != 0 && Input::IsKeyHeld(vk));
                            break;
                        }

                        case BuiltinFunctionId::Input_IsKeyHeld_Code:
                            ret = Value::MakeBool(Input::IsKeyHeld(stack[argBase].IntValue));
                            break;

                        case BuiltinFunctionId::Input_IsKeyPress_Name: {
                            const int vk = ApiCatalog::ResolveVirtualKeyFromName(
                                GetStringFromPool(instance, stack[argBase].IntValue));
                            ret = Value::MakeBool(vk != 0 && Input::IsKeyPress(vk));
                            break;
                        }

                        case BuiltinFunctionId::Input_IsKeyPress_Code:
                            ret = Value::MakeBool(Input::IsKeyPress(stack[argBase].IntValue));
                            break;

                        case BuiltinFunctionId::Input_GetAxis: {
                            const int negVk = ApiCatalog::ResolveVirtualKeyFromName(
                                GetStringFromPool(instance, stack[argBase].IntValue));
                            const int posVk = ApiCatalog::ResolveVirtualKeyFromName(
                                GetStringFromPool(instance, stack[argBase + 1].IntValue));
                            float axis = 0.0f;
                            if (negVk != 0 && Input::IsKeyHeld(negVk))
                            {
                                axis -= 1.0f;
                            }
                            if (posVk != 0 && Input::IsKeyHeld(posVk))
                            {
                                axis += 1.0f;
                            }
                            ret = Value::MakeFloat(axis);
                            break;
                        }

                        case BuiltinFunctionId::Input_GetMoveInput: {
                            float mx = 0.0f;
                            float my = 0.0f;
                            if (Input::IsKeyHeld('A') || Input::IsKeyHeld(VK_LEFT))
                            {
                                mx -= 1.0f;
                            }
                            if (Input::IsKeyHeld('D') || Input::IsKeyHeld(VK_RIGHT))
                            {
                                mx += 1.0f;
                            }
                            if (Input::IsKeyHeld('S') || Input::IsKeyHeld(VK_DOWN))
                            {
                                my -= 1.0f;
                            }
                            if (Input::IsKeyHeld('W') || Input::IsKeyHeld(VK_UP))
                            {
                                my += 1.0f;
                            }
                            const float lenSq = mx * mx + my * my;
                            if (lenSq > 1.0001f)
                            {
                                const float invLen = 1.0f / std::sqrt(lenSq);
                                mx *= invLen;
                                my *= invLen;
                            }
                            ret = Value::MakeFloat2(mx, my);
                            break;
                        }

                        case BuiltinFunctionId::Input_GetMouseDelta: {
                            const POINT delta = Input::GetMouseDelta();
                            ret = Value::MakeFloat2(static_cast<float>(delta.x), static_cast<float>(delta.y));
                            break;
                        }

                        // World::
                        case BuiltinFunctionId::World_GetDeltaTime:
                            ret = Value::MakeFloat(World::GetDeltaTime());
                            break;

                        case BuiltinFunctionId::World_GetRawDeltaTime:
                            ret = Value::MakeFloat(World::GetRawDeltaTime());
                            break;

                        case BuiltinFunctionId::World_GetTime:
                            ret = Value::MakeFloat(s_PlayTimeSeconds);
                            break;

                        case BuiltinFunctionId::World_GetFrameRate:
                            ret = Value::MakeFloat(World::GetFrameRate());
                            break;

                        case BuiltinFunctionId::World_FindEntity: {
                            const std::string& name = GetStringFromPool(instance, stack[argBase].IntValue);
                            ret = Value::MakeEntity(World::FindEntityByName(name));
                            break;
                        }

                        case BuiltinFunctionId::World_CreateEntity: {
                            const std::string name = GetStringFromPool(instance, stack[argBase].IntValue);
                            Entity created = World::CreateEntity();
                            created.Add<NameComponent>().Add<TransformComponent>();
                            if (!name.empty())
                            {
                                created.SetName(name);
                            }
                            // Stop must not delete an unrelated entity that reused this numeric ID.
                            const auto spawned = Registry::GetEntityRef(created.GetID());
                            if (spawned.Id != g_kINVALID_ENTITY)
                            {
                                s_RuntimeSpawnedEntities.push_back(spawned);
                            }
                            ret = Value::MakeEntity(created.GetID());
                            break;
                        }

                        case BuiltinFunctionId::Camera_GetMainCamera: {
                            const EntityID entity = Camera::GetCameraEntity();
                            const bool valid = IsLiveEntity(entity) &&
                                               ComponentManager::HasComponent<CameraComponent>(entity);
                            ret = Value::MakeComponentHandle(ValueType::Camera, entity, valid);
                            break;
                        }

                        case BuiltinFunctionId::World_DestroyEntity: {
                            const EntityID target = stack[argBase].EntityValue;
                            if (target != g_kINVALID_ENTITY && Registry::IsAlive(target))
                            {
                                World::DestroyEntity(Entity(target));
                            }
                            hasRet = false;
                            break;
                        }

                        // Math::
                        case BuiltinFunctionId::Math_Sin:
                            ret = Value::MakeFloat(std::sin(stack[argBase].VectorValue[0]));
                            break;

                        case BuiltinFunctionId::Math_Cos:
                            ret = Value::MakeFloat(std::cos(stack[argBase].VectorValue[0]));
                            break;

                        case BuiltinFunctionId::Math_Tan:
                            ret = Value::MakeFloat(std::tan(stack[argBase].VectorValue[0]));
                            break;

                        case BuiltinFunctionId::Math_Asin:
                            ret = Value::MakeFloat(std::asin(std::clamp(stack[argBase].VectorValue[0], -1.0f, 1.0f)));
                            break;

                        case BuiltinFunctionId::Math_Acos:
                            ret = Value::MakeFloat(std::acos(std::clamp(stack[argBase].VectorValue[0], -1.0f, 1.0f)));
                            break;

                        case BuiltinFunctionId::Math_Atan2:
                            ret = Value::MakeFloat(
                                std::atan2(stack[argBase].VectorValue[0], stack[argBase + 1].VectorValue[0]));
                            break;

                        case BuiltinFunctionId::Math_Sqrt:
                            ret = Value::MakeFloat(std::sqrt((std::max)(stack[argBase].VectorValue[0], 0.0f)));
                            break;

                        case BuiltinFunctionId::Math_Abs:
                            ret = Value::MakeFloat(std::fabs(stack[argBase].VectorValue[0]));
                            break;

                        case BuiltinFunctionId::Math_Min:
                            ret = Value::MakeFloat(
                                (std::min)(stack[argBase].VectorValue[0], stack[argBase + 1].VectorValue[0]));
                            break;

                        case BuiltinFunctionId::Math_Max:
                            ret = Value::MakeFloat(
                                (std::max)(stack[argBase].VectorValue[0], stack[argBase + 1].VectorValue[0]));
                            break;

                        case BuiltinFunctionId::Math_Clamp:
                            ret = Value::MakeFloat(std::clamp(stack[argBase].VectorValue[0],
                                                              stack[argBase + 1].VectorValue[0],
                                                              stack[argBase + 2].VectorValue[0]));
                            break;

                        case BuiltinFunctionId::Math_Lerp: {
                            const float a = stack[argBase].VectorValue[0];
                            const float b = stack[argBase + 1].VectorValue[0];
                            const float t = stack[argBase + 2].VectorValue[0];
                            ret = Value::MakeFloat(a + (b - a) * t);
                            break;
                        }

                        case BuiltinFunctionId::Math_Lerp3: {
                            const Value& a = stack[argBase];
                            const Value& b = stack[argBase + 1];
                            const float t = stack[argBase + 2].VectorValue[0];
                            ret = Value::MakeFloat3(a.VectorValue[0] + (b.VectorValue[0] - a.VectorValue[0]) * t,
                                                    a.VectorValue[1] + (b.VectorValue[1] - a.VectorValue[1]) * t,
                                                    a.VectorValue[2] + (b.VectorValue[2] - a.VectorValue[2]) * t);
                            break;
                        }

                        case BuiltinFunctionId::Math_SmoothStep: {
                            const float e0 = stack[argBase].VectorValue[0];
                            const float e1 = stack[argBase + 1].VectorValue[0];
                            const float x = stack[argBase + 2].VectorValue[0];
                            const float span = e1 - e0;
                            float t = 0.0f;
                            if (std::fabs(span) > 1.0e-8f)
                            {
                                t = std::clamp((x - e0) / span, 0.0f, 1.0f);
                            }
                            ret = Value::MakeFloat(t * t * (3.0f - 2.0f * t));
                            break;
                        }

                        case BuiltinFunctionId::Math_Floor:
                            ret = Value::MakeFloat(std::floor(stack[argBase].VectorValue[0]));
                            break;

                        case BuiltinFunctionId::Math_Ceil:
                            ret = Value::MakeFloat(std::ceil(stack[argBase].VectorValue[0]));
                            break;

                        case BuiltinFunctionId::Math_Round:
                            ret = Value::MakeFloat(std::round(stack[argBase].VectorValue[0]));
                            break;

                        case BuiltinFunctionId::Math_Pow:
                            ret = Value::MakeFloat(
                                std::pow(stack[argBase].VectorValue[0], stack[argBase + 1].VectorValue[0]));
                            break;

                        case BuiltinFunctionId::Math_Fmod: {
                            const float denom = stack[argBase + 1].VectorValue[0];
                            if (std::fabs(denom) <= 1.0e-20f)
                            {
                                ret = Value::MakeFloat(0.0f);
                            }
                            else
                            {
                                ret = Value::MakeFloat(std::fmod(stack[argBase].VectorValue[0], denom));
                            }
                            break;
                        }

                        case BuiltinFunctionId::Math_Dot: {
                            const Value& a = stack[argBase];
                            const Value& b = stack[argBase + 1];
                            ret = Value::MakeFloat(a.VectorValue[0] * b.VectorValue[0] +
                                                   a.VectorValue[1] * b.VectorValue[1] +
                                                   a.VectorValue[2] * b.VectorValue[2]);
                            break;
                        }

                        case BuiltinFunctionId::Math_Cross: {
                            const Value& a = stack[argBase];
                            const Value& b = stack[argBase + 1];
                            ret = Value::MakeFloat3(
                                a.VectorValue[1] * b.VectorValue[2] - a.VectorValue[2] * b.VectorValue[1],
                                a.VectorValue[2] * b.VectorValue[0] - a.VectorValue[0] * b.VectorValue[2],
                                a.VectorValue[0] * b.VectorValue[1] - a.VectorValue[1] * b.VectorValue[0]);
                            break;
                        }

                        case BuiltinFunctionId::Math_Length: {
                            const Value& v = stack[argBase];
                            ret = Value::MakeFloat(std::sqrt(v.VectorValue[0] * v.VectorValue[0] +
                                                             v.VectorValue[1] * v.VectorValue[1] +
                                                             v.VectorValue[2] * v.VectorValue[2]));
                            break;
                        }

                        case BuiltinFunctionId::Math_Distance: {
                            const float dx = stack[argBase].VectorValue[0] - stack[argBase + 1].VectorValue[0];
                            const float dy = stack[argBase].VectorValue[1] - stack[argBase + 1].VectorValue[1];
                            const float dz = stack[argBase].VectorValue[2] - stack[argBase + 1].VectorValue[2];
                            ret = Value::MakeFloat(std::sqrt(dx * dx + dy * dy + dz * dz));
                            break;
                        }

                        case BuiltinFunctionId::Math_Normalize: {
                            const Value& v = stack[argBase];
                            const float lenSq = v.VectorValue[0] * v.VectorValue[0] +
                                                v.VectorValue[1] * v.VectorValue[1] +
                                                v.VectorValue[2] * v.VectorValue[2];
                            if (lenSq > 1.0e-12f)
                            {
                                const float inv = 1.0f / std::sqrt(lenSq);
                                ret = Value::MakeFloat3(v.VectorValue[0] * inv, v.VectorValue[1] * inv,
                                                        v.VectorValue[2] * inv);
                            }
                            else
                            {
                                ret = Value::MakeFloat3(0.0f, 0.0f, 0.0f);
                            }
                            break;
                        }

                        // Input::（追加）
                        case BuiltinFunctionId::Input_IsKeyRelease_Name: {
                            const int vk = ApiCatalog::ResolveVirtualKeyFromName(
                                GetStringFromPool(instance, stack[argBase].IntValue));
                            ret = Value::MakeBool(vk != 0 && Input::IsKeyRelease(vk));
                            break;
                        }

                        case BuiltinFunctionId::Input_IsKeyRelease_Code:
                            ret = Value::MakeBool(Input::IsKeyRelease(stack[argBase].IntValue));
                            break;

                        case BuiltinFunctionId::Input_IsMouseButtonHeld:
                        case BuiltinFunctionId::Input_IsMouseButtonDown:
                        case BuiltinFunctionId::Input_IsMouseButtonUp: {
                            const int vk = MouseButtonToVirtualKey(stack[argBase].IntValue);
                            bool state = false;
                            if (vk != 0)
                            {
                                if (fnId == BuiltinFunctionId::Input_IsMouseButtonHeld)
                                {
                                    state = Input::IsKeyHeld(vk);
                                }
                                else if (fnId == BuiltinFunctionId::Input_IsMouseButtonDown)
                                {
                                    state = Input::IsKeyPress(vk);
                                }
                                else
                                {
                                    state = Input::IsKeyRelease(vk);
                                }
                            }
                            ret = Value::MakeBool(state);
                            break;
                        }

                        // World::（追加）
                        case BuiltinFunctionId::World_DestroyEntityDelayed:
                            GameServices::DestroyEntityAfter(stack[argBase].EntityValue,
                                                             stack[argBase + 1].VectorValue[0]);
                            hasRet = false;
                            break;

                        // Time::
                        case BuiltinFunctionId::Time_GetDeltaTime:
                            ret = Value::MakeFloat(World::GetDeltaTime());
                            break;

                        case BuiltinFunctionId::Time_GetUnscaledDeltaTime:
                            ret = Value::MakeFloat(World::GetRawDeltaTime());
                            break;

                        case BuiltinFunctionId::Time_GetTime:
                            ret = Value::MakeFloat(s_PlayTimeSeconds);
                            break;

                        case BuiltinFunctionId::Time_GetRealtimeSinceStartup:
                            ret = Value::MakeFloat(GameServices::GetRealtimeSinceStartup());
                            break;

                        case BuiltinFunctionId::Time_GetFrameCount:
                            ret = Value::MakeInt(GameServices::GetFrameCount());
                            break;

                        // Math::（追加）
                        case BuiltinFunctionId::Math_Sign:
                            ret = Value::MakeFloat(stack[argBase].VectorValue[0] >= 0.0f ? 1.0f : -1.0f);
                            break;

                        case BuiltinFunctionId::Math_InverseLerp: {
                            const float a = stack[argBase].VectorValue[0];
                            const float b = stack[argBase + 1].VectorValue[0];
                            const float value = stack[argBase + 2].VectorValue[0];
                            float t = 0.0f;
                            if (std::fabs(b - a) > 1.0e-8f)
                            {
                                t = std::clamp((value - a) / (b - a), 0.0f, 1.0f);
                            }
                            ret = Value::MakeFloat(t);
                            break;
                        }

                        case BuiltinFunctionId::Math_MoveTowards: {
                            const float current = stack[argBase].VectorValue[0];
                            const float target = stack[argBase + 1].VectorValue[0];
                            const float maxDelta = stack[argBase + 2].VectorValue[0];
                            const float diff = target - current;
                            if (std::fabs(diff) <= maxDelta)
                            {
                                ret = Value::MakeFloat(target);
                            }
                            else
                            {
                                ret = Value::MakeFloat(current + (diff > 0.0f ? maxDelta : -maxDelta));
                            }
                            break;
                        }

                        case BuiltinFunctionId::Math_MoveTowards3: {
                            const XMVECTOR current = LoadVector3(stack[argBase]);
                            const XMVECTOR target = LoadVector3(stack[argBase + 1]);
                            const float maxDistance = stack[argBase + 2].VectorValue[0];
                            const XMVECTOR diff = target - current;
                            const float distance = XMVectorGetX(XMVector3Length(diff));
                            if (distance <= maxDistance || distance < 1.0e-8f)
                            {
                                ret = MakeFloat3Value(target);
                            }
                            else
                            {
                                ret = MakeFloat3Value(current + diff * (maxDistance / distance));
                            }
                            break;
                        }

                        case BuiltinFunctionId::Math_Repeat:
                            ret = Value::MakeFloat(
                                RepeatFloat(stack[argBase].VectorValue[0], stack[argBase + 1].VectorValue[0]));
                            break;

                        case BuiltinFunctionId::Math_PingPong: {
                            const float length = stack[argBase + 1].VectorValue[0];
                            const float t = RepeatFloat(stack[argBase].VectorValue[0], length * 2.0f);
                            ret = Value::MakeFloat(length - std::fabs(t - length));
                            break;
                        }

                        case BuiltinFunctionId::Math_Exp:
                            ret = Value::MakeFloat(std::exp(stack[argBase].VectorValue[0]));
                            break;

                        case BuiltinFunctionId::Math_Log: {
                            const float x = stack[argBase].VectorValue[0];
                            ret = Value::MakeFloat(x > 0.0f ? std::log(x) : 0.0f);
                            break;
                        }

                        case BuiltinFunctionId::Math_Atan:
                            ret = Value::MakeFloat(std::atan(stack[argBase].VectorValue[0]));
                            break;

                        case BuiltinFunctionId::Math_DeltaAngle:
                            ret = Value::MakeFloat(
                                DeltaAngleDegrees(stack[argBase].VectorValue[0], stack[argBase + 1].VectorValue[0]));
                            break;

                        case BuiltinFunctionId::Math_LerpAngle: {
                            const float a = stack[argBase].VectorValue[0];
                            const float b = stack[argBase + 1].VectorValue[0];
                            const float t = std::clamp(stack[argBase + 2].VectorValue[0], 0.0f, 1.0f);
                            ret = Value::MakeFloat(a + DeltaAngleDegrees(a, b) * t);
                            break;
                        }

                        case BuiltinFunctionId::Math_Reflect: {
                            const XMVECTOR direction = LoadVector3(stack[argBase]);
                            const XMVECTOR normal = LoadVector3(stack[argBase + 1]);
                            ret = MakeFloat3Value(XMVector3Reflect(direction, normal));
                            break;
                        }

                        case BuiltinFunctionId::Math_Angle: {
                            const XMVECTOR from = LoadVector3(stack[argBase]);
                            const XMVECTOR to = LoadVector3(stack[argBase + 1]);
                            const float lengthProduct = std::sqrt(XMVectorGetX(XMVector3LengthSq(from)) *
                                                                  XMVectorGetX(XMVector3LengthSq(to)));
                            float degrees = 0.0f;
                            if (lengthProduct > 1.0e-15f)
                            {
                                const float cosine =
                                    std::clamp(XMVectorGetX(XMVector3Dot(from, to)) / lengthProduct, -1.0f, 1.0f);
                                degrees = std::acos(cosine) * kRadToDegFactor;
                            }
                            ret = Value::MakeFloat(degrees);
                            break;
                        }

                        case BuiltinFunctionId::Math_ClampMagnitude: {
                            const XMVECTOR v = LoadVector3(stack[argBase]);
                            const float maxLength = (std::max)(stack[argBase + 1].VectorValue[0], 0.0f);
                            const float length = XMVectorGetX(XMVector3Length(v));
                            ret = MakeFloat3Value(length > maxLength ? v * (maxLength / length) : v);
                            break;
                        }

                        case BuiltinFunctionId::Math_ProjectOnPlane: {
                            const XMVECTOR v = LoadVector3(stack[argBase]);
                            const XMVECTOR normal = LoadVector3(stack[argBase + 1]);
                            const float normalLenSq = XMVectorGetX(XMVector3LengthSq(normal));
                            if (normalLenSq < 1.0e-12f)
                            {
                                ret = MakeFloat3Value(v);
                            }
                            else
                            {
                                const float along = XMVectorGetX(XMVector3Dot(v, normal)) / normalLenSq;
                                ret = MakeFloat3Value(v - normal * along);
                            }
                            break;
                        }

                        // Random::
                        case BuiltinFunctionId::Random_Value:
                            ret = Value::MakeFloat(GameServices::RandomValue());
                            break;

                        case BuiltinFunctionId::Random_Range:
                            ret = Value::MakeFloat(GameServices::RandomRange(stack[argBase].VectorValue[0],
                                                                             stack[argBase + 1].VectorValue[0]));
                            break;

                        case BuiltinFunctionId::Random_RangeInt:
                            ret = Value::MakeInt(
                                GameServices::RandomRangeInt(stack[argBase].IntValue, stack[argBase + 1].IntValue));
                            break;

                        case BuiltinFunctionId::Random_InsideUnitSphere:
                            ret = MakeFloat3Value(GameServices::RandomInsideUnitSphere());
                            break;

                        case BuiltinFunctionId::Random_OnUnitSphere:
                            ret = MakeFloat3Value(GameServices::RandomOnUnitSphere());
                            break;

                        case BuiltinFunctionId::Random_InsideUnitCircle: {
                            const XMFLOAT2 point = GameServices::RandomInsideUnitCircle();
                            ret = Value::MakeFloat2(point.x, point.y);
                            break;
                        }

                        case BuiltinFunctionId::Random_SetSeed:
                            GameServices::SetRandomSeed(stack[argBase].IntValue);
                            hasRet = false;
                            break;

                        // Physics::
                        case BuiltinFunctionId::Physics_Raycast:
                        case BuiltinFunctionId::Physics_RaycastMasked: {
                            uint32_t layerMask = GameServices::kAllCollisionLayers;
                            if (fnId == BuiltinFunctionId::Physics_RaycastMasked)
                            {
                                layerMask = static_cast<uint32_t>(stack[argBase + 3].IntValue);
                            }
                            GameServices::RaycastHit hit;
                            GameServices::Raycast(ToFloat3(stack[argBase]), ToFloat3(stack[argBase + 1]),
                                                  stack[argBase + 2].VectorValue[0], layerMask, selfEntity, hit);
                            ret = Value::MakeEntity(hit.HitEntity);
                            break;
                        }

                        case BuiltinFunctionId::Physics_GetHitPoint:
                            ret = MakeFloat3Value(GameServices::GetLastRaycastHit().Point);
                            break;

                        case BuiltinFunctionId::Physics_GetHitNormal:
                            ret = MakeFloat3Value(GameServices::GetLastRaycastHit().Normal);
                            break;

                        case BuiltinFunctionId::Physics_GetHitDistance:
                            ret = Value::MakeFloat(GameServices::GetLastRaycastHit().Distance);
                            break;

                        case BuiltinFunctionId::Physics_GetHitEntity:
                            ret = Value::MakeEntity(GameServices::GetLastRaycastHit().HitEntity);
                            break;

                        case BuiltinFunctionId::Physics_OverlapSphere:
                            ret = Value::MakeEntity(GameServices::OverlapSphereNearest(
                                ToFloat3(stack[argBase]), stack[argBase + 1].VectorValue[0],
                                GameServices::kAllCollisionLayers, selfEntity));
                            break;

                        case BuiltinFunctionId::Physics_LayerMask: {
                            const int32_t layer = stack[argBase].IntValue;
                            const bool inRange = layer >= 0 && layer < 16;
                            ret = Value::MakeInt(inRange ? (1 << layer) : 0);
                            break;
                        }

                        case BuiltinFunctionId::Physics_GetGravity:
                            ret = MakeFloat3Value(GameServices::GetGravity());
                            break;

                        case BuiltinFunctionId::Physics_SetGravity:
                            GameServices::SetGravity(ToFloat3(stack[argBase]));
                            hasRet = false;
                            break;

                        case BuiltinFunctionId::Matter_Sample: {
                            const EntityID target = stack[argBase].EntityValue;
                            const Science::MatterSample* sample = nullptr;
                            if (IsLiveEntity(target) && ComponentManager::HasComponent<Science::NaturalScienceComponent>(target))
                            {
                                const auto& component =
                                    ComponentManager::GetComponentUnchecked<Science::NaturalScienceComponent>(target);
                                if (component.Enabled && !component.LaboratoryDisplay)
                                    sample = Science::MatterSimulation::Sample(target);
                            }
                            ret = PackMatterSample(sample);
                            break;
                        }

                        // Audio::
                        case BuiltinFunctionId::Audio_PlayOneShot:
                        case BuiltinFunctionId::Audio_PlayOneShotVolume: {
                            const std::string& path = GetStringFromPool(instance, stack[argBase].IntValue);
                            float volume = 1.0f;
                            if (fnId == BuiltinFunctionId::Audio_PlayOneShotVolume)
                            {
                                volume = stack[argBase + 1].VectorValue[0];
                            }
                            const bool played = GameServices::PlayOneShot(path, volume);
                            if (!played)
                            {
                                AppendConsoleLog(ConsoleLogLevel::Warning, selfEntity,
                                                 "効果音を再生できません（WAV ファイルを確認してください）: " + path);
                            }
                            ret = Value::MakeBool(played);
                            break;
                        }

                        case BuiltinFunctionId::Audio_PlayMusic: {
                            const std::string& path = GetStringFromPool(instance, stack[argBase].IntValue);
                            const bool played = GameServices::PlayMusic(path, stack[argBase + 1].BoolValue);
                            if (!played)
                            {
                                AppendConsoleLog(ConsoleLogLevel::Warning, selfEntity,
                                                 "BGM を再生できません（WAV ファイルを確認してください）: " + path);
                            }
                            ret = Value::MakeBool(played);
                            break;
                        }

                        case BuiltinFunctionId::Audio_StopMusic:
                            GameServices::StopMusic();
                            hasRet = false;
                            break;

                        case BuiltinFunctionId::Audio_SetMusicVolume:
                            GameServices::SetMusicVolume(stack[argBase].VectorValue[0]);
                            hasRet = false;
                            break;

                        case BuiltinFunctionId::Audio_StopAll:
                            GameServices::StopAllAudio();
                            hasRet = false;
                            break;

                        // Debug::
                        case BuiltinFunctionId::Debug_Log:
                            AppendConsoleLog(ConsoleLogLevel::Info, selfEntity,
                                             GetStringFromPool(instance, stack[argBase].IntValue));
                            hasRet = false;
                            break;

                        case BuiltinFunctionId::Debug_Warning:
                            AppendConsoleLog(ConsoleLogLevel::Warning, selfEntity,
                                             GetStringFromPool(instance, stack[argBase].IntValue));
                            hasRet = false;
                            break;

                        case BuiltinFunctionId::Debug_Error:
                            AppendConsoleLog(ConsoleLogLevel::Error, selfEntity,
                                             GetStringFromPool(instance, stack[argBase].IntValue));
                            hasRet = false;
                            break;

                        default:
                            hasRet = false;
                            break;
                    }

                    stackTop = argBase;
                    if (hasRet)
                    {
                        // A zero-argument builtin has no argument slot to reuse.
                        ensureStackCapacity(stackTop + 1);
                        stack[stackTop++] = ret;
                    }
                    break;
                }

                case OpCode::CallBuiltinMethod: {
                    const BuiltinMethodId methodId = static_cast<BuiltinMethodId>(inst.OperandA);
                    const uint32_t argBase = stackTop - inst.OperandB;
                    const uint32_t receiverSlot = argBase - 1;
                    const Value receiver = stack[receiverSlot];
                    Value ret = Value::MakeVoid();
                    bool hasRet = false;

                    if (Values::IsValueMethod(methodId))
                    {
                        std::string error;
                        if (!Values::CallMethod(instance, methodId, receiver, stack + argBase, ret, hasRet, error))
                        {
                            return raiseRuntimeError(inst.SourceLine, error);
                        }
                        stackTop = receiverSlot;
                        if (hasRet)
                        {
                            stack[stackTop++] = ret;
                        }
                        break;
                    }

                    switch (methodId)
                    {
                        case BuiltinMethodId::Vector_Length:
                        case BuiltinMethodId::Vector_LengthSquared:
                        case BuiltinMethodId::Vector_Normalized: {
                            const int dim = GetVectorDimension(receiver.Type);
                            float lenSq = 0.0f;
                            for (int k = 0; k < dim; ++k)
                            {
                                lenSq += receiver.VectorValue[k] * receiver.VectorValue[k];
                            }
                            if (methodId == BuiltinMethodId::Vector_LengthSquared)
                            {
                                ret = Value::MakeFloat(lenSq);
                            }
                            else if (methodId == BuiltinMethodId::Vector_Length)
                            {
                                ret = Value::MakeFloat(std::sqrt(lenSq));
                            }
                            else
                            {
                                ret = receiver;
                                if (lenSq > 1.0e-12f)
                                {
                                    const float inv = 1.0f / std::sqrt(lenSq);
                                    for (int k = 0; k < dim; ++k)
                                    {
                                        ret.VectorValue[k] *= inv;
                                    }
                                }
                            }
                            hasRet = true;
                            break;
                        }

                        case BuiltinMethodId::Entity_IsValid:
                            ret = Value::MakeBool(receiver.EntityValue != g_kINVALID_ENTITY &&
                                                  Registry::IsAlive(receiver.EntityValue));
                            hasRet = true;
                            break;

                        case BuiltinMethodId::Entity_GetID:
                            ret = Value::MakeInt(static_cast<int32_t>(receiver.EntityValue));
                            hasRet = true;
                            break;

                        case BuiltinMethodId::Entity_GetName: {
                            const std::string name = World::GetEntityName(receiver.EntityValue);
                            const int32_t idx = AllocateTransientString(instance, name);
                            ret = Value::MakeStringIndex(idx);
                            hasRet = true;
                            break;
                        }

                        case BuiltinMethodId::Entity_SetName: {
                            if (receiver.EntityValue != g_kINVALID_ENTITY && Registry::IsAlive(receiver.EntityValue))
                            {
                                const std::string newName = GetStringFromPool(instance, stack[argBase].IntValue);
                                Entity(receiver.EntityValue).SetName(newName);
                            }
                            break;
                        }

                        case BuiltinMethodId::Entity_GetParent:
                            ret = Value::MakeEntity(SceneHierarchy::Parent(receiver.EntityValue));
                            hasRet = true;
                            break;

                        case BuiltinMethodId::Entity_SetParent: {
                            const EntityID requestedParent = stack[argBase].EntityValue;
                            const EntityID parent =
                                IsLiveEntity(requestedParent) ? requestedParent : g_kINVALID_ENTITY;
                            const bool changed = SceneHierarchy::SetParent(receiver.EntityValue, parent);
                            if (changed)
                            {
                                GpuSceneChanges::Notify(receiver.EntityValue);
                            }
                            ret = Value::MakeBool(changed);
                            hasRet = true;
                            break;
                        }

                        case BuiltinMethodId::Entity_GetChildCount:
                            ret = Value::MakeInt(GameServices::GetChildCount(receiver.EntityValue));
                            hasRet = true;
                            break;

                        case BuiltinMethodId::Entity_GetChild:
                            ret = Value::MakeEntity(GameServices::GetChild(receiver.EntityValue, stack[argBase].IntValue));
                            hasRet = true;
                            break;

                        case BuiltinMethodId::Entity_FindChild:
                            ret = Value::MakeEntity(GameServices::FindChildByName(
                                receiver.EntityValue, GetStringFromPool(instance, stack[argBase].IntValue)));
                            hasRet = true;
                            break;

                        case BuiltinMethodId::Entity_Destroy:
                            if (IsLiveEntity(receiver.EntityValue))
                            {
                                World::DestroyEntity(Entity(receiver.EntityValue));
                            }
                            break;

                        case BuiltinMethodId::Entity_DestroyDelayed:
                            GameServices::DestroyEntityAfter(receiver.EntityValue, stack[argBase].VectorValue[0]);
                            break;

                        case BuiltinMethodId::Transform_TransformPoint:
                        case BuiltinMethodId::Transform_TransformDirection:
                        case BuiltinMethodId::Transform_InverseTransformPoint:
                        case BuiltinMethodId::Transform_InverseTransformDirection: {
                            if (!EntityHasUnaComponent(receiver.EntityValue, ValueType::Transform))
                            {
                                return raiseRuntimeError(
                                    inst.SourceLine,
                                    "Transform コンポーネントが存在しないオブジェクトに対してメソッドを呼び出しました");
                            }
                            const auto& tr =
                                ComponentManager::GetComponentUnchecked<TransformComponent>(receiver.EntityValue);
                            const XMVECTOR input = LoadVector3(stack[argBase]);
                            // 描画・物理と同じ行列（TransformMath）を使い、見た目と計算結果を一致させる
                            const XMMATRIX world = TransformMath::World(tr);
                            const XMMATRIX rotation = TransformMath::RotationXYZ(tr.Rotation);
                            XMVECTOR result = input;
                            if (methodId == BuiltinMethodId::Transform_TransformPoint)
                            {
                                result = XMVector3TransformCoord(input, world);
                            }
                            else if (methodId == BuiltinMethodId::Transform_TransformDirection)
                            {
                                result = XMVector3TransformNormal(input, rotation);
                            }
                            else if (methodId == BuiltinMethodId::Transform_InverseTransformPoint)
                            {
                                XMVECTOR determinant{};
                                const XMMATRIX inverseWorld = XMMatrixInverse(&determinant, world);
                                result = XMVector3TransformCoord(input, inverseWorld);
                            }
                            else
                            {
                                // 回転行列の逆行列は転置
                                result = XMVector3TransformNormal(input, XMMatrixTranspose(rotation));
                            }
                            ret = MakeFloat3Value(result);
                            hasRet = true;
                            break;
                        }

                        case BuiltinMethodId::Transform_Translate:
                        case BuiltinMethodId::Transform_Rotate:
                        case BuiltinMethodId::Transform_RotateDegrees:
                        case BuiltinMethodId::Transform_LookAt:
                        case BuiltinMethodId::Transform_Forward:
                        case BuiltinMethodId::Transform_Right:
                        case BuiltinMethodId::Transform_Up: {
                            if (!EntityHasUnaComponent(receiver.EntityValue, ValueType::Transform))
                            {
                                return raiseRuntimeError(
                                    inst.SourceLine,
                                    "Transform コンポーネントが存在しないオブジェクトに対してメソッドを呼び出しました");
                            }
                            auto& tr =
                                ComponentManager::GetComponentUnchecked<TransformComponent>(receiver.EntityValue);
                            if (methodId == BuiltinMethodId::Transform_Translate)
                            {
                                tr.Position.x += stack[argBase].VectorValue[0];
                                tr.Position.y += stack[argBase].VectorValue[1];
                                tr.Position.z += stack[argBase].VectorValue[2];
                                SyncTransformMutation(receiver.EntityValue, tr);
                            }
                            else if (methodId == BuiltinMethodId::Transform_Rotate)
                            {
                                tr.Rotation.x += stack[argBase].VectorValue[0];
                                tr.Rotation.y += stack[argBase].VectorValue[1];
                                tr.Rotation.z += stack[argBase].VectorValue[2];
                                SyncTransformMutation(receiver.EntityValue, tr);
                            }
                            else if (methodId == BuiltinMethodId::Transform_RotateDegrees)
                            {
                                tr.Rotation.x += stack[argBase].VectorValue[0] * kDegToRadFactor;
                                tr.Rotation.y += stack[argBase].VectorValue[1] * kDegToRadFactor;
                                tr.Rotation.z += stack[argBase].VectorValue[2] * kDegToRadFactor;
                                SyncTransformMutation(receiver.EntityValue, tr);
                            }
                            else if (methodId == BuiltinMethodId::Transform_LookAt)
                            {
                                const float dx = stack[argBase].VectorValue[0] - tr.Position.x;
                                const float dy = stack[argBase].VectorValue[1] - tr.Position.y;
                                const float dz = stack[argBase].VectorValue[2] - tr.Position.z;
                                const float horiz = std::sqrt(dx * dx + dz * dz);
                                if (horiz > 1.0e-6f || std::fabs(dy) > 1.0e-6f)
                                {
                                    tr.Rotation.y = std::atan2(dx, dz);
                                    tr.Rotation.x = -std::atan2(dy, horiz);
                                    tr.Rotation.z = 0.0f;
                                    SyncTransformMutation(receiver.EntityValue, tr);
                                }
                            }
                            else
                            {
                                const XMMATRIX rotMatrix =
                                    XMMatrixRotationRollPitchYaw(tr.Rotation.x, tr.Rotation.y, tr.Rotation.z);
                                XMVECTOR axis = XMVectorSet(0.0f, 0.0f, 1.0f, 0.0f);
                                if (methodId == BuiltinMethodId::Transform_Right)
                                {
                                    axis = XMVectorSet(1.0f, 0.0f, 0.0f, 0.0f);
                                }
                                else if (methodId == BuiltinMethodId::Transform_Up)
                                {
                                    axis = XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f);
                                }
                                XMFLOAT3 dir{};
                                XMStoreFloat3(&dir, XMVector3Normalize(XMVector3TransformNormal(axis, rotMatrix)));
                                ret = Value::MakeFloat3(dir.x, dir.y, dir.z);
                                hasRet = true;
                            }
                            break;
                        }

                        case BuiltinMethodId::Physics_SetVelocity:
                        case BuiltinMethodId::Physics_SetAngularVelocity:
                        case BuiltinMethodId::Physics_AddImpulse:
                        case BuiltinMethodId::Physics_AddForce: {
                            if (!EntityHasUnaComponent(receiver.EntityValue, ValueType::Physics))
                            {
                                return raiseRuntimeError(
                                    inst.SourceLine,
                                    "Physics コンポーネントが存在しないオブジェクトに対して物理メソッドを呼び出しました");
                            }
                            auto& ph = ComponentManager::GetComponentUnchecked<PhysicsComponent>(receiver.EntityValue);
                            XMFLOAT3 linear, angular;
                            auto* physicsSystem = ReadVelocity(receiver.EntityValue, ph, linear, angular);
                            const Value& vecArg = stack[argBase];
                            const float invMass = 1.0f / (std::max)(ph.Mass, 0.0001f);

                            if (methodId == BuiltinMethodId::Physics_SetVelocity)
                            {
                                linear = {vecArg.VectorValue[0], vecArg.VectorValue[1], vecArg.VectorValue[2]};
                            }
                            else if (methodId == BuiltinMethodId::Physics_SetAngularVelocity)
                            {
                                angular = {vecArg.VectorValue[0], vecArg.VectorValue[1], vecArg.VectorValue[2]};
                            }
                            else if (methodId == BuiltinMethodId::Physics_AddImpulse)
                            {
                                linear.x += vecArg.VectorValue[0] * invMass;
                                linear.y += vecArg.VectorValue[1] * invMass;
                                linear.z += vecArg.VectorValue[2] * invMass;
                            }
                            else if (methodId == BuiltinMethodId::Physics_AddForce)
                            {
                                const float scale = invMass * s_CurrentDeltaTime;
                                linear.x += vecArg.VectorValue[0] * scale;
                                linear.y += vecArg.VectorValue[1] * scale;
                                linear.z += vecArg.VectorValue[2] * scale;
                            }

                            if (physicsSystem)
                            {
                                physicsSystem->ApplyRuntimeVelocity(receiver.EntityValue, linear, angular);
                            }
                            else
                            {
                                ph.Velocity = linear;
                                ph.AngularVelocity = angular;
                            }
                            break;
                        }

                        case BuiltinMethodId::Animation_Play: {
                            if (!EntityHasUnaComponent(receiver.EntityValue, ValueType::AnimationModel))
                            {
                                return raiseRuntimeError(inst.SourceLine,
                                                         "AnimationModel コンポーネントが存在しないオブジェクトです");
                            }
                            auto& anim =
                                ComponentManager::GetComponentUnchecked<AnimationModelComponent>(receiver.EntityValue);
                            anim.CurrentAnimation = GetStringFromPool(instance, stack[argBase].IntValue);
                            anim.CurrentTime = 0.0f;
                            anim.IsPlaying = true;
                            break;
                        }

                        case BuiltinMethodId::Animation_Stop: {
                            if (!EntityHasUnaComponent(receiver.EntityValue, ValueType::AnimationModel))
                            {
                                return raiseRuntimeError(inst.SourceLine,
                                                         "AnimationModel コンポーネントが存在しないオブジェクトです");
                            }
                            ComponentManager::GetComponentUnchecked<AnimationModelComponent>(receiver.EntityValue)
                                .IsPlaying = false;
                            break;
                        }

                        default:
                            break;
                    }

                    stackTop = receiverSlot;
                    if (hasRet)
                    {
                        stack[stackTop++] = ret;
                    }
                    break;
                }
            }
        }

        return true;
    }
}
