#pragma once
// ============================================================================
// シーンビューのカメラ操作（EditorSceneNavigation）。
//  Unreal Engine のビューポート操作を基本に、テンキー視点 / パイ / Shift+A を併用する（ヘッダーのみ）。
//   ・右ドラッグ + WASD/QE : 既存の CameraSystem が処理（フライ移動。ホイールで速度）
//   ・左ドラッグ            : 前後移動（地面と平行）+ 左右旋回（UE）
//   ・左 + 右ドラッグ       : 上下 / 左右へパン（UE）
//   ・ホイール             : 注視点までの距離に比例したズーム
//   ・中ボタンドラッグ      : パン（Alt + 中も同じ）
//   ・Alt + 左ドラッグ      : 注視点を中心にオービット
//   ・Alt + 右ドラッグ      : ドリー（前後）
//   ・Ctrl + Alt + 左ドラッグ: 矩形選択（Shift で追加）
//   ・クリック（ドラッグなしで離す）: 選択
//   ・F                    : 選択中オブジェクトにフォーカス（滑らかに移動）
//   ・G                    : ゲームビュー（ギズモ等のエディター表示を隠す）
//   ・左上に FPS / GPU / 品質段階 のオーバーレイ（右上はナビゲーションギズモ）
// ============================================================================
#include <imgui.h>
#include "componentmanager.h"
#include "world.h"
#include "Camera.h"
#include "performancegovernor.h"
#include "graphicsdevice.h"
#include "viewportinputgate.h"
#include "proceduralscene.h"
#include "rendering/field/planetcamera.h"

namespace EditorSceneNavigation
{
    inline float& PivotDistance()
    {
        static float distance = 10.0f;
        return distance;
    }

    struct FocusAnimation
    {
        bool Active = false;
        float Time = 0.0f;
        XMFLOAT3 FromPosition{};
        XMFLOAT3 ToPosition{};
        XMFLOAT3 Forward{};
    };

    inline FocusAnimation& Focus()
    {
        static FocusAnimation animation;
        return animation;
    }

    // 左ボタンの押下状態（ビューポートで押し始めたドラッグを、外へ出ても追い続ける）
    struct LeftDragState
    {
        bool Active = false;    // ビューポート上で押し始め、まだ離していない
        bool Moved = false;     // しきい値を超えて動いた（= クリックではない）
        bool BoxSelect = false; // Ctrl + Alt で押し始めた
        bool Orbit = false;     // Alt で押し始めた（オービット）
        ImVec2 PressPos{};
        // このフレームに離された結果（ImGuiManager が読む）
        bool ClickReleased = false;
        bool BoxReleased = false;
        ImVec2 BoxMin{};
        ImVec2 BoxMax{};
    };

    inline LeftDragState& LeftDrag()
    {
        static LeftDragState state;
        return state;
    }

    // G：ゲームビュー（UE と同じ。ギズモ / ナビゲーション / ライト可視化などを隠す）
    inline bool& GameView()
    {
        static bool enabled = false;
        return enabled;
    }

    // 左ドラッグがカメラ操作として使われているか（ピッキング・ギズモより優先する）
    inline bool IsLeftNavigating()
    {
        const auto& drag = LeftDrag();
        return drag.Active && drag.Moved && !drag.BoxSelect;
    }

    inline XMVECTOR ForwardOf(const TransformComponent& transform)
    {
        return XMVector3Normalize(
            XMVector3TransformNormal(XMVectorSet(0.0f, 0.0f, 1.0f, 0.0f),
                                     XMMatrixRotationRollPitchYaw(transform.Rotation.x, transform.Rotation.y, 0.0f)));
    }

    inline void Store(TransformComponent& transform, CameraComponent& camera, XMVECTOR eye, XMVECTOR forward)
    {
        XMStoreFloat3(&transform.Position, eye);
        XMStoreFloat3(&camera.Target, XMVectorAdd(eye, forward));
        camera.LockOnTarget = g_kINVALID_ENTITY;
        transform.IsDirty = true;
    }

    inline bool GetEditorCamera(EntityID& entity)
    {
        entity = Camera::GetCameraEntity();
        if (entity == g_kINVALID_ENTITY || !Registry::IsAlive(entity) ||
            !ComponentManager::HasComponent<CameraComponent>(entity) ||
            !ComponentManager::HasComponent<TransformComponent>(entity))
        {
            return false;
        }
        const auto& camera = ComponentManager::GetComponentUnchecked<CameraComponent>(entity);
        return camera.AllowUserControl && !camera.IsGameCamera;
    }

