#include "pch.h"
#include "movementsystem.h"
#include "componentmanager.h"
#include "world.h"
#include "camera.h"

void MovementSystem::Update()
{
    auto moveView = World::GetView<InputComponent, MoveComponent, TransformComponent>();
    if (moveView.empty())
    {
        return;
    }

    float dt = World::GetDeltaTime();
    const float frameScale = dt * 60.0f;

    EntityID cameraEntity = Camera::GetCameraEntity();
    bool hasCameraBasis = false;
    XMFLOAT3 cameraForward = {0.0f, 0.0f, 1.0f};
    XMFLOAT3 cameraRight = {1.0f, 0.0f, 0.0f};

    if (cameraEntity != g_kINVALID_ENTITY && Registry::HasComponent(cameraEntity, ComponentType::TRANSFORM) &&
        Registry::HasComponent(cameraEntity, ComponentType::CAMERA))
    {
        auto& cameraTransform = ComponentManager::GetComponentUnchecked<TransformComponent>(cameraEntity);
        auto& cameraComp = ComponentManager::GetComponentUnchecked<CameraComponent>(cameraEntity);

        cameraForward = {cameraComp.Target.x - cameraTransform.Position.x,
                         cameraComp.Target.y - cameraTransform.Position.y,
                         cameraComp.Target.z - cameraTransform.Position.z};

        float forwardLenSq =
            cameraForward.x * cameraForward.x + cameraForward.y * cameraForward.y + cameraForward.z * cameraForward.z;
        if (forwardLenSq > 0.0001f)
        {
            float invLen = 1.0f / sqrtf(forwardLenSq);
            cameraForward.x *= invLen;
            cameraForward.y *= invLen;
            cameraForward.z *= invLen;
            XMVECTOR right = XMVector3Cross(XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f), XMLoadFloat3(&cameraForward));
            if (XMVectorGetX(XMVector3LengthSq(right)) > 0.0001f)
            {
                XMStoreFloat3(&cameraRight, XMVector3Normalize(right));
            }
            hasCameraBasis = true;
        }
    }

    for (EntityID i : moveView)
    {
        const auto& input = ComponentManager::GetComponentUnchecked<InputComponent>(i);
        if (!input.IsActive)
        {
            continue;
        }

        // Preserve the original priority when opposite keys are held: right, down, backward.
        const int x = input.MoveRight ? 1 : -static_cast<int>(input.MoveLeft);
        const int y = input.MoveDown ? -1 : static_cast<int>(input.MoveUp);
        const int z = input.MoveBackward ? -1 : static_cast<int>(input.MoveForward);
        if (x == 0 && y == 0 && z == 0)
        {
            // Leave existing dirty flags alone; an idle mover needs no extra hierarchy update.
            continue;
        }

        const auto& move = ComponentManager::GetComponentUnchecked<MoveComponent>(i);
        if (!move.CanMove || move.Speed == 0.0f)
        {
            continue;
        }

        // Velocity input is independent of frame time, unlike positional movement.
        const bool usePhysics = Registry::HasComponent(i, ComponentType::PHYSICS);
        if (!usePhysics && frameScale == 0.0f)
        {
            continue;
        }

        auto& transform = ComponentManager::GetComponentUnchecked<TransformComponent>(i);
        const XMFLOAT3 moveInput = {static_cast<float>(x), static_cast<float>(y), static_cast<float>(z)};
        XMFLOAT3 moveDir = moveInput;
        if (move.UseCameraRelativeMovement && hasCameraBasis)
        {
            moveDir.x = cameraRight.x * moveInput.x + cameraForward.x * moveInput.z;
            moveDir.y = cameraRight.y * moveInput.x + cameraForward.y * moveInput.z + moveInput.y;
            moveDir.z = cameraRight.z * moveInput.x + cameraForward.z * moveInput.z;
        }

        const float speed = move.Speed;

        if (usePhysics)
        {
            auto& physics = ComponentManager::GetComponentUnchecked<PhysicsComponent>(i);
            physics.Velocity.x += moveDir.x * speed;
            physics.Velocity.y += moveDir.y * speed;
            physics.Velocity.z += moveDir.z * speed;
        }
        else
        {
            const float deltaX = moveDir.x * speed * frameScale;
            const float deltaY = moveDir.y * speed * frameScale;
            const float deltaZ = moveDir.z * speed * frameScale;
            transform.Position.x += deltaX;
            transform.Position.y += deltaY;
            transform.Position.z += deltaZ;

            if (Registry::HasComponent(i, ComponentType::CAMERA))
            {
                auto& camera = ComponentManager::GetComponentUnchecked<CameraComponent>(i);
                if (camera.LockOnTarget == g_kINVALID_ENTITY)
                {
                    camera.Target.x += deltaX;
                    camera.Target.y += deltaY;
                    camera.Target.z += deltaZ;
                }
            }
        }

        transform.IsDirty = true;
    }
}
