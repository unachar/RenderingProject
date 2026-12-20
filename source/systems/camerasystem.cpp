#include "pch.h"
#include "rendering/scenedepth.h"
#include "temporalupscaler.h"
#include "camerasystem.h"
#include "componentmanager.h"
#include "systemmanager.h"
#include "graphicsdevice.h"
#include "world.h"
#include "input.h"
#include "viewportinputgate.h"
#include "camera.h"
#include "projectmanager.h"
#include "proceduralscene.h"
#include "dlssupscaler.h"
#include "rendering/field/planetcamera.h"

static float Halton(int index, int base)
{
    float result = 0.0f;
    float invBase = 1.0f / (float)base;
    float f = invBase;
    while (index > 0)
    {
        result += (float)(index % base) * f;
        index /= base;
        f *= invBase;
    }
    return result;
}

void CameraSystem::Update()
{
    auto cameraEntities = World::GetView<CameraComponent, TransformComponent>();
    float aspectRatio = GraphicsDevice::GetSceneAspectRatio();
    const EntityID activeCamera = Camera::GetCameraEntity();
    if (ComponentManager::HasComponent<CameraComponent>(activeCamera))
    {
        auto& camera = ComponentManager::GetComponentUnchecked<CameraComponent>(activeCamera);
        if (camera.Animation.CutThisFrame ||
            camera.IsOrthographic != SceneDepth::IsOrthographic(camera.ProjectionMatrix))
        {
            Camera::NotifyCut();
            camera.Animation.CutThisFrame = false;
        }
    }
    DlssUpscaler::PrepareFrame(activeCamera);
    static EntityID previousActiveCamera = g_kINVALID_ENTITY;

    for (EntityID i : cameraEntities)
    {
        auto& cam = ComponentManager::GetComponentUnchecked<CameraComponent>(i);
        auto& transform = ComponentManager::GetComponentUnchecked<TransformComponent>(i);
        const bool isActive = i == activeCamera;

        if (isActive)
        {
            if (previousActiveCamera == activeCamera)
            {
                RendererState::m_PrevViewMatrix = cam.ViewMatrix;
                RendererState::m_PrevProjMatrix = cam.ProjectionMatrix;
            }
            else
            {
                RendererState::m_PrevViewMatrix = {};
                RendererState::m_PrevProjMatrix = {};
            }
        }

        const bool usePlanetCamera =
            isActive && i == Camera::GetEditorCameraEntity() && !cam.IsOrthographic &&
            !cam.Animation.IsActive && cam.AllowUserControl && ProjectManager::UsesEditorCamera() &&
            !cam.IsGameCamera && ProceduralScene::WantsGpuGlobe() &&
            UnifiedField::PlanetGlobe::IsPlanetCameraModeEnabled() && !ProjectManager::IsPlaying();

        static bool previousUsedPlanetCamera = false;
        if (isActive && i == Camera::GetEditorCameraEntity() && previousUsedPlanetCamera && !usePlanetCamera)
        {
            auto& pcam = UnifiedField::PlanetCamera::Get();
            if (pcam.Initialized)
            {
                pcam.SyncToStandardCamera(transform.Position, transform.Rotation, cam.Target, cam.Up);
                transform.IsDirty = true;
                pcam.Initialized = false;
                pcam.CutThisFrame = true;
                Camera::NotifyCut();
            }
        }
        if (isActive && i == Camera::GetEditorCameraEntity())
        {
            previousUsedPlanetCamera = usePlanetCamera;
        }

        if (usePlanetCamera)
        {
            auto& pcam = UnifiedField::PlanetCamera::Get();
            if (!pcam.Initialized)
            {
                pcam.SyncFromFloatCamera(transform.Position, cam.Target);
            }

            if (ViewportInputGate::CameraLookActive())
            {
                const POINT mouseDelta = Input::GetMouseDelta();
                constexpr double lookSensitivity = 0.004;
                if (mouseDelta.x != 0 || mouseDelta.y != 0)
                {
                    pcam.Turn(double(mouseDelta.x) * lookSensitivity);
                    pcam.Tilt(-double(mouseDelta.y) * lookSensitivity);
                    cam.LockOnTarget = g_kINVALID_ENTITY;
                }

                double moveRight = 0.0;
                double moveUp = 0.0;
                double moveForward = 0.0;
                if (Input::IsKeyHeld('A'))
                {
                    moveRight -= 1.0;
                }
                if (Input::IsKeyHeld('D'))
                {
                    moveRight += 1.0;
                }
                if (Input::IsKeyHeld('Q'))
                {
                    moveUp -= 1.0;
                }
                if (Input::IsKeyHeld('E'))
                {
                    moveUp += 1.0;
                }
                if (Input::IsKeyHeld('S'))
                {
                    moveForward -= 1.0;
                }
                if (Input::IsKeyHeld('W'))
                {
                    moveForward += 1.0;
                }

                UnifiedField::PlanetCamera::Vec3d basisRight{};
                UnifiedField::PlanetCamera::Vec3d basisCamUp{};
                UnifiedField::PlanetCamera::Vec3d basisAhead{};
                pcam.GetBasis(basisRight, basisCamUp, basisAhead);

                UnifiedField::PlanetCamera::Vec3d wish{
                    basisRight.x * moveRight + pcam.Up.x * moveUp + basisAhead.x * moveForward,
                    basisRight.y * moveRight + pcam.Up.y * moveUp + basisAhead.y * moveForward,
                    basisRight.z * moveRight + pcam.Up.z * moveUp + basisAhead.z * moveForward};
                const double wishLen = UnifiedField::PlanetCamera::Length(wish);
                if (wishLen > 1e-6)
                {
                    const double dt = (std::min)(double(World::GetDeltaTime()), 0.1);
                    double speedMetresPerSec = pcam.ComputeFlightSpeedMetresPerSec(ViewportInputGate::g_EditorCameraSpeedScale);
                    if (Input::IsKeyHeld(VK_SHIFT))
                    {
                        speedMetresPerSec *= 5.0;
                    }
                    const double stepMetres = speedMetresPerSec * dt;
                    pcam.MoveByDeltaMetres(UnifiedField::PlanetCamera::Scale(wish, stepMetres / wishLen), true);
                }
            }

            pcam.Settle();
            pcam.CommitFrameEye();

            UnifiedField::PlanetCamera::Vec3d basisRight{};
            UnifiedField::PlanetCamera::Vec3d basisCamUp{};
            UnifiedField::PlanetCamera::Vec3d basisAhead{};
            pcam.GetBasis(basisRight, basisCamUp, basisAhead);

            transform.Position = {static_cast<float>(pcam.Eye.x), static_cast<float>(pcam.Eye.y),
                                  static_cast<float>(pcam.Eye.z)};
            cam.Target = {transform.Position.x + static_cast<float>(basisAhead.x),
                          transform.Position.y + static_cast<float>(basisAhead.y),
                          transform.Position.z + static_cast<float>(basisAhead.z)};
            cam.Up = {static_cast<float>(basisCamUp.x), static_cast<float>(basisCamUp.y),
                      static_cast<float>(basisCamUp.z)};
            cam.LockOnTarget = g_kINVALID_ENTITY;
            transform.IsDirty = true;
        }
        else if (isActive && cam.AllowUserControl && !cam.Animation.IsActive && ViewportInputGate::CameraLookActive())
        {
            const POINT mouseDelta = Input::GetMouseDelta();
            const float sensitivity = 0.004f;
            transform.Rotation.y += static_cast<float>(mouseDelta.x) * sensitivity;
            transform.Rotation.x += static_cast<float>(mouseDelta.y) * sensitivity;
            transform.Rotation.x = max(-XM_PIDIV2 + 0.01f, min(XM_PIDIV2 - 0.01f, transform.Rotation.x));
            cam.LockOnTarget = g_kINVALID_ENTITY;

            XMVECTOR forward = XMVector3TransformNormal(
                XMVectorSet(0.0f, 0.0f, 1.0f, 0.0f),
                XMMatrixRotationRollPitchYaw(transform.Rotation.x, transform.Rotation.y, 0.0f));
            XMVECTOR target = XMVectorAdd(XMLoadFloat3(&transform.Position), forward);
            XMStoreFloat3(&cam.Target, target);
        }

        if (!usePlanetCamera && isActive && ProjectManager::UsesEditorCamera() && !cam.IsGameCamera &&
            cam.AllowUserControl && ViewportInputGate::CameraLookActive())
        {
            XMFLOAT3 input = {};
            if (Input::IsKeyHeld('A'))
            {
                input.x -= 1.0f;
            }
            if (Input::IsKeyHeld('D'))
            {
                input.x += 1.0f;
            }
            if (Input::IsKeyHeld('Q'))
            {
                input.y -= 1.0f;
            }
            if (Input::IsKeyHeld('E'))
            {
                input.y += 1.0f;
            }
            if (Input::IsKeyHeld('S'))
            {
                input.z -= 1.0f;
            }
            if (Input::IsKeyHeld('W'))
            {
                input.z += 1.0f;
            }

            const XMMATRIX rotation = XMMatrixRotationRollPitchYaw(transform.Rotation.x, transform.Rotation.y, 0.0f);
            XMVECTOR direction = XMVectorAdd(
                XMVectorScale(XMVector3TransformNormal(XMVectorSet(1, 0, 0, 0), rotation), input.x),
                XMVectorAdd(XMVectorScale(XMVectorSet(0, 1, 0, 0), input.y),
                            XMVectorScale(XMVector3TransformNormal(XMVectorSet(0, 0, 1, 0), rotation), input.z)));
            if (XMVectorGetX(XMVector3LengthSq(direction)) > 0.0001f)
            {
                direction = XMVector3Normalize(direction);
                float speed = 0.1f;
                if (ComponentManager::HasComponent<MoveComponent>(i))
                {
                    speed = ComponentManager::GetComponentUnchecked<MoveComponent>(i).Speed;
                }
                if (Input::IsKeyHeld(VK_SHIFT))
                {
                    speed *= 4.0f;
                }
                if (ViewportInputGate::g_EditorDrivesInput)
                {
                    speed *= ViewportInputGate::g_EditorCameraSpeedScale; // #3 カメラ速度
                    if (i == Camera::GetEditorCameraEntity())
                        speed *= ProceduralScene::GlobeNavigationScale(transform.Position);
                }
                const XMVECTOR delta = XMVectorScale(direction, speed * World::GetDeltaTime() * 60.0f);
                XMVECTOR position = XMVectorAdd(XMLoadFloat3(&transform.Position), delta);
                XMStoreFloat3(&transform.Position, position);
                if (cam.LockOnTarget == g_kINVALID_ENTITY)
                {
                    XMVECTOR target = XMVectorAdd(XMLoadFloat3(&cam.Target), delta);
                    XMStoreFloat3(&cam.Target, target);
                }
                transform.IsDirty = true;
            }
        }

        if (!cam.Animation.IsActive && cam.LockOnTarget != g_kINVALID_ENTITY && Registry::IsAlive(cam.LockOnTarget) &&
            Registry::HasComponent(cam.LockOnTarget, ComponentType::TRANSFORM))
        {

            cam.Target.x = ComponentManager::GetComponentUnchecked<TransformComponent>(cam.LockOnTarget).Position.x +
                           cam.LockOnOffset.x;
            cam.Target.y = ComponentManager::GetComponentUnchecked<TransformComponent>(cam.LockOnTarget).Position.y +
                           cam.LockOnOffset.y;
            cam.Target.z = ComponentManager::GetComponentUnchecked<TransformComponent>(cam.LockOnTarget).Position.z +
                           cam.LockOnOffset.z;
        }

        XMVECTOR eye = XMLoadFloat3(&transform.Position);
        XMVECTOR at = XMLoadFloat3(&cam.Target);
        XMVECTOR up = XMLoadFloat3(&cam.Up);
        XMMATRIX view = XMMatrixLookAtLH(eye, at, up);
        if (usePlanetCamera)
        {
            const auto& pcam = UnifiedField::PlanetCamera::Get();
            UnifiedField::PlanetCamera::Vec3d basisRight{};
            UnifiedField::PlanetCamera::Vec3d basisCamUp{};
            UnifiedField::PlanetCamera::Vec3d basisAhead{};
            pcam.GetBasis(basisRight, basisCamUp, basisAhead);
            const XMVECTOR lookDir = XMVectorSet(
                static_cast<float>(basisAhead.x), static_cast<float>(basisAhead.y), static_cast<float>(basisAhead.z), 0.0f);
            const XMVECTOR lookUp = XMVectorSet(
                static_cast<float>(basisCamUp.x), static_cast<float>(basisCamUp.y), static_cast<float>(basisCamUp.z), 0.0f);
            view = XMMatrixLookToLH(eye, lookDir, lookUp);
        }

        // Keep the editor's saved lens untouched. All deferred passes use
        // this same reverse-Z projection when inspecting small surface detail.
        float nearPlane = cam.NearClip;
        if (usePlanetCamera)
        {
            double surfaceRadiusMetres = UnifiedField::PlanetPreviewGeometry::EarthSurfaceWindow.radius;
            const double clearance = UnifiedField::PlanetCamera::Get().ComputeGroundClearanceMetres(surfaceRadiusMetres);
            const double nearMetres = std::clamp(std::abs(clearance) * 0.08, 0.08, 5000.0);
            nearPlane = static_cast<float>(nearMetres / UnifiedField::PlanetPreviewGeometry::MetresPerSceneUnit);
        }
        else if (isActive && i == Camera::GetEditorCameraEntity() && !cam.IsOrthographic)
        {
            nearPlane = cam.NearClip * ProceduralScene::GlobeNavigationScale(transform.Position);
        }
        XMMATRIX proj = cam.IsOrthographic
                            ? SceneDepth::ReverseZOrthographicLH(cam.OrthographicHeight, aspectRatio, cam.NearClip, cam.FarClip)
                            : SceneDepth::InfiniteReverseZPerspectiveLH(cam.Fov, aspectRatio, nearPlane);
        const size_t jitterRow = cam.IsOrthographic ? 3 : 2;

        if (isActive && TemporalUpscaler::IsRequested())
        {
            const auto jitter = TemporalUpscaler::Jitter();
            proj.r[jitterRow].m128_f32[0] += jitter.x * 2.f / (std::max)(1u, GraphicsDevice::GetSceneWidth());
            proj.r[jitterRow].m128_f32[1] -= jitter.y * 2.f / (std::max)(1u, GraphicsDevice::GetSceneHeight());
        }
        else if (isActive && DlssUpscaler::IsRequested())
        {
            // NGX の InJitterOffset は「ピクセル単位・+X 右・+Y 下」。投影へは TSR と同じ向きで適用する。
            // 以前は両軸とも符号が逆で、静止中も画面全体がサブピクセル単位でがくがく揺れていた。
            const XMFLOAT2 jitter = DlssUpscaler::GetJitter();
            const float sign = DlssUpscaler::GetJitterProjectionSign();
            proj.r[jitterRow].m128_f32[0] += sign * jitter.x * 2.0f / (std::max)(1u, GraphicsDevice::GetSceneWidth());
            proj.r[jitterRow].m128_f32[1] -= sign * jitter.y * 2.0f / (std::max)(1u, GraphicsDevice::GetSceneHeight());
        }
        else if (RendererState::m_AntiAliasingMode == AntiAliasingMode::TAA)
        {
            // ジッター列の長さを内部解像度に合わせる（DLSS の推奨と同じ 8 × 拡大率²）。
            // 低い内部解像度では 1 出力ピクセルを埋めるのに多くの位相が必要で、短い列だと遠景が埋まらずちらつく。
            // フレーム番号をそのまま使うと、0 番（ジッター 0）が混ざったり位相の偏りが続いたりするので 1
            // からの周期にする
            const float upscale =
                (std::max)(1.0f, static_cast<float>(GraphicsDevice::GetWidth()) /
                                     (std::max)(static_cast<float>(GraphicsDevice::GetSceneWidth()), 1.0f));
            const UINT phaseCount = static_cast<UINT>(std::clamp(8.0f * upscale * upscale, 8.0f, 128.0f));
            const int phase = static_cast<int>(RendererState::m_TaaFrameIndex % phaseCount) + 1;
            float haltonX = Halton(phase, 2);
            float haltonY = Halton(phase, 3);

            float jitterX = (haltonX - 0.5f) * 2.0f / max((float)GraphicsDevice::GetSceneWidth(), 1.0f);
            float jitterY = (haltonY - 0.5f) * 2.0f / max((float)GraphicsDevice::GetSceneHeight(), 1.0f);

            proj.r[jitterRow].m128_f32[0] += jitterX;
            proj.r[jitterRow].m128_f32[1] += jitterY;
        }

        XMStoreFloat4x4(&cam.ViewMatrix, view);
        XMStoreFloat4x4(&cam.ProjectionMatrix, proj);
    }
    previousActiveCamera = activeCamera;
}