    inline void SetPlanetCameraMode(UnifiedField::PlanetGlobe::CameraNavigationMode newMode)
    {
        auto& settings = UnifiedField::PlanetGlobe::GetSettings();
        if (settings.CameraMode == newMode)
        {
            return;
        }
        settings.CameraMode = newMode;

        EntityID cameraEntity = g_kINVALID_ENTITY;
        if (!GetEditorCamera(cameraEntity))
        {
            UnifiedField::PlanetCamera::Reset();
            return;
        }

        auto& transform = ComponentManager::GetComponentUnchecked<TransformComponent>(cameraEntity);
        auto& camera = ComponentManager::GetComponentUnchecked<CameraComponent>(cameraEntity);
        auto& pcam = UnifiedField::PlanetCamera::Get();

        if (newMode == UnifiedField::PlanetGlobe::CameraNavigationMode::Standard)
        {
            if (pcam.Initialized)
            {
                pcam.SyncToStandardCamera(transform.Position, transform.Rotation, camera.Target, camera.Up);
                transform.IsDirty = true;
                camera.LockOnTarget = g_kINVALID_ENTITY;
                Focus().Active = false;
            }
            UnifiedField::PlanetCamera::Reset();
        }
        else
        {
            pcam.SyncFromFloatCamera(transform.Position, camera.Target);
            Focus().Active = false;
        }
        Camera::NotifyCut();
    }

    inline void FocusOn(EntityID selected)
    {
        EntityID cameraEntity;
        if (!GetEditorCamera(cameraEntity) || selected == g_kINVALID_ENTITY || !Registry::IsAlive(selected) ||
            !ComponentManager::HasComponent<TransformComponent>(selected))
        {
            return;
        }
        const auto& target = ComponentManager::GetComponentUnchecked<TransformComponent>(selected);
        XMFLOAT3 center = target.Position;
        float radius = (std::max)((std::max)(fabsf(target.Scale.x), fabsf(target.Scale.y)), fabsf(target.Scale.z));
        if (ComponentManager::HasComponent<AABBComponent>(selected))
        {
            const auto& bounds = ComponentManager::GetComponentUnchecked<AABBComponent>(selected);
            center.x += bounds.Center.x * target.Scale.x;
            center.y += bounds.Center.y * target.Scale.y;
            center.z += bounds.Center.z * target.Scale.z;
            const float ex = bounds.Extents.x * target.Scale.x;
            const float ey = bounds.Extents.y * target.Scale.y;
            const float ez = bounds.Extents.z * target.Scale.z;
            radius = sqrtf(ex * ex + ey * ey + ez * ez);
        }
        radius = (std::max)(radius, 0.25f);

        auto& transform = ComponentManager::GetComponentUnchecked<TransformComponent>(cameraEntity);
        const auto& camera = ComponentManager::GetComponentUnchecked<CameraComponent>(cameraEntity);
        const float halfFov = (std::max)(camera.Fov * 0.5f, 0.1f);
        const float distance = radius / sinf(halfFov) * 1.1f;
        const XMVECTOR forward = ForwardOf(transform);

        auto& focus = Focus();
        focus.Active = true;
        focus.Time = 0.0f;
        focus.FromPosition = transform.Position;
        XMStoreFloat3(&focus.ToPosition, XMVectorSubtract(XMLoadFloat3(&center), XMVectorScale(forward, distance)));
        XMStoreFloat3(&focus.Forward, forward);
        PivotDistance() = distance;
    }

    // 左ボタンの押下 / ドラッグ / 解放を追跡する（カメラが無くても選択のために動かす）
    inline void UpdateLeftDrag(bool sceneHovered, bool gizmoInUse)
    {
        ImGuiIO& io = ImGui::GetIO();
        auto& drag = LeftDrag();
        drag.ClickReleased = false;
        drag.BoxReleased = false;
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) && sceneHovered && !gizmoInUse)
        {
            drag.Active = true;
            drag.Moved = false;
            drag.BoxSelect = io.KeyCtrl && io.KeyAlt;
            drag.Orbit = io.KeyAlt && !io.KeyCtrl;
            drag.PressPos = io.MousePos;
        }
        if (!drag.Active)
        {
            return;
        }
        const float dx = io.MousePos.x - drag.PressPos.x;
        const float dy = io.MousePos.y - drag.PressPos.y;
        if (dx * dx + dy * dy > 16.0f)
        {
            drag.Moved = true;
        }
        if (drag.BoxSelect && drag.Moved)
        {
            drag.BoxMin = ImVec2((std::min)(drag.PressPos.x, io.MousePos.x), (std::min)(drag.PressPos.y, io.MousePos.y));
            drag.BoxMax = ImVec2((std::max)(drag.PressPos.x, io.MousePos.x), (std::max)(drag.PressPos.y, io.MousePos.y));
            ImDrawList* draw = ImGui::GetForegroundDrawList();
            draw->AddRectFilled(drag.BoxMin, drag.BoxMax, IM_COL32(255, 255, 255, 28));
            draw->AddRect(drag.BoxMin, drag.BoxMax, IM_COL32(255, 255, 255, 190), 0.0f, 0, 1.0f);
        }
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left))
        {
            if (drag.BoxSelect && drag.Moved)
            {
                drag.BoxReleased = true;
            }
            else if (!drag.Moved && !drag.Orbit && !drag.BoxSelect && !ImGui::IsMouseDown(ImGuiMouseButton_Right))
            {
                drag.ClickReleased = true;
            }
            drag.Active = false;
        }
    }

    // シーンビュー描画の直後に呼ぶ。
    inline void Update(bool sceneHovered, EntityID selected, bool gizmoInUse)
    {
        UpdateLeftDrag(sceneHovered, gizmoInUse);
        ImGuiIO& io = ImGui::GetIO();
        // G：ゲームビュー（文字入力中・右ドラッグ中は無効）
        if (sceneHovered && !io.WantTextInput && !ImGui::IsAnyItemActive() && !io.KeyCtrl && !io.KeyAlt &&
            !io.KeyShift && !ImGui::IsMouseDown(ImGuiMouseButton_Right) && ImGui::IsKeyPressed(ImGuiKey_G, false))
        {
            GameView() = !GameView();
        }
        // 左右同時 / Alt+右ドラッグの間は、右ドラッグの視点回転・WASD を止める
        const bool leftDown = ImGui::IsMouseDown(ImGuiMouseButton_Left) && LeftDrag().Active;
        ViewportInputGate::g_SuppressLook = ViewportInputGate::g_RightLookActive && (leftDown || io.KeyAlt);
        EntityID cameraEntity;
        if (!GetEditorCamera(cameraEntity))
        {
            Focus().Active = false;
            return;
        }
        auto& camera = ComponentManager::GetComponentUnchecked<CameraComponent>(cameraEntity);
        auto& transform = ComponentManager::GetComponentUnchecked<TransformComponent>(cameraEntity);
        float& pivotDistance = PivotDistance();
        const float groundScale = camera.IsOrthographic ? 1.0f : ProceduralScene::GlobeNavigationScale(transform.Position);
        const float moveDistance = groundScale < 1.0f ? groundScale : pivotDistance;

        // F でフォーカス（Unity と同じく右ドラッグ中は無効）
        if (sceneHovered && !io.WantTextInput && !ImGui::IsAnyItemActive() &&
            !ImGui::IsMouseDown(ImGuiMouseButton_Right) && ImGui::IsKeyPressed(ImGuiKey_F, false))
        {
            FocusOn(selected);
        }

        auto& focus = Focus();
        if (focus.Active)
        {
            focus.Time += io.DeltaTime;
            const float t = (std::min)(focus.Time / 0.25f, 1.0f);
            const float eased = 1.0f - (1.0f - t) * (1.0f - t) * (1.0f - t);
            const XMVECTOR eye =
                XMVectorLerp(XMLoadFloat3(&focus.FromPosition), XMLoadFloat3(&focus.ToPosition), eased);
            Store(transform, camera, eye, XMLoadFloat3(&focus.Forward));
            if (t >= 1.0f)
            {
                focus.Active = false;
            }
        }

        const auto& drag = LeftDrag();
        // ビューポートで押し始めたドラッグは、カーソルがビューポートの外へ出ても続ける（UE と同じ）
        const bool dragging = drag.Active && !drag.BoxSelect;
        if ((!sceneHovered && !dragging && !ViewportInputGate::g_RightLookActive) || gizmoInUse)
        {
            return;
        }

        // Planet-relative FP64 horizon navigation (modeled on 3merillon/mote camera.ts):
        // Active only when the Planet camera mode is selected.
        if (ProceduralScene::WantsGpuGlobe() && UnifiedField::PlanetGlobe::IsPlanetCameraModeEnabled() &&
            !camera.IsOrthographic)
        {
            auto& pcam = UnifiedField::PlanetCamera::Get();
            if (!pcam.Initialized)
            {
                pcam.SyncFromFloatCamera(transform.Position, camera.Target);
            }

            UnifiedField::PlanetCamera::Vec3d pRight{};
            UnifiedField::PlanetCamera::Vec3d pCamUp{};
            UnifiedField::PlanetCamera::Vec3d pAhead{};
            pcam.GetBasis(pRight, pCamUp, pAhead);

            const ImVec2 mouse = io.MouseDelta;
            const double baseSpeed = pcam.ComputeFlightSpeedMetresPerSec(ViewportInputGate::g_EditorCameraSpeedScale);
            bool moved = false;

            auto syncBack = [&]()
            {
                pcam.Settle();
                pcam.GetBasis(pRight, pCamUp, pAhead);
                transform.Position = {static_cast<float>(pcam.Eye.x), static_cast<float>(pcam.Eye.y),
                                      static_cast<float>(pcam.Eye.z)};
                camera.Target = {transform.Position.x + static_cast<float>(pAhead.x),
                                 transform.Position.y + static_cast<float>(pAhead.y),
                                 transform.Position.z + static_cast<float>(pAhead.z)};
                camera.Up = {static_cast<float>(pCamUp.x), static_cast<float>(pCamUp.y),
                             static_cast<float>(pCamUp.z)};
                camera.LockOnTarget = g_kINVALID_ENTITY;
                transform.IsDirty = true;
                focus.Active = false;
            };

            // Wheel zoom: smooth exponential approach without stopping at a fixed floor
            if (sceneHovered && fabsf(io.MouseWheel) > 0.001f && !ImGui::IsMouseDown(ImGuiMouseButton_Right))
            {
                double mult = 0.28;
                if (io.KeyShift)
                {
                    mult = 0.90;
                }
                const double stepMetres = baseSpeed * mult * double(io.MouseWheel);
                pcam.MoveByDeltaMetres(UnifiedField::PlanetCamera::Scale(pAhead, stepMetres), true);
                syncBack();
                return;
            }

            const bool rightHeld = ImGui::IsMouseDown(ImGuiMouseButton_Right) && ViewportInputGate::g_RightLookActive;
            const bool leftHeld = ImGui::IsMouseDown(ImGuiMouseButton_Left) && dragging;

            // Middle drag or Left+Right drag: pan in local planetary tangent plane
            if (((sceneHovered && ImGui::IsMouseDown(ImGuiMouseButton_Middle)) || (leftHeld && rightHeld && !io.KeyAlt)) &&
                (mouse.x != 0.0f || mouse.y != 0.0f))
            {
                const double panScale = baseSpeed * 0.0045;
                const UnifiedField::PlanetCamera::Vec3d delta = UnifiedField::PlanetCamera::Add(
                    UnifiedField::PlanetCamera::Scale(pRight, -double(mouse.x) * panScale),
                    UnifiedField::PlanetCamera::Scale(pCamUp, double(mouse.y) * panScale));
                pcam.MoveByDeltaMetres(delta, true);
                moved = true;
            }
            // Alt + Right drag: dolly forward/backward
            else if (io.KeyAlt && rightHeld && !leftHeld && (mouse.x != 0.0f || mouse.y != 0.0f))
            {
                const double dollyMetres = baseSpeed * 0.008 * double(mouse.x - mouse.y);
                pcam.MoveByDeltaMetres(UnifiedField::PlanetCamera::Scale(pAhead, dollyMetres), true);
                moved = true;
            }
            // Left drag: turn around local planetary Up + glide parallel to local horizon
            else if (leftHeld && !rightHeld && !io.KeyAlt && !io.KeyCtrl && drag.Moved &&
                     (mouse.x != 0.0f || mouse.y != 0.0f))
            {
                pcam.Turn(double(mouse.x) * 0.004);
                const double glideMetres = -double(mouse.y) * baseSpeed * 0.012;
                pcam.MoveByDeltaMetres(UnifiedField::PlanetCamera::Scale(pcam.Heading, glideMetres), true);
                moved = true;
            }
            // Alt + Left drag: look/orbit cleanly around local planetary horizon
            else if (io.KeyAlt && !io.KeyCtrl && leftHeld && (mouse.x != 0.0f || mouse.y != 0.0f))
            {
                double surfaceRadius = UnifiedField::PlanetPreviewGeometry::EarthSurfaceWindow.radius;
                const double clearance = pcam.ComputeGroundClearanceMetres(surfaceRadius);
                const double orbitDistMetres = (std::max)(clearance * 1.15, 4.0);
                const double orbitDistScene = orbitDistMetres / UnifiedField::PlanetPreviewGeometry::MetresPerSceneUnit;
                const UnifiedField::PlanetCamera::Vec3d pivot = UnifiedField::PlanetCamera::Add(
                    pcam.Eye, UnifiedField::PlanetCamera::Scale(pAhead, orbitDistScene));

                pcam.Turn(double(mouse.x) * 0.005);
                pcam.Tilt(-double(mouse.y) * 0.005);
                pcam.GetBasis(pRight, pCamUp, pAhead);
                pcam.Eye = UnifiedField::PlanetCamera::Sub(
                    pivot, UnifiedField::PlanetCamera::Scale(pAhead, orbitDistScene));
                pcam.MoveByDeltaMetres({0.0, 0.0, 0.0}, true);
                moved = true;
            }

            if (moved)
            {
                syncBack();
            }
            return;
        }

        XMVECTOR eye = XMLoadFloat3(&transform.Position);
        XMVECTOR forward = ForwardOf(transform);
        const XMMATRIX rotation = XMMatrixRotationRollPitchYaw(transform.Rotation.x, transform.Rotation.y, 0.0f);
        const XMVECTOR right = XMVector3TransformNormal(XMVectorSet(1.0f, 0.0f, 0.0f, 0.0f), rotation);
        const XMVECTOR up = XMVector3TransformNormal(XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f), rotation);
        const ImVec2 mouse = io.MouseDelta;

        // ホイール：注視点までの距離に比例
        if (sceneHovered && fabsf(io.MouseWheel) > 0.001f && !ImGui::IsMouseDown(ImGuiMouseButton_Right))
        {
            const float step = (std::max)(moveDistance * 0.12f, 0.05f * groundScale) * io.MouseWheel * (io.KeyShift ? 3.0f : 1.0f);
            eye = XMVectorAdd(eye, XMVectorScale(forward, step));
            pivotDistance = (std::max)(pivotDistance - step, 0.2f);
            focus.Active = false;
            Store(transform, camera, eye, forward);
            return;
        }

        const bool rightHeld = ImGui::IsMouseDown(ImGuiMouseButton_Right) && ViewportInputGate::g_RightLookActive;
        const bool leftHeld = ImGui::IsMouseDown(ImGuiMouseButton_Left) && dragging;
        // 中ボタン（Alt + 中も同じ）/ 左 + 右：パン（UE）
        if (((sceneHovered && ImGui::IsMouseDown(ImGuiMouseButton_Middle)) || (leftHeld && rightHeld && !io.KeyAlt)) &&
            (mouse.x != 0.0f || mouse.y != 0.0f))
        {
            const float scale = (std::max)(moveDistance, 0.5f * groundScale) * 0.0018f;
            eye = XMVectorAdd(eye, XMVectorScale(right, -mouse.x * scale));
            eye = XMVectorAdd(eye, XMVectorScale(up, mouse.y * scale));
            focus.Active = false;
            Store(transform, camera, eye, forward);
            return;
        }

        // Alt + 右：ドリー（UE）
        if (io.KeyAlt && rightHeld && !leftHeld && (mouse.x != 0.0f || mouse.y != 0.0f))
        {
            const float step = (std::max)(moveDistance, 0.5f * groundScale) * 0.004f * (mouse.x - mouse.y);
            eye = XMVectorAdd(eye, XMVectorScale(forward, step));
            pivotDistance = (std::max)(pivotDistance - step, 0.2f);
            focus.Active = false;
            Store(transform, camera, eye, forward);
            return;
        }

        // 左ドラッグのみ：地面と平行に前後移動 + 左右旋回（UE）
        if (leftHeld && !rightHeld && !io.KeyAlt && !io.KeyCtrl && drag.Moved && (mouse.x != 0.0f || mouse.y != 0.0f))
        {
            transform.Rotation.y += mouse.x * 0.004f;
            forward = ForwardOf(transform);
            XMVECTOR flat = XMVectorSet(XMVectorGetX(forward), 0.0f, XMVectorGetZ(forward), 0.0f);
            if (XMVectorGetX(XMVector3LengthSq(flat)) < 1.0e-6f)
            {
                flat = XMVectorSet(sinf(transform.Rotation.y), 0.0f, cosf(transform.Rotation.y), 0.0f);
            }
            flat = XMVector3Normalize(flat);
            const float speed = (std::max)(moveDistance, groundScale) * 0.006f * ViewportInputGate::g_EditorCameraSpeedScale;
            eye = XMVectorAdd(eye, XMVectorScale(flat, -mouse.y * speed));
            focus.Active = false;
            Store(transform, camera, eye, forward);
            return;
        }

        if (io.KeyAlt && !io.KeyCtrl && (mouse.x != 0.0f || mouse.y != 0.0f))
        {
            // Alt + 左：オービット
            if (leftHeld)
            {
                const XMVECTOR pivot = XMVectorAdd(eye, XMVectorScale(forward, pivotDistance));
                transform.Rotation.y += mouse.x * 0.005f;
                transform.Rotation.x =
                    (std::clamp)(transform.Rotation.x + mouse.y * 0.005f, -XM_PIDIV2 + 0.01f, XM_PIDIV2 - 0.01f);
                forward = ForwardOf(transform);
                eye = XMVectorSubtract(pivot, XMVectorScale(forward, pivotDistance));
                focus.Active = false;
                Store(transform, camera, eye, forward);
                return;
            }
        }
    }

    // シーンビュー左上の統計表示
    inline void DrawOverlay(ImDrawList* drawList, ImVec2 position, ImVec2 size)
    {
        if (!drawList || size.x < 200.0f || size.y < 80.0f)
        {
            return;
        }
        char line0[96];
        char line1[96];
        char line2[96];
        const float fps = World::GetFrameRate();
        const int target = World::GetTargetFrameRate();
        snprintf(line0, sizeof(line0), "%.0f FPS  (目標 %d)", fps, target);
        snprintf(line1, sizeof(line1), "GPU %.2f ms / %.2f ms", PerformanceGovernor::GetSmoothedGpuMs(),
                 PerformanceGovernor::GetBudgetMs());
        snprintf(line2, sizeof(line2), "品質 %s   %ux%u",
                 PerformanceGovernor::GetTierName(PerformanceGovernor::GetTier()), GraphicsDevice::GetSceneWidth(),
                 GraphicsDevice::GetSceneHeight());
        const float lineHeight = ImGui::GetTextLineHeight();
        float width = (std::max)((std::max)(ImGui::CalcTextSize(line0).x, ImGui::CalcTextSize(line1).x),
                                 ImGui::CalcTextSize(line2).x);
        // 右上はナビゲーションギズモ（UE / Blender と同じ配置）なので、統計は左上に表示する
        const ImVec2 boxMin(position.x + 8.0f, position.y + 8.0f);
        const ImVec2 boxMax(boxMin.x + width + 12.0f, boxMin.y + lineHeight * 3.0f + 10.0f);
        drawList->AddRectFilled(boxMin, boxMax, IM_COL32(20, 20, 20, 170), 4.0f);
        const ImU32 fpsColor =
            fps >= target * 0.97f ? IM_COL32(120, 220, 140, 255)
                                  : (fps >= target * 0.75f ? IM_COL32(240, 200, 90, 255) : IM_COL32(240, 100, 90, 255));
        drawList->AddText(ImVec2(boxMin.x + 6.0f, boxMin.y + 5.0f), fpsColor, line0);
        drawList->AddText(ImVec2(boxMin.x + 6.0f, boxMin.y + 5.0f + lineHeight), IM_COL32(220, 220, 220, 255), line1);
        drawList->AddText(ImVec2(boxMin.x + 6.0f, boxMin.y + 5.0f + lineHeight * 2.0f), IM_COL32(180, 180, 180, 255),
                          line2);
    }
} // 名前空間 EditorSceneNavigation の終わり。
