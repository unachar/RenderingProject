#include "pch.h"
#include "editorworkspace.h"
#include "editorshell.h"
#include "editorpreferences.h"
#include "editorscenenavigation.h"
#include "imguimanager.h"
#include <unordered_map>
#include <json/json.h>
#include "daynightcycle.h"
#include "renderingvalidation.h"
#include "projectmanager.h"
#include "physicssystem.h"
#include "transformmath.h"
#include "systemmanager.h"
#include "timelinesystem.h"
#include "proceduralscene.h"
#include "geometrygraphruntime.h"
#include "effects/niagarascene.h"
#include "niagarawindow.h"
#include "unablueprintwindow.h"
#include "animator.h"
#include "texturemanager.h"
#include "modelmanager.h"
#include "scenefile.h"
#include "scenejsoninput.h"
#include "science/presentation/naturalscienceparameters.h"
#include "science/matter/gasfield.h"
#include "science/matter/mattersimulation.h"
#include <tuple>
#include "editorwidgets.h"
#include "editormenus.h"
#include "camera.h"
#include "graphicsdevice.h"
#include "light.h"
#include "rendertargets.h"
#include "sun.h"
#include "world.h"
#include "scenehierarchy.h"
#include "outlinerfolderindex.h"
#include "prefabformat.h"
#include "graphicslog.h"
#include "primitivegeometry.h"
#include "materialmanager.h"
#include "gpuscene/gpuscenechanges.h"
#include "gbufferpreview.h"
#include "renderconfiguration.h"
#include "editorvisibility.h"
#include "editoricons.h"
#include "editorqol.h"
#include <fstream>
#include <future>
#include <thread>
#include <mutex>
#include <chrono>
#include <sstream>
#include <iomanip>
#include <algorithm>
#include <bitset>
#include <cstddef>
#include <span>
#include <string_view>
#include <type_traits>
#include <cctype>
#include <cmath>
#include <unordered_set>
#include <set>
#include <functional>
#include <DirectXCollision.h>
#include <ImGuizmo.h>
#include "scenedepth.h"
#include "virtualgeometry/virtualgeometrydebug.h"

using namespace EditorWidgets;

void SceneFile::Visit(Archive& a, Science::NaturalScienceComponent& c)
{
    a("enabled", c.Enabled);
    if (a.Reading())
    {
        c.LaboratoryDisplay = true;
    }
    if (a.Reading() || !c.LaboratoryDisplay)
    {
        a.Object("matter", [&](Archive& matter) {
            c.LaboratoryDisplay = false;
            auto& settings = c.Matter;
            matter("role", settings.Role);
            matter("initialState", settings.InitialState);
            matter("substance", settings.Substance);
            matter.Array("composition", settings.Composition, [](Archive& species, Science::SpeciesFraction& entry) {
                species("species", entry.Id);
                species("massFraction", entry.MassFraction);
                species("phase", entry.PhaseOverride);
            });
            matter("temperatureK", settings.TemperatureK);
            matter("pressurePa", settings.PressurePa);
            matter("massKg", settings.MassKg);
            matter("volumeM3", settings.VolumeM3);
            matter("densityKgM3", settings.DensityKgM3);
            matter("specificHeatJPerKgK", settings.SpecificHeatJPerKgK);
            matter("conductivityWPerMK", settings.ConductivityWPerMK);
            matter("expansionPerK", settings.ExpansionPerK);
            matter("meltingK", settings.MeltingK);
            matter("boilingK", settings.BoilingK);
            matter("fusionJPerKg", settings.FusionJPerKg);
            matter("vaporizationJPerKg", settings.VaporizationJPerKg);
            matter("emissivity", settings.Emissivity);
            matter("heatingW", settings.HeatingW);
            matter("convectionWPerM2K", settings.ConvectionWPerM2K);
            matter("thermal", settings.Thermal);
            matter("phaseTransition", settings.PhaseTransition);
            matter("interaction", settings.Interaction);
            matter("diffusivityM2PerS", settings.DiffusivityM2PerS);
            matter("chemistry", settings.Chemistry);
            matter("renderSurface", settings.RenderSurface);
            matter("thermalEmissionGain", settings.ThermalEmissionGain);
            matter("relativeHumidity", settings.RelativeHumidity);
            matter("oxygenMoleFraction", settings.OxygenMoleFraction);
            matter("solarWPerM2", settings.SolarWPerM2);
            matter("altitudeM", settings.AltitudeM);
            matter("groundTemperatureK", settings.GroundTemperatureK);
            matter("gravityMPerS2", settings.GravityMPerS2);
            matter("windMPerS", settings.WindMPerS);
            matter("lapseRateKPerKm", settings.LapseRateKPerKm);
            matter("timeScale", settings.TimeScale);
            matter.Object("gasVolume", [&](Archive& gas) {
                auto& volume = settings.GasVolume;
                gas("enabled", volume.Enabled);
                gas("mode", volume.Mode);
                gas("domainScale", volume.DomainScale);
                gas("openBoundary", volume.OpenBoundary);
                gas("resolution", volume.Resolution);
                gas("emissionKgPerS", volume.EmissionKgPerS);
                gas("particleRadiusM", volume.ParticleRadiusM);
                gas("budgetMilliseconds", volume.BudgetMilliseconds);
            });
        });
    }
    if (!c.LaboratoryDisplay)
    {
        if (a.Reading())
        {
            c.Matter.Role = static_cast<Science::MatterRole>(std::clamp(static_cast<int>(c.Matter.Role), 0, 2));
            c.Matter.InitialState = static_cast<Science::MatterState>(std::clamp(static_cast<int>(c.Matter.InitialState), 0, 2));
            auto& volume = c.Matter.GasVolume;
            volume.Mode = static_cast<Science::GasVolumeMode>(std::clamp(static_cast<int>(volume.Mode), 0, 3));
            volume.DomainScale = std::isfinite(volume.DomainScale) ? std::clamp(volume.DomainScale, 1.0, 16.0) : 2.0;
            volume.Resolution = std::clamp(volume.Resolution, 8, 96);
            volume.ParticleRadiusM = std::isfinite(volume.ParticleRadiusM) ? std::clamp(volume.ParticleRadiusM, 1e-7, 1e-2) : 10e-6;
            volume.BudgetMilliseconds = std::isfinite(volume.BudgetMilliseconds) ? std::clamp(volume.BudgetMilliseconds, 0.5, 100.0) : 8.0;
            c.Matter.TimeScale = std::isfinite(c.Matter.TimeScale) ? std::clamp(c.Matter.TimeScale, 0.0, 3600.0) : 1.0;
        }
        return;
    }
    Science::VisitNaturalScienceParameters(c, [&](const char* key, const char*, auto fields) {
        a.Object(key, [&](Archive& group) {
            fields([&](const char* name, const char*, auto& value, auto... range) {
                group(name, value);
                if constexpr (sizeof...(range) == 3)
                {
                    if (group.Reading())
                    {
                        const auto [minimum, maximum, format] = std::tuple{range...};
                        if constexpr (std::is_floating_point_v<std::remove_reference_t<decltype(value)>>)
                        {
                            if (!std::isfinite(value))
                            {
                                value = minimum;
                            }
                        }
                        value = std::clamp(value, minimum, maximum);
                    }
                }
            });
        });
    });
    if (a.Reading())
    {
        c.Simulation.Heat.Validate();
        c.Simulation.Clouds.Validate();
    }
}

namespace
{
    // シーン描画の時間 AA 用ジッターは、最終画像に重ねるギズモとマウス判定には適用しない。
    bool TryGetSceneOverlayMatrices(XMMATRIX& view, XMMATRIX& projection)
    {
        const EntityID camera = Camera::GetCameraEntity();
        if (camera == g_kINVALID_ENTITY || !Registry::IsAlive(camera))
        {
            return false;
        }
        Camera::GetCameraMatrices(camera, view, projection);
        XMFLOAT4X4 stableProjection{};
        XMStoreFloat4x4(&stableProjection, projection);
        SceneDepth::SetProjectionJitter(stableProjection, {});
        projection = XMLoadFloat4x4(&stableProjection);

        // シーン切り替え直後、初回のカメラ更新前はゼロ行列を逆変換しない。
        const float determinant = XMVectorGetX(XMMatrixDeterminant(view * projection));
        return std::isfinite(determinant) && determinant != 0.0f;
    }

    // ---- NaturalScience の気体ボリューム：メッシュの代わりに、範囲をワイヤーフレームの箱で重ねる
    //  ・実線：Entity の範囲（気体を置いた場所）。選択中は太く明るく
    //  ・淡い線：Initial / Emitter が広がる範囲（範囲の倍率）。再生中は共有の計算領域も重ねる
    void DrawWorldLine(ImDrawList* draw, XMVECTOR start, XMVECTOR end, FXMMATRIX viewProjection, ImVec2 origin,
                       ImVec2 size, ImU32 color, float thickness)
    {
        XMVECTOR first = XMVector4Transform(start, viewProjection);
        XMVECTOR second = XMVector4Transform(end, viewProjection);
        // 同次座標で視錐台にクリップし、カメラの後ろへ回った端点で線が反転しないようにする（逆 Z も同じ式で扱える）
        const XMVECTOR planes[] = {XMVectorSet(1, 0, 0, 1), XMVectorSet(-1, 0, 0, 1), XMVectorSet(0, 1, 0, 1),
                                   XMVectorSet(0, -1, 0, 1), XMVectorSet(0, 0, 1, 0), XMVectorSet(0, 0, -1, 1)};
        for (const auto& plane : planes)
        {
            const float a = XMVectorGetX(XMVector4Dot(first, plane));
            const float b = XMVectorGetX(XMVector4Dot(second, plane));
            if (a < 0.0f && b < 0.0f)
            {
                return;
            }
            if ((a < 0.0f) != (b < 0.0f))
            {
                const XMVECTOR intersection = XMVectorLerp(first, second, a / (a - b));
                (a < 0.0f ? first : second) = intersection;
            }
        }
        const auto toScreen = [&](FXMVECTOR clip) {
            const float w = (std::max)(XMVectorGetW(clip), 1e-6f);
            return ImVec2(origin.x + (XMVectorGetX(clip) / w * 0.5f + 0.5f) * size.x,
                          origin.y + (0.5f - XMVectorGetY(clip) / w * 0.5f) * size.y);
        };
        draw->AddLine(toScreen(first), toScreen(second), color, thickness);
    }

    void DrawWorldBox(ImDrawList* draw, const BoundingBox& box, FXMMATRIX viewProjection, ImVec2 origin, ImVec2 size,
                      ImU32 color, float thickness)
    {
        XMFLOAT3 corners[BoundingBox::CORNER_COUNT];
        box.GetCorners(corners);
        // GetCorners の順序：0–3 が手前の面、4–7 が奥の面（どちらも同じ回り順）
        constexpr int kEdges[12][2] = {{0, 1}, {1, 2}, {2, 3}, {3, 0}, {4, 5}, {5, 6},
                                       {6, 7}, {7, 4}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};
        for (const auto& edge : kEdges)
        {
            DrawWorldLine(draw, XMVectorSetW(XMLoadFloat3(&corners[edge[0]]), 1.0f),
                          XMVectorSetW(XMLoadFloat3(&corners[edge[1]]), 1.0f), viewProjection, origin, size, color,
                          thickness);
        }
    }

    void DrawGasVolumeBounds(ImDrawList* draw, ImVec2 origin, ImVec2 size, EntityID selected)
    {
        if (!draw || size.x <= 0.0f || size.y <= 0.0f || EditorVisibility::g_Replaced.empty())
        {
            return;
        }
        XMMATRIX view, projection;
        if (!TryGetSceneOverlayMatrices(view, projection))
        {
            return;
        }
        const XMMATRIX viewProjection = view * projection;
        const float scale = EditorPreferences::Get().UiScale;
        draw->PushClipRect(origin, {origin.x + size.x, origin.y + size.y}, true);
        if (const auto* field = Science::MatterSimulation::SceneGasField(); field && field->Valid())
        {
            DrawWorldBox(draw, field->Domain(), viewProjection, origin, size, IM_COL32(120, 200, 255, 60), 1.0f * scale);
        }
        for (const uint32_t entity : EditorVisibility::g_Replaced)
        {
            BoundingBox volume, domain;
            if (EditorVisibility::IsHiddenByUser(entity) ||
                !Science::MatterSimulation::GasVolumeBounds(entity, volume, domain))
            {
                continue;
            }
            const bool isSelected = entity == selected;
            if (domain.Extents.x != volume.Extents.x || domain.Extents.y != volume.Extents.y ||
                domain.Extents.z != volume.Extents.z)
            {
                DrawWorldBox(draw, domain, viewProjection, origin, size,
                             isSelected ? IM_COL32(150, 215, 255, 110) : IM_COL32(150, 215, 255, 55), 1.0f * scale);
            }
            DrawWorldBox(draw, volume, viewProjection, origin, size,
                         isSelected ? IM_COL32(170, 225, 255, 255) : IM_COL32(150, 215, 255, 170),
                         (isSelected ? 2.0f : 1.25f) * scale);
        }
        draw->PopClipRect();
    }

    // ---- コライダーのギズモ（Unity の Collider Gizmo に当たる表示）
    //  ・物理ボディと同じ計算（ComputeColliderGeometry）で、当たり判定の形をワイヤーフレームで重ねる
    //  ・Is Trigger は別の色。「すべて」表示では、選択していないものを薄く描く
    //  ・再生中は、接触している点に印を付け、法線を線で描く
    struct GizmoViewport
    {
        ImDrawList* Draw = nullptr;
        XMMATRIX ViewProjection{};
        ImVec2 Origin{};
        ImVec2 Size{};
        XMMATRIX CameraWorld{};
        bool Orthographic = false;
    };

    void DrawGizmoLine(const GizmoViewport& viewport, FXMVECTOR start, FXMVECTOR end, ImU32 color, float thickness)
    {
        DrawWorldLine(viewport.Draw, XMVectorSetW(start, 1.0f), XMVectorSetW(end, 1.0f), viewport.ViewProjection,
                      viewport.Origin, viewport.Size, color, thickness);
    }

    // center を中心に、axisU と axisV が張る平面へ半径 radius の円弧を描く（角度はラジアン）
    void DrawGizmoArc(const GizmoViewport& viewport, FXMVECTOR center, FXMVECTOR axisU, FXMVECTOR axisV, float radius,
                      float startAngle, float endAngle, ImU32 color, float thickness)
    {
        constexpr int kSegmentsPerCircle = 48;
        const float span = endAngle - startAngle;
        const int segments = (std::max)(4, static_cast<int>(kSegmentsPerCircle * fabsf(span) / XM_2PI + 0.5f));
        auto pointAt = [&](float angle) {
            return XMVectorAdd(center, XMVectorScale(XMVectorAdd(XMVectorScale(axisU, cosf(angle)),
                                                                 XMVectorScale(axisV, sinf(angle))),
                                                    radius));
        };
        XMVECTOR previous = pointAt(startAngle);
        for (int i = 1; i <= segments; ++i)
        {
            const XMVECTOR next = pointAt(startAngle + span * static_cast<float>(i) / static_cast<float>(segments));
            DrawGizmoLine(viewport, previous, next, color, thickness);
            previous = next;
        }
    }

    void DrawGizmoCircle(const GizmoViewport& viewport, FXMVECTOR center, FXMVECTOR axisU, FXMVECTOR axisV,
                         float radius, ImU32 color, float thickness)
    {
        DrawGizmoArc(viewport, center, axisU, axisV, radius, 0.0f, XM_2PI, color, thickness);
    }

    // 箱：中心・回転・半分の大きさから 12 本の辺を描く
    void DrawGizmoBox(const GizmoViewport& viewport, FXMVECTOR center, FXMMATRIX rotation, const XMFLOAT3& halfExtent,
                      ImU32 color, float thickness)
    {
        XMVECTOR corners[8];
        for (int i = 0; i < 8; ++i)
        {
            const XMVECTOR local = XMVectorSet((i & 1) ? halfExtent.x : -halfExtent.x,
                                               (i & 2) ? halfExtent.y : -halfExtent.y,
                                               (i & 4) ? halfExtent.z : -halfExtent.z, 0.0f);
            corners[i] = XMVectorAdd(center, XMVector3TransformNormal(local, rotation));
        }
        // 1 ビットだけ違う角どうしが辺でつながる
        for (int i = 0; i < 8; ++i)
        {
            for (int bit = 1; bit < 8; bit <<= 1)
            {
                if ((i & bit) == 0)
                {
                    DrawGizmoLine(viewport, corners[i], corners[i | bit], color, thickness);
                }
            }
        }
    }

    // 球：Unity と同じく、3 つの軸の円と、カメラから見た輪郭の円を描く
    void DrawGizmoSphere(const GizmoViewport& viewport, FXMVECTOR center, FXMMATRIX rotation, float radius,
                         ImU32 color, float thickness)
    {
        const XMVECTOR axisX = rotation.r[0];
        const XMVECTOR axisY = rotation.r[1];
        const XMVECTOR axisZ = rotation.r[2];
        DrawGizmoCircle(viewport, center, axisX, axisY, radius, color, thickness);
        DrawGizmoCircle(viewport, center, axisY, axisZ, radius, color, thickness);
        DrawGizmoCircle(viewport, center, axisZ, axisX, radius, color, thickness);

        // 平行投影では視線がすべて平行なので、輪郭は球の中心を通る画面と平行な大円になる。
        if (viewport.Orthographic)
        {
            DrawGizmoCircle(viewport, center, viewport.CameraWorld.r[0], viewport.CameraWorld.r[1], radius,
                            color, thickness);
            return;
        }

        // 透視投影：カメラから球へ引いた接線が触れる円。中心はカメラ側へ r²/d ずれ、半径は r√(d²−r²)/d
        const XMVECTOR toCamera = XMVectorSubtract(viewport.CameraWorld.r[3], center);
        const float distance = XMVectorGetX(XMVector3Length(toCamera));
        if (distance <= radius * 1.001f)
        {
            return; // カメラが球の中にある
        }
        const XMVECTOR viewAxis = XMVectorScale(toCamera, 1.0f / distance);
        const XMVECTOR helper = fabsf(XMVectorGetY(viewAxis)) < 0.99f ? XMVectorSet(0, 1, 0, 0) : XMVectorSet(1, 0, 0, 0);
        const XMVECTOR silhouetteU = XMVector3Normalize(XMVector3Cross(helper, viewAxis));
        const XMVECTOR silhouetteV = XMVector3Cross(viewAxis, silhouetteU);
        const XMVECTOR silhouetteCenter = XMVectorAdd(center, XMVectorScale(viewAxis, radius * radius / distance));
        const float silhouetteRadius = radius * sqrtf(distance * distance - radius * radius) / distance;
        DrawGizmoCircle(viewport, silhouetteCenter, silhouetteU, silhouetteV, silhouetteRadius, color, thickness);
    }

    // カプセル：Y 軸方向。円柱部分の長さが height、両端に半径 radius の半球が付く
    void DrawGizmoCapsule(const GizmoViewport& viewport, FXMVECTOR center, FXMMATRIX rotation, float radius,
                          float height, ImU32 color, float thickness)
    {
        const XMVECTOR axisX = rotation.r[0];
        const XMVECTOR axisY = rotation.r[1];
        const XMVECTOR axisZ = rotation.r[2];
        const XMVECTOR top = XMVectorAdd(center, XMVectorScale(axisY, height * 0.5f));
        const XMVECTOR bottom = XMVectorSubtract(center, XMVectorScale(axisY, height * 0.5f));

        DrawGizmoCircle(viewport, top, axisX, axisZ, radius, color, thickness);
        DrawGizmoCircle(viewport, bottom, axisX, axisZ, radius, color, thickness);
        for (const XMVECTOR side : {axisX, XMVectorNegate(axisX), axisZ, XMVectorNegate(axisZ)})
        {
            const XMVECTOR offset = XMVectorScale(side, radius);
            DrawGizmoLine(viewport, XMVectorAdd(top, offset), XMVectorAdd(bottom, offset), color, thickness);
        }
        // 半球は、X-Y と Z-Y の 2 つの面で半円を描く（上は +Y 側、下は −Y 側）
        DrawGizmoArc(viewport, top, axisX, axisY, radius, 0.0f, XM_PI, color, thickness);
        DrawGizmoArc(viewport, top, axisZ, axisY, radius, 0.0f, XM_PI, color, thickness);
        DrawGizmoArc(viewport, bottom, axisX, axisY, radius, XM_PI, XM_2PI, color, thickness);
        DrawGizmoArc(viewport, bottom, axisZ, axisY, radius, XM_PI, XM_2PI, color, thickness);
    }

    ImU32 GizmoColor(const ImVec4& color, float opacity)
    {
        return ImGui::ColorConvertFloat4ToU32(ImVec4(color.x, color.y, color.z, color.w * opacity));
    }

    struct MeshColliderWireEntry
    {
        PhysicsMeshDebugCache Physics;
        int LastVisibleFrame = 0;
    };

    std::unordered_map<EntityID, MeshColliderWireEntry> meshColliderWires;

    struct ColliderSourceWire
    {
        uint64_t ModelId = 0;
        std::vector<std::vector<ColliderWire::Edge>> Edges;

        // A prefix cut can hide the entire visible part (e.g. a later material or the lower cap
        // of a dense capsule). Keep the same edge budget and cache a camera-independent sample.
        void Rebuild(PhysicsMeshSource source)
        {
            constexpr size_t kEdgeBudget = 12000;
            constexpr size_t kIntervals = kEdgeBudget / 3;
            static_assert(kIntervals > 1 && kIntervals * 3 == kEdgeBudget);
            ModelId = source.Id;
            Edges.clear();
            size_t parts = 0, triangles = 0, edgeBound = 0;
            for (const auto& mesh : source.Meshes)
            {
                if (mesh.CpuVertices.size() >= 3 && mesh.CpuIndices.size() >= 3)
                {
                    ++parts;
                    const size_t count = mesh.CpuIndices.size() / 3;
                    triangles += count;
                    // Even arbitrarily repeated triangles cannot exceed the distinct vertex pairs.
                    const size_t vertices = (std::min)(mesh.CpuVertices.size(), kEdgeBudget);
                    edgeBound += (std::min)(3 * count, vertices * (vertices - 1) / 2);
                }
            }
            if (!parts)
                return;
            Edges.resize(source.Meshes.size());
            if (edgeBound <= kEdgeBudget)
            {
                for (size_t i = 0; i < source.Meshes.size(); ++i)
                {
                    const auto& mesh = source.Meshes[i];
                    if (mesh.CpuVertices.size() >= 3)
                        Edges[i] = ColliderWire::TriangleEdges(mesh.CpuIndices, mesh.CpuVertices.size(), kEdgeBudget);
                }
                return;
            }

            // Give each part a triangle if possible. Apportion the rest by triangle count.
            // Cumulative integer quotas keep the sum exact, including models with >4000 parts.
            struct Interval
            {
                size_t Mesh, First, Count, Remaining;
            };
            std::vector<Interval> intervals;
            intervals.reserve(kIntervals);
            // A large index stream can overflow a 32-bit product even though the result fits.
            auto share = [](size_t value, size_t numerator, size_t denominator) {
                return static_cast<size_t>(static_cast<uint64_t>(value) * numerator / denominator);
            };
            size_t part = 0, extra = 0;
            for (size_t i = 0; i < source.Meshes.size(); ++i)
            {
                const auto& mesh = source.Meshes[i];
                const size_t count = mesh.CpuIndices.size() / 3;
                if (mesh.CpuVertices.size() < 3 || count == 0)
                    continue;
                ++part;
                extra += count - 1;
                const size_t end = parts >= kIntervals
                    ? 1 + share(kIntervals - 1, part - 1, parts - 1)
                    : part + share(kIntervals - parts, extra, triangles - parts);
                const size_t bins = end - intervals.size();
                Edges[i].reserve(3 * bins);
                for (size_t j = 0; j < bins; ++j)
                {
                    const size_t first = share(count, j, bins);
                    const size_t length = share(count, j + 1, bins) - first;
                    intervals.push_back({i, first, length, length});
                }
            }

            // Avoid one hash allocation per edge on a selection change. Less than half full
            // at the hard limit; compare both the part and the undirected edge after hashing.
            struct Seen
            {
                size_t Part = SIZE_MAX;
                ColliderWire::Edge Edge{};
            };
            constexpr size_t kSlots = 32768;
            static_assert(kEdgeBudget * 2 <= kSlots);
            std::vector<Seen> table(kSlots);
            size_t remaining = kEdgeBudget;
            auto addAndCheckFull = [&](size_t meshIndex, uint32_t a, uint32_t b) {
                if (a > b)
                    std::swap(a, b);
                const ColliderWire::Edge edge{a, b};
                const size_t hash = meshIndex * 0x9e3779b1u + size_t(a) * 0x85ebca77u + b;
                size_t slot = (hash ^ (hash >> 16)) % kSlots;
                while (table[slot].Part != SIZE_MAX)
                {
                    if (table[slot].Part == meshIndex && table[slot].Edge == edge)
                        return false;
                    slot = (slot + 1) % kSlots;
                }
                table[slot] = {meshIndex, edge};
                Edges[meshIndex].push_back(edge);
                return --remaining == 0;
            };

            // Take one valid triangle per interval, then fill gaps left by shared edges.
            // Rotate the start within each interval so interleaved faces do not lose one side.
            while (!intervals.empty())
            {
                for (auto& run : intervals)
                {
                    const auto& mesh = source.Meshes[run.Mesh];
                    const auto& indices = mesh.CpuIndices;
                    const size_t n = mesh.CpuVertices.size();
                    while (run.Remaining)
                    {
                        --run.Remaining;
                        const size_t offset = (run.First / run.Count + run.Remaining) % run.Count;
                        const size_t i = 3 * (run.First + offset);
                        const auto a = indices[i], b = indices[i + 1], c = indices[i + 2];
                        if (a >= n || b >= n || c >= n || a == b || b == c || c == a)
                            continue;
                        if (addAndCheckFull(run.Mesh, a, b) || addAndCheckFull(run.Mesh, b, c) ||
                            addAndCheckFull(run.Mesh, c, a))
                            return;
                        break;
                    }
                }
                std::erase_if(intervals, [](const Interval& run) { return run.Remaining == 0; });
            }
        }
    };
    ColliderSourceWire selectedColliderSourceWire;

    void DrawSelectedColliderSource(const GizmoViewport& viewport, EntityID entity,
                                    const TransformComponent& transform, float thickness)
    {
        const auto source = GetColliderMeshSource(entity);
        if (source.Meshes.empty())
            return;

        auto& cache = selectedColliderSourceWire;
        if (cache.ModelId != source.Id)
            cache.Rebuild(source);

        const XMMATRIX world = TransformMath::World(transform);
        constexpr ImU32 sourceColor = IM_COL32(80, 205, 255, 160);
        for (size_t i = 0; i < cache.Edges.size(); ++i)
        {
            const auto& mesh = source.Meshes[i];
            for (const auto& [a, b] : cache.Edges[i])
            {
                const XMVECTOR start = XMVector3TransformCoord(XMLoadFloat3(&mesh.CpuVertices[a].Position), world);
                const XMVECTOR end = XMVector3TransformCoord(XMLoadFloat3(&mesh.CpuVertices[b].Position), world);
                DrawGizmoLine(viewport, start, end, sourceColor, thickness * 1.6f);
            }
        }
    }

    void DrawMeshColliderGizmo(const GizmoViewport& viewport, EntityID entity, const PhysicsComponent& physics,
                               const TransformComponent& transform, const PhysicsColliderGeometry& geometry,
                               bool selected, ImU32 color, float thickness)
    {
        if (selected)
            DrawSelectedColliderSource(viewport, entity, transform, thickness);
        const auto* physicsSystem = SystemManager::GetSystem<PhysicsSystem>();
        if (!physicsSystem)
            return;

        auto& entry = meshColliderWires[entity];
        entry.LastVisibleFrame = ImGui::GetFrameCount();
        PhysicsTransform pose;
        physicsSystem->UpdateMeshDebugWire(entity, physics, geometry, entry.Physics, pose);
        const auto& wire = entry.Physics.Wire;
        const XMVECTOR center = XMLoadFloat3(&pose.Position);
        const XMMATRIX rotation = XMMatrixRotationQuaternion(XMLoadFloat4(&pose.Rotation));
        if (wire.BoxHalfExtent)
        {
            DrawGizmoBox(viewport, center, rotation, *wire.BoxHalfExtent, color, thickness);
            return;
        }
        auto toWorld = [&](uint32_t index) {
            return XMVectorAdd(center, XMVector3TransformNormal(XMLoadFloat3(&wire.Positions[index]), rotation));
        };
        for (const auto& [a, b] : wire.Edges)
            DrawGizmoLine(viewport, toWorld(a), toWorld(b), color, thickness);
    }

    void DrawEntityColliderGizmo(const GizmoViewport& viewport, EntityID entity, const PhysicsComponent& physics,
                                 const TransformComponent& transform, bool selected, ImU32 color, float thickness)
    {
        const PhysicsColliderGeometry geometry = ComputeColliderGeometry(physics, transform);
        const XMVECTOR center = XMLoadFloat3(&geometry.Center);
        const XMMATRIX rotation = XMMatrixRotationQuaternion(XMLoadFloat4(&geometry.Rotation));
        switch (geometry.Shape)
        {
            case PhysicsShape::Sphere:
                DrawGizmoSphere(viewport, center, rotation, geometry.Radius, color, thickness);
                break;
            case PhysicsShape::Capsule:
                DrawGizmoCapsule(viewport, center, rotation, geometry.Radius, geometry.Height, color, thickness);
                break;
            case PhysicsShape::Mesh:
                DrawMeshColliderGizmo(viewport, entity, physics, transform, geometry, selected, color, thickness);
                break;
            case PhysicsShape::Box:
            default:
                DrawGizmoBox(viewport, center, rotation, geometry.HalfExtent, color, thickness);
                break;
        }
    }

    // 再生中の接触点：点に小さな菱形の印、点から法線の向きへ線を描く
    void DrawContactGizmos(const GizmoViewport& viewport, ImU32 color, float thickness)
    {
        const PhysicsSystem* physics = SystemManager::GetSystem<PhysicsSystem>();
        if (!physics)
        {
            return;
        }
        constexpr float kNormalLength = 0.3f; // m
        const float markerRadius = 4.0f * EditorPreferences::Get().UiScale;
        for (const auto& [key, contact] : physics->GetTouchingPairs())
        {
            const XMVECTOR point = XMLoadFloat3(&contact.Point);
            DrawGizmoLine(viewport, point, XMVectorAdd(point, XMVectorScale(XMLoadFloat3(&contact.Normal), kNormalLength)),
                          color, thickness);
            const XMVECTOR clip = XMVector4Transform(XMVectorSetW(point, 1.0f), viewport.ViewProjection);
            const float w = XMVectorGetW(clip);
            if (w <= 1e-6f)
            {
                continue; // カメラの後ろ
            }
            const ImVec2 screen(viewport.Origin.x + (XMVectorGetX(clip) / w * 0.5f + 0.5f) * viewport.Size.x,
                                viewport.Origin.y + (0.5f - XMVectorGetY(clip) / w * 0.5f) * viewport.Size.y);
            viewport.Draw->AddQuadFilled(ImVec2(screen.x, screen.y - markerRadius), ImVec2(screen.x + markerRadius, screen.y),
                                         ImVec2(screen.x, screen.y + markerRadius), ImVec2(screen.x - markerRadius, screen.y),
                                         color);
        }
    }

    void DrawPhysicsGizmos(ImDrawList* draw, ImVec2 origin, ImVec2 size, EntityID selected, bool gameView)
    {
        const auto& prefs = EditorPreferences::Get();
        const auto& gizmos = prefs.Gizmos;
        const bool playing = ProjectManager::IsPlaying();
        const int frame = ImGui::GetFrameCount();
        std::erase_if(meshColliderWires, [frame](const auto& item) {
            return frame - item.second.LastVisibleFrame > 2;
        });
        if (!draw || size.x <= 0.0f || size.y <= 0.0f || !gizmos.Enabled || (gameView && !gizmos.ShowInGameView) ||
            (playing && !gizmos.ShowInPlayMode))
        {
            return;
        }

        GizmoViewport viewport{};
        viewport.Draw = draw;
        viewport.Origin = origin;
        viewport.Size = size;
        XMMATRIX view, projection;
        if (!TryGetSceneOverlayMatrices(view, projection))
        {
            return;
        }
        viewport.ViewProjection = view * projection;
        XMVECTOR determinant{};
        viewport.CameraWorld = XMMatrixInverse(&determinant, view);
        XMFLOAT4X4 projectionMatrix{};
        XMStoreFloat4x4(&projectionMatrix, projection);
        viewport.Orthographic = SceneDepth::IsOrthographic(projectionMatrix);
        const float thickness = gizmos.LineThickness * prefs.UiScale;

        draw->PushClipRect(origin, {origin.x + size.x, origin.y + size.y}, true);
        if (gizmos.Colliders != EditorPreferences::ColliderGizmoMode::Off)
        {
            ComponentManager::ForEach<PhysicsComponent, TransformComponent>(
                [&](EntityID entity, PhysicsComponent& physics, TransformComponent& transform) {
                    // コライダーが実際に作られるもの（物理を使い、PMX ボーン物理ではない）だけを描く
                    if (!physics.UsePhysics || physics.UsePhysicsBone || EditorVisibility::IsHiddenByUser(entity))
                    {
                        return;
                    }
                    const bool isSelected = entity == selected;
                    if (!isSelected && gizmos.Colliders == EditorPreferences::ColliderGizmoMode::Selected)
                    {
                        return;
                    }
                    const ImVec4& baseColor = physics.IsTrigger ? gizmos.TriggerColor : gizmos.ColliderColor;
                    const float opacity = isSelected ? 1.0f : gizmos.UnselectedOpacity;
                    DrawEntityColliderGizmo(viewport, entity, physics, transform, isSelected,
                                            GizmoColor(baseColor, opacity), thickness);
                });
        }
        if (playing && gizmos.ShowContacts)
        {
            DrawContactGizmos(viewport, GizmoColor(gizmos.ContactColor, 1.0f), thickness);
        }
        draw->PopClipRect();
    }

    struct PrimitiveCreationState
    {
        EntityID Entity = g_kINVALID_ENTITY;
        ObjectType Type = ObjectType::NONE;
        PrimitiveSettings Settings;
        bool Open = false;
        bool FocusRequested = false;
        bool PendingUpdate = false;
    };

    PrimitiveCreationState primitiveCreation;

    struct OutlinerTypeInfo
    {
        const char* Icon;
        const char* Type;
        ImU32 Color;
    };

    OutlinerTypeInfo ClassifyOutlinerEntity(EntityID entity)
    {
        if (ComponentManager::HasComponent<SunComponent>(entity))
        {
            return {"☀", "Sun", IM_COL32(255, 196, 64, 255)};
        }
        if (ComponentManager::HasComponent<LightComponent>(entity))
        {
            return {"✦", "Light", IM_COL32(255, 220, 110, 255)};
        }
        if (ComponentManager::HasComponent<CameraComponent>(entity))
        {
            return {"◉", "Camera", IM_COL32(186, 150, 255, 255)};
        }
        if (ComponentManager::HasComponent<AnimationModelComponent>(entity))
        {
            return {"◆", "Skeletal", IM_COL32(255, 150, 80, 255)};
        }
        if (ComponentManager::HasComponent<StaticModelComponent>(entity))
        {
            return {"◆", "StaticMesh", IM_COL32(90, 200, 250, 255)};
        }
        if (ComponentManager::HasComponent<ProceduralTerrainComponent>(entity))
        {
            return {"▲", "Terrain", IM_COL32(120, 210, 120, 255)};
        }
        if (ComponentManager::HasComponent<MeshComponent>(entity))
        {
            return {"■", "Mesh", IM_COL32(110, 190, 235, 255)};
        }
        if (ComponentManager::HasComponent<NiagaraComponent>(entity))
        {
            return {"*", "Niagara", IM_COL32(230, 170, 100, 255)};
        }
        if (ComponentManager::HasComponent<TimelineComponent>(entity))
        {
            return {"◷", "Timeline", IM_COL32(230, 140, 200, 255)};
        }
        if (ComponentManager::HasComponent<ScriptComponent>(entity))
        {
            return {"<>", "UNA Script", IM_COL32(130, 220, 175, 255)};
        }
        return {"○", "Empty", IM_COL32(150, 150, 150, 255)};
    }
}

void ImGuiManager::DrawSceneViewWindow()
{
    const bool previousHovered = m_IsSceneViewHovered;
    const auto previousPosition = m_SceneViewPos;
    const auto previousSize = m_SceneViewSize;
    ImGui::SetNextWindowSize(ImVec2(860.0f, 520.0f), ImGuiCond_FirstUseEver);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(4.0f, 4.0f));
    // 修正：ギズモの上で左ドラッグすると、ImGui がウィンドウ本体のドラッグ（ウィンドウ移動 / ドック解除）を
    // 開始してギズモ操作と競合していた。前フレームでギズモにカーソルが乗っていた / 操作中ならウィンドウ移動を止める。
    static bool gizmoHotLastFrame = false;
    // UE 操作の左ドラッグ（前後移動・旋回 / 矩形選択）でもウィンドウが動かないようにする
    const ImGuiWindowFlags sceneFlags = gizmoHotLastFrame || ImGuizmo::IsUsingAny() || previousHovered ||
                                                EditorSceneNavigation::LeftDrag().Active
                                            ? ImGuiWindowFlags_NoMove
                                            : 0;
    const bool expanded = EditorWindowRegistry::BeginEditorWindow("シーンビュー", &m_ShowSceneViewWindow, sceneFlags);
    ImGui::PopStyleVar();
    if (!expanded)
    {
        ImGui::End();
        return;
    }

    // ビューポートヘッダーは UE と同じく画像の上に重ねて描く（後述）。画像は領域いっぱいに使う
    static float toolbarHeight = 0.0f; // 前フレームのツールバーの高さ（統計・ナビギズモを下へずらす）
    static bool toolbarHoveredLastFrame = false;

    const auto& preferences = EditorPreferences::Get();
    const bool sceneFocused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
    m_SceneViewFocused = sceneFocused;
    if (sceneFocused && !ImGui::GetIO().WantTextInput && !ImGui::IsAnyItemActive() && !ImGuizmo::IsUsingAny() &&
        ImGui::IsKeyPressed(ImGuiKey_Delete, false))
    {
        DeleteSelectedEntity();
    }
    ImVec2 available = ImGui::GetContentRegionAvail();
    // ステータスバーを表示している場合、操作ヒントはそちらに出すので画面を広く使う
    const bool showHintLine = !preferences.ShowStatusBar;
    if (showHintLine)
    {
        available.y -= ImGui::GetTextLineHeightWithSpacing() + ImGui::GetStyle().ItemSpacing.y;
    }
    const float sceneAspect = GraphicsDevice::GetSceneAspectRatio();
    if (available.x <= 1.0f || available.y <= 1.0f)
    {
        ImGui::End();
        return;
    }

    ImVec2 imageSize = available;
    if (sceneAspect > 0.001f)
    {
        const float availableAspect = available.x / available.y;
        if (availableAspect > sceneAspect)
        {
            imageSize.x = available.y * sceneAspect;
        }
        else
        {
            imageSize.y = available.x / sceneAspect;
        }
    }

    const ImVec2 imageCursor = ImGui::GetCursorPos();
    ImGui::SetCursorPos(
        ImVec2(imageCursor.x + (available.x - imageSize.x) * 0.5f, imageCursor.y + (available.y - imageSize.y) * 0.5f));
    const ImVec2 cursor = ImGui::GetCursorScreenPos();
    m_SceneViewPos = cursor;
    m_SceneViewSize = imageSize;

    D3D12_GPU_DESCRIPTOR_HANDLE handle = RenderTargets::GetEditorSceneSrvHandle();
    // 修正：ImTextureData* へのキャストは ImGui 1.92 で管理テクスチャとして扱われ、GPU ハンドルを
    // CPU ポインタとして参照してしまう。ほかの箇所と同じく ImTextureID で渡す。
    // #2 表示モード：Lit 以外は G-Buffer をそのまま表示する（ディファードのときだけ。ほかは Lit）
    {
        using EditorPreferences::ViewMode;
        const ViewMode viewMode = RenderConfiguration::GetRenderMode() == RenderMode::DEFERRED
                                      ? preferences.ViewportViewMode
                                      : ViewMode::Lit;
        GBufferType gbuffer = GBufferType::BASE_COLOR;
        bool alpha = false;
        switch (viewMode)
        {
            case ViewMode::Unlit:
                gbuffer = GBufferType::BASE_COLOR;
                break;
            case ViewMode::Normal:
                gbuffer = GBufferType::NORMAL;
                break;
            case ViewMode::Depth:
                gbuffer = GBufferType::DEPTH;
                break;
            case ViewMode::Material:
                gbuffer = GBufferType::MATERIAL;
                break;
            case ViewMode::Emission:
                gbuffer = GBufferType::EMISSION_AO;
                break;
            case ViewMode::AO:
                gbuffer = GBufferType::EMISSION_AO;
                alpha = true;
                break;
            case ViewMode::Velocity:
                gbuffer = GBufferType::VELOCITY;
                break;
            default:
                break;
        }
        const auto gbufferHandle =
            viewMode == ViewMode::Lit ? D3D12_GPU_DESCRIPTOR_HANDLE{} : RenderTargets::GetGBufferSrvHandle(gbuffer);
        if (viewMode != ViewMode::Lit && gbufferHandle.ptr && GBufferPreview::Pipeline.Get() != nullptr)
        {
            GBufferPreview::Image(gbufferHandle, imageSize, alpha ? UINT(GBufferType::COUNT) : UINT(gbuffer));
        }
        else
        {
            ImGui::Image(static_cast<ImTextureID>(handle.ptr), imageSize);
        }
    }
    const bool thisHovered = ImGui::IsItemHovered();
    m_IsSceneViewHovered = thisHovered;
    const bool gameView = EditorSceneNavigation::GameView();
    // ドロップ先はどちらも Image（直前のアイテム）。後続の InvisibleButton より前に処理する
    DrawMaterialDropTarget();
    static const bool validateDrag = [] {
        char active[8]{};
        return GetEnvironmentVariableA("DX12_EDITOR_ASSET_DRAG_TEST", active, sizeof(active)) && atoi(active) == 1;
    }();
    XMMATRIX dragView, dragProjection;
    if ((ImGui::GetDragDropPayload() || validateDrag) && TryGetSceneOverlayMatrices(dragView, dragProjection))
    {
        const auto viewProjection = dragView * dragProjection;
        AcceptSceneAssetDrop(&viewProjection);
        if (validateDrag && !ImGui::GetDragDropPayload())
        {
            ValidateSceneModelDrag(viewProjection);
        }
    }
    else
    {
        AcceptSceneAssetDrop(nullptr);
    }

    ImDrawList* drawList = ImGui::GetWindowDrawList();
    if (!gameView)
    {
        VirtualGeometryDebug::DrawViewport(drawList, cursor, imageSize, m_SelectedEntity);
        NiagaraScene::DrawBoundsGrid(drawList, cursor, imageSize, m_SelectedEntity);
        DrawGasVolumeBounds(drawList, cursor, imageSize, m_SelectedEntity);
    }
    // コライダーと接触点のギズモ（ゲームビューでは設定でオンのときだけ）
    DrawPhysicsGizmos(drawList, cursor, imageSize, m_SelectedEntity, gameView);
    ImGuizmo::SetID(static_cast<int>(ImGui::GetID("SceneTransformGizmo")));
    DrawTransformGizmo();
    // 修正：ホバー判定を Image に限定しない（ギズモの軸が画像の端からはみ出しても掴めるように）
    const bool gizmoHot = ImGuizmo::IsUsing() || ImGuizmo::IsOver();
    // ツールバーの上でドラッグしてもウィンドウが動かないようにする
    gizmoHotLastFrame = gizmoHot || toolbarHoveredLastFrame;
    m_SceneGizmoCapturesMouse |= gizmoHot;
    if (preferences.ShowViewportStats && !gameView)
    {
        EditorSceneNavigation::DrawOverlay(drawList, ImVec2(cursor.x, cursor.y + toolbarHeight),
                                           ImVec2(imageSize.x, (std::max)(1.0f, imageSize.y - toolbarHeight)));
    }
    // 右上のナビゲーションギズモ（軸クリックで視点切り替え / ドラッグでオービット）。ツールバーの下に置く
    if (!gameView)
    {
        m_SceneGizmoCapturesMouse |= EditorShell::DrawNavigationGizmo(
            drawList, ImVec2(cursor.x, cursor.y + toolbarHeight),
            ImVec2(imageSize.x, (std::max)(1.0f, imageSize.y - toolbarHeight)));
        // ピン留めしたプロパティ（独自 QOL）。ビューポート右下に小さく重ねる
        m_SceneGizmoCapturesMouse |= EditorQol::DrawViewportPinnedPanel(cursor, imageSize);
    }

    // #3 左下の XYZ 軸（UE と同じ。カメラの向きに合わせて回る）
    if (preferences.ShowViewportAxis && !gameView)
    {
        XMMATRIX view, projection;
        Camera::GetCameraMatrices(Camera::GetCameraEntity(), view, projection);
        const float scale = preferences.UiScale;
        const float length = 18.0f * scale;
        const ImVec2 origin(cursor.x + 14.0f * scale + length, cursor.y + imageSize.y - 14.0f * scale - length);
        struct AxisLine
        {
            int Axis;
            float X, Y, Depth;
        };
        AxisLine axes[3];
        for (int axis = 0; axis < 3; ++axis)
        {
            const XMVECTOR direction = XMVector3TransformNormal(
                XMVectorSet(axis == 0 ? 1.0f : 0.0f, axis == 1 ? 1.0f : 0.0f, axis == 2 ? 1.0f : 0.0f, 0.0f), view);
            axes[axis] = {axis, XMVectorGetX(direction), -XMVectorGetY(direction), XMVectorGetZ(direction)};
        }
        // 奥の軸から描く
        std::sort(std::begin(axes), std::end(axes), [](const AxisLine& a, const AxisLine& b) { return a.Depth > b.Depth; });
        static const char* const kAxisLabels[] = {"X", "Y", "Z"};
        for (const auto& axis : axes)
        {
            const ImVec2 tip(origin.x + axis.X * length, origin.y + axis.Y * length);
            const ImU32 color = EditorPreferences::AxisColor(axis.Axis, axis.Depth > 0.0f ? 0.55f : 1.0f);
            drawList->AddLine(origin, tip, color, 2.0f * scale);
            const ImVec2 labelSize = ImGui::CalcTextSize(kAxisLabels[axis.Axis]);
            drawList->AddText(ImVec2(tip.x + axis.X * 6.0f * scale - labelSize.x * 0.5f,
                                     tip.y + axis.Y * 6.0f * scale - labelSize.y * 0.5f),
                              color, kAxisLabels[axis.Axis]);
        }
    }

    // ---- UE 風：ビューの中に重ねるツールバー（変形ツール・座標系・スナップ・表示・追加）
    //  子ウィンドウにすると、ツールバーの上ではシーンの Image がホバーされず、
    //  クリックが選択 / カメラ操作 / ギズモに渡らない。背景は透過してシーンが透けて見える
    {
        const float pad = 6.0f * preferences.UiScale;
        ImGui::SetCursorScreenPos(ImVec2(cursor.x + pad, cursor.y + pad));
        ImGui::PushStyleColor(ImGuiCol_Button, EditorPreferences::OverlayBg());
        ImGui::PushStyleColor(ImGuiCol_FrameBg, EditorPreferences::OverlayBg());
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4.0f * preferences.UiScale);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
        if (ImGui::BeginChild("##ViewportOverlayToolbar", ImVec2((std::max)(1.0f, imageSize.x - pad * 2.0f), 0.0f),
                              ImGuiChildFlags_AutoResizeY,
                              ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar |
                                  ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoSavedSettings))
        {
            EditorShell::DrawViewportHeader();
        }
        toolbarHeight = ImGui::GetWindowHeight() + pad;
        // 子ウィンドウの矩形（IsItemHovered は ChildWindows フラグを受け付けないため、矩形で判定する）
        const ImVec2 toolbarMin = ImGui::GetWindowPos();
        const ImVec2 toolbarMax(toolbarMin.x + ImGui::GetWindowWidth(), toolbarMin.y + ImGui::GetWindowHeight());
        ImGui::EndChild();
        // ツールバーの帯の上ではシーンの選択 / カメラ操作 / ギズモを止める
        toolbarHoveredLastFrame =
            ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows | ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) &&
            ImGui::IsMouseHoveringRect(toolbarMin, toolbarMax, false);
        ImGui::PopStyleVar(2);
        ImGui::PopStyleColor(2);
        m_SceneGizmoCapturesMouse |= toolbarHoveredLastFrame;
    }

    // 再生中は UE と同じくビューポートの枠をハイライトする
    if (ProjectManager::IsPlaying())
    {
        const ImVec4 color = ProjectManager::IsPaused() ? EditorPreferences::Warning() : EditorPreferences::Success();
        drawList->AddRect(cursor, ImVec2(cursor.x + imageSize.x, cursor.y + imageSize.y), ImGui::GetColorU32(color),
                          0.0f, 0, 2.0f * preferences.UiScale);
        // 実行モードの表示（下端中央）。Simulate / Eject 中はエディターカメラで操作できることを示す
        const char* mode = ProjectManager::IsSimulating() ? "シミュレート中  ・  Esc: 停止  ・  K: 選択の変更を保持"
                           : ProjectManager::IsEjected()  ? "Eject 中（F8 でプレイヤーへ戻る）  ・  K: 選択の変更を保持"
                                                          : "プレイ中  ・  F8: Eject  ・  Esc: 停止";
        const ImVec2 textSize = ImGui::CalcTextSize(mode);
        const float pad = 6.0f * preferences.UiScale;
        const ImVec2 boxMin(cursor.x + (imageSize.x - textSize.x) * 0.5f - pad,
                            cursor.y + imageSize.y - textSize.y - pad * 3.0f);
        const ImVec2 boxMax(boxMin.x + textSize.x + pad * 2.0f, boxMin.y + textSize.y + pad);
        drawList->AddRectFilled(boxMin, boxMax, ImGui::GetColorU32(EditorPreferences::OverlayBg()), 4.0f);
        drawList->AddText(ImVec2(boxMin.x + pad, boxMin.y + pad * 0.5f), ImGui::GetColorU32(color), mode);
    }
    if (gameView)
    {
        const char* label = "ゲームビュー (G)";
        const ImVec2 size = ImGui::CalcTextSize(label);
        drawList->AddText(ImVec2(cursor.x + imageSize.x - size.x - 10.0f, cursor.y + imageSize.y - size.y - 8.0f),
                          ImGui::GetColorU32(EditorPreferences::TextDim()), label);
    }

    if (showHintLine)
    {
        ImGui::SetCursorPos(ImVec2(imageCursor.x, imageCursor.y + available.y + ImGui::GetStyle().ItemSpacing.y));
        ImGui::TextDisabled("クリック: 選択 / 左ドラッグ: 前後・旋回 / 右ドラッグ+WASD: 飛行 / 左右・中ドラッグ: パン / "
                            "Alt+左: 回転 / Ctrl+Alt+左: 矩形選択 / F: フォーカス / G: ゲームビュー");
    }
    else
    {
        // 画像の下にカーソルを動かした状態で End しないよう、境界を確定させる空アイテムを置く
        ImGui::SetCursorPos(ImVec2(imageCursor.x, imageCursor.y + available.y));
        ImGui::Dummy(ImVec2(0.0f, 0.0f));
    }
    if (!thisHovered && previousHovered)
    {
        m_SceneViewPos = previousPosition;
        m_SceneViewSize = previousSize;
    }
    m_IsSceneViewHovered = thisHovered || previousHovered;
    ImGui::End();
}

void ImGuiManager::UpdateSceneNavigation()
{
    EditorSceneNavigation::Update(m_IsSceneViewHovered, m_SelectedEntity, m_SceneGizmoCapturesMouse);
}

void ImGuiManager::DrawTransformGizmo()
{
    if (m_GizmoOperation == 3 || EditorSceneNavigation::GameView() || EditorSceneNavigation::IsLeftNavigating())
    {
        return; // ハンドツール：ギズモを出さない（行列の取得・計算もしない）
    }
    if (m_SelectedEntity == g_kINVALID_ENTITY || !Registry::IsAlive(m_SelectedEntity) ||
        !ComponentManager::HasComponent<TransformComponent>(m_SelectedEntity) ||
        EditorVisibility::IsLocked(m_SelectedEntity)) // #5 ロック中はギズモを出さない
    {
        return;
    }

    XMMATRIX view;
    XMMATRIX proj;
    if (!TryGetSceneOverlayMatrices(view, proj))
    {
        return;
    }

    XMFLOAT4X4 viewMatrix{};
    XMFLOAT4X4 projectionMatrix{};
    XMStoreFloat4x4(&viewMatrix, view);
    XMStoreFloat4x4(&projectionMatrix, proj);

    auto& transform = ComponentManager::GetComponentUnchecked<TransformComponent>(m_SelectedEntity);
    const TransformComponent beforeTransform = transform;

    XMFLOAT4X4 modelMatrix{};
    XMStoreFloat4x4(&modelMatrix, BuildWorldMatrix(transform));

    const ImGuizmo::OPERATION operation = GetGizmoOperationFromIndex(m_GizmoOperation);
    // スケールは常にローカル。それ以外は X キーで切り替えたモードに従う（Unityと同じ）。
    const ImGuizmo::MODE mode = (m_GizmoLocalSpace || operation == ImGuizmo::SCALE) ? ImGuizmo::LOCAL : ImGuizmo::WORLD;

    ImGuizmo::SetDrawlist(ImGui::GetWindowDrawList());
    ImGuizmo::SetOrthographic(SceneDepth::IsOrthographic(projectionMatrix));
    ImGuizmo::SetRect(m_SceneViewPos.x, m_SceneViewPos.y, m_SceneViewSize.x, m_SceneViewSize.y);

    // パイメニュー表示中はギズモに入力を渡さない。
    // 修正：以前は毎フレーム Enable(false/true) を呼んでいた。ImGuizmo の Enable(false) は操作中の状態
    // （mbUsing）を破棄するため、状態が変わったときだけ呼ぶ。
    static bool gizmoEnabled = true;
    const bool enableGizmo = !EditorShell::IsPieOpen();
    if (enableGizmo != gizmoEnabled)
    {
        ImGuizmo::Enable(enableGizmo);
        gizmoEnabled = enableGizmo;
    }
    // スナップは設定値（Ctrl で反転）
    const float* snap = EditorShell::GizmoSnap(m_GizmoOperation);
    const bool manipulated =
        ImGuizmo::Manipulate(&viewMatrix._11, &projectionMatrix._11, operation, mode, &modelMatrix._11, nullptr, snap);
    // Alt を押しながらギズモをドラッグし始めたら、複製して複製側を動かす（UE と同じ）
    const bool usingGizmo = ImGuizmo::IsUsing();
    if (usingGizmo && !m_GizmoWasUsing && ImGui::GetIO().KeyAlt && !ProjectManager::IsPlaying())
    {
        DuplicateSelectionForGizmoDrag();
    }
    m_GizmoWasUsing = usingGizmo;
    if (!manipulated)
    {
        return;
    }

    // Reject an invalid gizmo result before it can corrupt the entity or its undo history.
    for (int row = 0; row < 4; ++row)
    {
        for (int column = 0; column < 4; ++column)
        {
            if (!std::isfinite(modelMatrix.m[row][column]))
            {
                return;
            }
        }
    }

    float translation[3]{};
    float rotationDeg[3]{};
    float scale[3]{};
    ImGuizmo::DecomposeMatrixToComponents(&modelMatrix._11, translation, rotationDeg, scale);

    for (int axis = 0; axis < 3; ++axis)
    {
        if (!std::isfinite(translation[axis]) || !std::isfinite(rotationDeg[axis]) || !std::isfinite(scale[axis]))
        {
            return;
        }
    }

    TransformComponent after = beforeTransform;
    after.Position = {translation[0], translation[1], translation[2]};
    after.Rotation = {rotationDeg[0] * kDegToRad, rotationDeg[1] * kDegToRad, rotationDeg[2] * kDegToRad};
    after.Scale = ClampScale(scale, false);
    ApplySelectionTransform(beforeTransform, after);
}

EntityID ImGuiManager::CreatePrimitiveEntity(const char* name, ObjectType type)
{
    auto entity =
        World::CreateEntity().Add<TransformComponent>().Add<MeshComponent>().Add<MaterialComponent>().Add<NameComponent>();
    entity.SetName(name);
    auto& material = entity.Get<MaterialComponent>();
    material.Metallic = 0.0f;
    material.Roughness = 0.5f;
    material.Fresnel = 0.04f;
    material.ShaderClassMode = MaterialMode::Manual;
    material.ShaderClass = ShaderClass::PBR;
    material.UseTexture = false;
    VertexResource resource{};
    resource.entityid = entity.GetID();
    resource.color = Color::WHITE;
    resource.objectType = type;
    PrimitiveSettings settings;
    if (type == ObjectType::CAPSULE)
    {
        settings.Rings = 8;
    }
    PrimitiveGeometry::CreateObjectVertex(resource, settings);
    if (!entity.Get<MeshComponent>().VertexBuffer)
    {
        AddLog("シェイプ作成失敗: %s", name);
        World::DestroyEntity(entity);
        return g_kINVALID_ENTITY;
    }
    SelectEntity(entity.GetID());
    primitiveCreation = {};
    primitiveCreation.Entity = m_SelectedEntity;
    primitiveCreation.Type = type;
    primitiveCreation.Settings = settings;
    primitiveCreation.Open = true;
    primitiveCreation.FocusRequested = true;
    AddLog("シェイプ追加: %s #%u", name, m_SelectedEntity);
    return m_SelectedEntity;
}

EntityID ImGuiManager::CreateEmptyEntity()
{
    auto group = World::CreateEntity().Add<TransformComponent>().Add<NameComponent>();
    group.SetName("GameObject");
    EntitySnapshot missing{};
    missing.Entity = group.GetID();
    PushUndoSnapshot(missing);
    return group.GetID();
}

EntityID ImGuiManager::CreateGameCameraEntity()
{
    int cameraNumber = 1;
    for (EntityID candidate : World::GetView<CameraComponent>())
    {
        if (ComponentManager::GetComponentUnchecked<CameraComponent>(candidate).IsGameCamera)
        {
            ++cameraNumber;
        }
    }
    const EntityID camera =
        Camera::CreateGameCamera("GameCamera " + to_string(cameraNumber), {5.0f, 4.0f, -10.0f}, {0.0f, 3.0f, 0.0f},
                                 XM_PIDIV4, Camera::GetGameCameraEntity() == g_kINVALID_ENTITY);
    AddLog("GameCamera追加: #%u", camera);
    return camera;
}

void ImGuiManager::DrawPrimitiveSettingsWindow()
{
    auto& state = primitiveCreation;
    if (!state.Open)
    {
        return;
    }
    if (m_SelectedEntity != state.Entity || !Registry::IsAlive(state.Entity) ||
        !ComponentManager::HasComponent<MeshComponent>(state.Entity))
    {
        state = {};
        return;
    }
    ImGui::SetNextWindowSize(ImVec2(310.0f, 0.0f), ImGuiCond_Appearing);
    if (state.FocusRequested)
    {
        ImGui::SetNextWindowFocus();
        state.FocusRequested = false;
    }
    if (ImGui::Begin("シェイプ作成設定", &state.Open, ImGuiWindowFlags_AlwaysAutoResize))
    {
        ImGui::TextUnformatted(GetEntityDisplayName(state.Entity));
        ImGui::Separator();
        auto& settings = state.Settings;
        const bool rectangular =
            state.Type == ObjectType::CUBE || state.Type == ObjectType::QUAD || state.Type == ObjectType::PLANE;
        bool changed = false;
        if (rectangular || state.Type == ObjectType::TRIANGLE || state.Type == ObjectType::TETRAHEDRON ||
            state.Type == ObjectType::TRIANGULAR_PRISM)
        {
            changed |=
                ImGui::SliderInt("面の分割数", &settings.FaceDivisions, 1, 16, "%d", ImGuiSliderFlags_AlwaysClamp);
        }
        if (rectangular)
        {
            changed |=
                ImGui::DragFloat("幅", &settings.Width, 0.01f, 0.001f, 1000.0f, "%.3f", ImGuiSliderFlags_AlwaysClamp);
        }
        else
        {
            changed |= ImGui::DragFloat("半径", &settings.Radius, 0.01f, 0.001f, 1000.0f, "%.3f",
                                        ImGuiSliderFlags_AlwaysClamp);
        }
        if (state.Type != ObjectType::CIRCLE && state.Type != ObjectType::TRIANGLE &&
            state.Type != ObjectType::SPHERE && state.Type != ObjectType::PLANE)
        {
            changed |= ImGui::DragFloat(state.Type == ObjectType::CAPSULE ? "円柱部分の高さ" : "高さ", &settings.Height,
                                        0.01f, 0.001f, 1000.0f, "%.3f", ImGuiSliderFlags_AlwaysClamp);
        }
        if (state.Type == ObjectType::CUBE || state.Type == ObjectType::PLANE)
        {
            changed |= ImGui::DragFloat("奥行き", &settings.Depth, 0.01f, 0.001f, 1000.0f, "%.3f",
                                        ImGuiSliderFlags_AlwaysClamp);
        }
        if (state.Type == ObjectType::CIRCLE || state.Type == ObjectType::SPHERE || state.Type == ObjectType::CAPSULE ||
            state.Type == ObjectType::CYLINDER || state.Type == ObjectType::CONE)
        {
            changed |=
                ImGui::SliderInt("周方向の分割数", &settings.Segments, 3, 128, "%d", ImGuiSliderFlags_AlwaysClamp);
        }
        if (state.Type == ObjectType::SPHERE || state.Type == ObjectType::CAPSULE)
        {
            changed |= ImGui::SliderInt(state.Type == ObjectType::CAPSULE ? "半球の分割数" : "縦方向の分割数",
                                        &settings.Rings, 2, 64, "%d", ImGuiSliderFlags_AlwaysClamp);
        }
        state.PendingUpdate |= changed;
        if (ImGui::Button("完了"))
        {
            state.Open = false;
        }
    }
    ImGui::End();
    if (state.PendingUpdate && !ImGui::IsAnyItemActive())
    {
        VertexResource resource{};
        resource.entityid = state.Entity;
        resource.objectType = state.Type;
        resource.color = Color::WHITE;
        PrimitiveGeometry::CreateObjectVertex(resource, state.Settings);
        state.PendingUpdate = false;
    }
}

// 「新しいフォルダー」「新しいフォルダー 2」…で重ならない名前を作る（parent が空ならルート）
static string MakeUniqueFolderName(const vector<string>& existing, const string& parent)
{
    const string prefix = parent.empty() ? string() : parent + "/";
    for (int index = 1;; ++index)
    {
        const string name = prefix + (index == 1 ? string("新しいフォルダー") : "新しいフォルダー " + to_string(index));
        if (find(existing.begin(), existing.end(), name) == existing.end())
        {
            return name;
        }
    }
}

static std::bitset<g_kMAX_ENTITIES> OutlinerSelectionMask(const vector<EntityID>& selection)
{
    std::bitset<g_kMAX_ENTITIES> mask;
    for (EntityID entity : selection)
    {
        if (entity < g_kMAX_ENTITIES)
        {
            mask.set(entity);
        }
    }
    return mask;
}

void ImGuiManager::DrawHierarchyWindow()
{
    SyncEntitySelection();
    ImGui::SetNextWindowPos(ImVec2(8.0f, 32.0f), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(260.0f, 420.0f), ImGuiCond_FirstUseEver);
    if (!EditorWindowRegistry::BeginEditorWindow("ヒエラルキー", &m_ShowHierarchyWindow))
    {
        ImGui::End();
        return;
    }

    // ---- 見出し：シーン名（未保存の変更があれば「*」）……… [＋ 追加]
    //  作成メニューはメインメニュー「作成」・ツールバー「追加」と同じ中身にする（場所によって作れる物が変わらない）
    {
        const string sceneLabel = GetSceneDisplayName() + (IsSceneDirty() ? "*" : "");
        const string addLabel = EditorIcons::Label(EditorIcons::Add(), "追加");
        const float addWidth = ImGui::CalcTextSize(addLabel.c_str()).x + ImGui::GetStyle().FramePadding.x * 2.0f;
        ImGui::AlignTextToFramePadding();
        ImGui::PushStyleColor(ImGuiCol_Text, EditorPreferences::TextColor());
        ImGui::TextUnformatted(sceneLabel.c_str());
        ImGui::PopStyleColor();
        if (ImGui::IsItemHovered())
        {
            ImGui::SetTooltip("%s\n右クリック: シーンの保存・読み込み",
                              m_ScenePath.empty() ? "未保存のシーン（Ctrl+S で保存）"
                                                  : m_ScenePath.generic_string().c_str());
        }
        if (ImGui::BeginPopupContextItem("SceneHeaderMenu"))
        {
            DrawSceneFileMenu();
            ImGui::EndPopup();
        }
        ImGui::SameLine();
        const float addX = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - addWidth;
        ImGui::SetCursorPosX((std::max)(ImGui::GetCursorPosX(), addX));
        if (ImGui::Button((addLabel + "##HierarchyCreate").c_str()))
        {
            ImGui::OpenPopup("HierarchyCreatePopup");
        }
        ImGui::SetItemTooltip("オブジェクトを追加（ビューポート上では Shift+A）");
        if (ImGui::BeginPopup("HierarchyCreatePopup"))
        {
            EditorShell::DrawAddMenuItems();
            ImGui::EndPopup();
        }
    }

    const bool hierarchyFocused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
    if (hierarchyFocused && !ImGui::GetIO().WantTextInput && !ImGui::IsAnyItemActive() &&
        m_RenamingEntity == g_kINVALID_ENTITY && ImGui::IsKeyPressed(ImGuiKey_Delete, false))
    {
        DeleteSelectedEntity();
    }

    static ImGuiTextFilter entityFilter;
    // #5 種類で絞り込み（UE のアウトライナーのフィルター）
    static int typeFilter = 0;
    static const char* const kOutlinerTypes[] = {"すべて", "StaticMesh", "Skeletal", "Mesh",    "Light",
                                                 "Sun",    "Camera",     "Terrain",  "Timeline", "Empty",
                                                 "Niagara", "UNA Script"};
    {
        const float comboWidth = 110.0f * EditorPreferences::Get().UiScale;
        ImGui::BeginChild("EntitySearchArea",
                          ImVec2((std::max)(60.0f, ImGui::GetContentRegionAvail().x - comboWidth -
                                                       ImGui::GetStyle().ItemSpacing.x),
                                 ImGui::GetFrameHeight()),
                          false, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoBackground);
        DrawSearchField("EntitySearch", "名前で検索...", entityFilter);
        ImGui::EndChild();
        ImGui::SameLine();
        ImGui::SetNextItemWidth(comboWidth);
        ImGui::Combo("##OutlinerTypeFilter", &typeFilter, kOutlinerTypes, IM_ARRAYSIZE(kOutlinerTypes));
        ImGui::SetItemTooltip("種類で絞り込み");
    }
    const bool typeFilterActive = typeFilter > 0;
    const bool anyFilterActive = entityFilter.IsActive() || typeFilterActive;
    ImGui::Separator();
    int totalCount = 0;
    int visibleCount = 0;
    bool deleteRequested = false;
    bool duplicateRequested = false;
    ImGui::BeginChild("EntityList", ImVec2(0.0f, -ImGui::GetTextLineHeightWithSpacing()));
    // 毎フレームのヒープ再確保を避けるため、アウトライナー用の作業コンテナを再利用する
    static vector<EntityID> visible;
    static vector<EntityID> all;
    static unordered_map<EntityID, vector<EntityID>> children;
    // ID は再利用されるため、所属と描画済みの印は毎回作り直す。
    static std::bitset<g_kMAX_ENTITIES> allSet;
    static std::bitset<g_kMAX_ENTITIES> drawn;
    static set<string> folderSet;
    static vector<string> outlinerFolders;
    visible.clear();
    all.clear();
    allSet.reset();
    drawn.reset();
    folderSet.clear();
    outlinerFolders.clear();

    // 読み取り専用の絞り込み中だけ dense 配列を参照し、行操作は all のスナップショットで行う。
    for (EntityID entity : ComponentManager::GetDenseEntities<TransformComponent>())
    {
        if (IsEditableEntity(entity))
        {
            all.push_back(entity);
            allSet.set(entity);
        }
    }
    totalCount = static_cast<int>(all.size());
    visible.reserve(all.size());
    if (children.size() > all.size() * 2 + 64)
    {
        children.clear();
    }
    else
    {
        for (auto& [parentKey, childList] : children)
        {
            childList.clear();
        }
    }
    const auto selectedSet = OutlinerSelectionMask(m_SelectedEntities);
    children.reserve(all.size() + 1);
    for (EntityID entity : all)
    {
        EntityID parent = SceneHierarchy::Parent(entity);
        if (parent >= g_kMAX_ENTITIES || !allSet.test(parent))
        {
            parent = g_kINVALID_ENTITY;
        }
        children[parent].push_back(entity);
    }
    // 種類アイコン（UE のアウトライナー風）。アイコン分の空白をラベルの先頭に確保する
    const auto& outlinerPreferences = EditorPreferences::Get();
    const float iconSlot = ImGui::CalcTextSize("◆").x + 6.0f * outlinerPreferences.UiScale;
    const float spaceWidth = (std::max)(ImGui::CalcTextSize(" ").x, 1.0f);
    const string iconPadding(static_cast<size_t>(ceilf(iconSlot / spaceWidth)), ' ');
    const float iconPaddingWidth = ImGui::CalcTextSize(iconPadding.c_str()).x;
    const float keepMarkWidth = ImGui::CalcTextSize("K").x;
    const float textLineHeight = ImGui::GetTextLineHeight();
    const float treeLabelSpacing = ImGui::GetTreeNodeToLabelSpacing();
    const ImU32 textDisabledU32 = ImGui::GetColorU32(ImGuiCol_TextDisabled);
    const ImU32 successU32 = ImGui::GetColorU32(EditorPreferences::Success());
    const bool isPlaying = ProjectManager::IsPlaying();
    // #5 行の右端：表示（目）/ ロック（鍵）
    const float rowIconSize = textLineHeight;
    const float rowIconsWidth = rowIconSize * 2.0f + 10.0f * outlinerPreferences.UiScale;
    // 子孫も含めて切り替える（UE と同じ）
    std::function<void(EntityID, bool, bool)> applyRowState = [&](EntityID target, bool visibility, bool value) {
        if (visibility)
        {
            EditorVisibility::SetHidden(target, value);
        }
        else
        {
            EditorVisibility::SetLocked(target, value);
        }
        const auto found = children.find(target);
        if (found != children.end())
        {
            for (EntityID child : found->second)
            {
                applyRowState(child, visibility, value);
            }
        }
    };
    // ---- フォルダー（UE のアウトライナーと同じくエディター専用。ルートのオブジェクトだけが入る）
    auto addFolderPath = [&](const string& path) {
        // Each stored folder already has every slash prefix. Shared folders need one lookup;
        // for a new branch, stop climbing as soon as it meets an existing parent.
        if (path.empty() || !folderSet.insert(path).second)
        {
            return;
        }
        size_t end = path.size();
        while (end != 0)
        {
            end = path.rfind('/', end - 1);
            if (end == string::npos || !folderSet.insert(path.substr(0, end)).second)
            {
                break;
            }
        }
    };
    for (EntityID entity : children[g_kINVALID_ENTITY])
    {
        if (ComponentManager::HasComponent<NameComponent>(entity))
        {
            addFolderPath(ComponentManager::GetComponentUnchecked<NameComponent>(entity).EditorFolder);
        }
    }
    for (const string& empty : m_EmptyOutlinerFolders)
    {
        addFolderPath(empty);
    }
    outlinerFolders.assign(folderSet.begin(), folderSet.end());
    string folderMoveTarget;
    bool folderMoveRequested = false;
    EntityID clicked = g_kINVALID_ENTITY;
    static EntityID pendingClick = g_kINVALID_ENTITY;
    static bool selectionDragged = false;
    EntityID dropParent = g_kINVALID_ENTITY;
    bool reparentRequested = false;
    OutlinerFolderIndex folderIndex;
    // キーボードでの移動先が無くならないよう、画面の上下に余裕を持たせる
    const float listTop = ImGui::GetWindowPos().y;
    const float listBottom = listTop + ImGui::GetWindowHeight();
    const float offscreenMargin = textLineHeight * 24.0f;
    std::function<void(EntityID)> drawEntity = [&](EntityID entity) {
        if (drawn.test(entity))
        {
            return;
        }
        drawn.set(entity);
        // 画面外の行は、場所だけを空ける（名前の組み立て・種類の判定・ウィジェットを省く）。
        // 子を開いている行は、階層の線と字下げが要るので通常どおり作る
        if (!anyFilterActive && m_RenamingEntity != entity && !ImGui::GetDragDropPayload())
        {
            const float rowTop = ImGui::GetCursorScreenPos().y;
            if (rowTop + offscreenMargin < listTop || rowTop - offscreenMargin > listBottom)
            {
                ImGui::PushID(static_cast<int>(entity));
                const auto offscreenChildren = children.find(entity);
                const bool expanded = offscreenChildren != children.end() && !offscreenChildren->second.empty() &&
                                      ImGui::TreeNodeGetOpen(ImGui::GetID("Entity"));
                if (!expanded)
                {
                    visible.push_back(entity);
                    ImGui::Dummy(ImVec2(0.0f, textLineHeight));
                    ImGui::PopID();
                    return;
                }
                ImGui::PopID();
            }
        }
        const char* displayName = GetEntityDisplayName(entity);
        if (entityFilter.IsActive() && !entityFilter.PassFilter(displayName) && m_RenamingEntity != entity)
        {
            return;
        }
        OutlinerTypeInfo cachedTypeInfo{};
        bool hasTypeInfo = false;
        if (typeFilterActive)
        {
            cachedTypeInfo = ClassifyOutlinerEntity(entity);
            hasTypeInfo = true;
            if (strcmp(cachedTypeInfo.Type, kOutlinerTypes[typeFilter]) != 0)
            {
                return;
            }
        }
        visible.push_back(entity);
        ImGui::PushID(static_cast<int>(entity));
        ImGuiTreeNodeFlags flags =
            ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanAvailWidth | ImGuiTreeNodeFlags_AllowOverlap;
        if (selectedSet.test(entity))
        {
            flags |= ImGuiTreeNodeFlags_Selected;
        }
        const auto childList = children.find(entity);
        const bool hasChildren = childList != children.end() && !childList->second.empty();
        if (!hasChildren || anyFilterActive)
        {
            flags |= ImGuiTreeNodeFlags_Leaf;
        }
        const bool prefab = GetPrefabRoot(entity) != g_kINVALID_ENTITY;
        const bool hiddenRow = EditorVisibility::IsHiddenFlag(entity);
        if (prefab || hiddenRow)
        {
            ImVec4 color = ImGui::GetStyleColorVec4(ImGuiCol_Text);
            if (prefab)
            {
                color = EditorPreferences::PrefabColor();
            }
            if (hiddenRow)
            {
                color.w *= 0.45f; // 非表示の行は薄く
            }
            ImGui::PushStyleColor(ImGuiCol_Text, color);
        }
        const bool open = ImGui::TreeNodeEx("Entity", flags, "%s%s", iconPadding.c_str(), displayName);
        if (prefab || hiddenRow)
        {
            ImGui::PopStyleColor();
        }
        const ImVec2 rowMin = ImGui::GetItemRectMin();
        const ImVec2 rowMax = ImGui::GetItemRectMax();
        const bool rowVisible = ImGui::IsRectVisible(rowMin, rowMax);
        if (rowVisible)
        {
            if (!hasTypeInfo)
            {
                cachedTypeInfo = ClassifyOutlinerEntity(entity);
            }
            const float textY = rowMin.y + (rowMax.y - rowMin.y - textLineHeight) * 0.5f;
            ImDrawList* rowDraw = ImGui::GetWindowDrawList();
            rowDraw->AddText(ImVec2(rowMin.x + treeLabelSpacing, textY), cachedTypeInfo.Color, cachedTypeInfo.Icon);
            // 独自 QOL：保存時から変えた（●）/ 追加した（＋）オブジェクトの印。再生中は「停止後も保持」の印
            const float markX = rowMin.x + treeLabelSpacing - 4.0f * outlinerPreferences.UiScale;
            const float markY = (rowMin.y + rowMax.y) * 0.5f;
            if (isPlaying)
            {
                if (EditorQol::IsKeptOnStop(entity))
                {
                    rowDraw->AddText(ImVec2(rowMax.x - rowIconsWidth - keepMarkWidth - 8.0f, textY),
                                     successU32, "K");
                }
            }
            else if (const auto change = GetEntityChangeState(entity); change != EntityChangeState::None)
            {
                float accentAlpha = 1.0f;
                if (change == EntityChangeState::Added)
                {
                    accentAlpha = 0.6f;
                }
                const ImU32 color = EditorPreferences::AccentU32(accentAlpha);
                rowDraw->AddCircleFilled(ImVec2(markX, markY), 2.5f * outlinerPreferences.UiScale, color);
            }
            if (outlinerPreferences.ShowOutlinerTypeColumn)
            {
                const float typeWidth = ImGui::CalcTextSize(cachedTypeInfo.Type).x;
                const float nameEnd = rowMin.x + treeLabelSpacing + iconPaddingWidth +
                                      ImGui::CalcTextSize(displayName).x;
                const float typeX = rowMax.x - typeWidth - 6.0f - rowIconsWidth;
                if (typeX > nameEnd + 16.0f)
                {
                    rowDraw->AddText(ImVec2(typeX, textY), textDisabledU32, cachedTypeInfo.Type);
                }
            }
        }
        if (ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen())
        {
            clicked = entity;
        }
        if (rowVisible && ImGui::BeginDragDropSource())
        {
            selectionDragged = true;
            if (!IsEntitySelected(entity))
            {
                SelectEntity(entity);
            }
            // Keep the original hierarchy root even if selection changes while dragging.
            const auto prefabRoot = ImGui::GetDragDropPayload() ? Registry::EntityRef{} : CapturePrefabDragRoot();
            ImGui::SetDragDropPayload("SCENE_ENTITIES", &prefabRoot, sizeof(prefabRoot), ImGuiCond_Once);
            ImGui::TextDisabled("アセットフォルダーへドロップ: プレハブを作成");
            ImGui::Text("%zu 個のオブジェクト", m_SelectedEntities.size());
            ImGui::EndDragDropSource();
        }
        if (rowVisible && ImGui::BeginDragDropTarget())
        {
            if (ImGui::AcceptDragDropPayload("SCENE_ENTITIES"))
            {
                dropParent = entity;
                reparentRequested = true;
            }
            ImGui::EndDragDropTarget();
        }
        if (ImGui::BeginPopupContextItem("EntityActions"))
        {
            if (!IsEntitySelected(entity))
            {
                SelectEntity(entity);
            }
            EditorMenus::Section("編集");
            if (EditorMenus::Item(VectorIcons::Icon::Rename, "名前を変更", "F2", m_SelectedEntities.size() == 1))
            {
                BeginRename(entity);
            }
            if (EditorMenus::Item(VectorIcons::Icon::Duplicate, "複製", "Ctrl+D", m_SelectedEntities.size() == 1))
            {
                duplicateRequested = true;
            }
            if (EditorMenus::Item(VectorIcons::Icon::Delete, "削除（子も含む）", "Delete"))
            {
                deleteRequested = true;
            }
            EditorMenus::Section("階層");
            if (EditorMenus::Item(VectorIcons::Icon::Hierarchy, "親を解除"))
            {
                reparentRequested = true;
            }
            if (EditorMenus::Menu(VectorIcons::Icon::Folder, "フォルダーへ移動", true, IM_COL32(196, 168, 116, 255)))
            {
                for (const string& folder : outlinerFolders)
                {
                    if (EditorMenus::Item(VectorIcons::Icon::Folder, folder.c_str(), nullptr, true, IM_COL32(196, 168, 116, 255)))
                    {
                        folderMoveTarget = folder;
                        folderMoveRequested = true;
                    }
                }
                if (!outlinerFolders.empty())
                {
                    ImGui::Separator();
                }
                if (EditorMenus::Item(VectorIcons::Icon::NewFolder, "新しいフォルダーを作って移動"))
                {
                    folderMoveTarget = MakeUniqueFolderName(outlinerFolders, "");
                    folderMoveRequested = true;
                }
                if (EditorMenus::Item(VectorIcons::Icon::Open, "フォルダーから出す（ルートへ）"))
                {
                    folderMoveTarget.clear();
                    folderMoveRequested = true;
                }
                ImGui::EndMenu();
            }
            const bool canRevert = !isPlaying && GetEntityChangeState(entity) == EntityChangeState::Modified;
            if (isPlaying || canRevert)
            {
                EditorMenus::Section("状態");
            }
            if (isPlaying)
            {
                if (EditorMenus::Item(VectorIcons::Icon::Check, "停止後も変更を保持", "K", true, 0, EditorQol::IsKeptOnStop(entity)))
                {
                    EditorQol::ToggleKeepOnStop(entity);
                }
            }
            else if (canRevert && EditorMenus::Item(VectorIcons::Icon::Undo, "保存時の状態に戻す"))
            {
                folderIndex.InvalidateRoots();
                RevertEntityToSaved(entity);
            }
            ImGui::EndPopup();
        }
        // #5 表示 / ロックのトグル（行の右端に重ねる。可視行のみオーバーレイ操作を構築する）
        if (rowVisible)
        {
            const float y = rowMin.y + (rowMax.y - rowMin.y - rowIconSize) * 0.5f;
            const ImVec2 restore = ImGui::GetCursorScreenPos();
            const bool hidden = hiddenRow;
            const bool locked = EditorVisibility::IsLocked(entity);
            const bool rowHovered = ImGui::IsMouseHoveringRect(rowMin, rowMax);
            ImDrawList* iconDraw = ImGui::GetWindowDrawList();
            const auto toggle = [&](const char* id, float x, bool active, const char* activeIcon,
                                    const char* inactiveIcon, const char* tooltip) {
                ImGui::SetCursorScreenPos(ImVec2(x, y));
                const bool pressed = ImGui::InvisibleButton(id, ImVec2(rowIconSize, rowIconSize));
                const bool hovered = ImGui::IsItemHovered();
                // 既定の状態（表示 / ロック解除）は行にマウスがあるときだけ薄く出す（UE と同じ）
                const bool show = active || rowHovered || hovered;
                if (show)
                {
                    const char* icon = inactiveIcon;
                    ImVec4 color = ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled);
                    if (active)
                    {
                        icon = activeIcon;
                        color = ImGui::GetStyleColorVec4(ImGuiCol_Text);
                    }
                    if (hovered)
                    {
                        color = EditorPreferences::Accent();
                    }
                    const ImVec2 size = ImGui::CalcTextSize(icon);
                    iconDraw->AddText(ImVec2(x + (rowIconSize - size.x) * 0.5f, y), ImGui::GetColorU32(color), icon);
                }
                ImGui::SetItemTooltip("%s", tooltip);
                return pressed;
            };
            const float lockX = rowMax.x - rowIconSize - 4.0f * outlinerPreferences.UiScale;
            const float eyeX = lockX - rowIconSize - 2.0f * outlinerPreferences.UiScale;
            const char* visibleTooltip = "エディター上で非表示（子も含む）";
            if (hidden)
            {
                visibleTooltip = "表示する（子も含む）";
            }
            if (toggle("##Visible", eyeX, hidden, EditorIcons::Hidden(), EditorIcons::Visible(), visibleTooltip))
            {
                applyRowState(entity, true, !hidden);
            }
            const char* lockTooltip = "ロック（ビューポートで選択・移動できなくする）";
            if (locked)
            {
                lockTooltip = "ロック解除";
            }
            if (toggle("##Lock", lockX, locked, EditorIcons::Lock(), EditorIcons::Unlock(), lockTooltip))
            {
                applyRowState(entity, false, !locked);
            }
            ImGui::SetCursorScreenPos(restore);
            ImGui::Dummy(ImVec2(0.0f, 0.0f)); // 最後の行でもカーソル復元後の境界を確定する。
        }
        if (m_RenamingEntity == entity)
        {
            DrawRenameInput(entity);
        }
        if (open)
        {
            if (!anyFilterActive && hasChildren)
            {
                for (EntityID child : childList->second)
                {
                    drawEntity(child);
                }
            }
            ImGui::TreePop();
        }
        ImGui::PopID();
    };
    if (anyFilterActive)
    {
        for (EntityID entity : all)
        {
            drawEntity(entity);
        }
    }
    else
    {
        // フォルダー → その直下のフォルダーとオブジェクト、最後にフォルダーに入っていないオブジェクト
        auto folderOf = [](EntityID entity) -> const string& {
            static const string kNone;
            return ComponentManager::HasComponent<NameComponent>(entity)
                       ? ComponentManager::GetComponentUnchecked<NameComponent>(entity).EditorFolder
                       : kNone;
        };
        static string renamingFolder;
        static char folderNameBuffer[128] = "";
        std::function<void(const string&)> drawFolder = [&](const string& folder) {
            const size_t slash = folder.rfind('/');
            const string leaf = slash == string::npos ? folder : folder.substr(slash + 1);
            ImGui::PushID(folder.c_str());
            ImGui::PushStyleColor(ImGuiCol_Text, EditorPreferences::Favorite());
            const bool open = ImGui::TreeNodeEx("##Folder", ImGuiTreeNodeFlags_SpanAvailWidth | ImGuiTreeNodeFlags_OpenOnArrow,
                                                "%s %s", EditorIcons::Folder(), leaf.c_str());
            ImGui::PopStyleColor();
            if (ImGui::BeginDragDropTarget())
            {
                if (ImGui::AcceptDragDropPayload("SCENE_ENTITIES"))
                {
                    folderMoveTarget = folder;
                    folderMoveRequested = true;
                }
                ImGui::EndDragDropTarget();
            }
            if (ImGui::BeginPopupContextItem("FolderActions"))
            {
                EditorMenus::Section("フォルダー");
                if (EditorMenus::Item(VectorIcons::Icon::Folder, "選択をこのフォルダーへ移動", nullptr, !m_SelectedEntities.empty(),
                                      IM_COL32(196, 168, 116, 255)))
                {
                    folderMoveTarget = folder;
                    folderMoveRequested = true;
                }
                if (EditorMenus::Item(VectorIcons::Icon::SelectAll, "中のオブジェクトをすべて選択"))
                {
                    FinalizeUndoCaptureIfIdle(true);
                    m_SelectedEntities.clear();
                    for (EntityID entity : children[g_kINVALID_ENTITY])
                    {
                        const string& path = folderOf(entity);
                        if (path == folder || path.starts_with(folder + "/"))
                        {
                            m_SelectedEntities.push_back(entity);
                        }
                    }
                    m_SelectedEntity = m_SelectedEntities.empty() ? g_kINVALID_ENTITY : m_SelectedEntities.back();
                }
                if (EditorMenus::Item(VectorIcons::Icon::NewFolder, "サブフォルダーを作成"))
                {
                    m_EmptyOutlinerFolders.push_back(MakeUniqueFolderName(outlinerFolders, folder));
                }
                if (EditorMenus::Item(VectorIcons::Icon::Rename, "名前を変更"))
                {
                    renamingFolder = folder;
                    snprintf(folderNameBuffer, sizeof(folderNameBuffer), "%s", leaf.c_str());
                }
                if (EditorMenus::Item(VectorIcons::Icon::Delete, "フォルダーを削除（中身は上の階層へ）"))
                {
                    folderIndex.InvalidateRoots();
                    DeleteOutlinerFolder(folder);
                }
                ImGui::EndPopup();
            }
            if (renamingFolder == folder)
            {
                ImGui::SetNextItemWidth(-FLT_MIN);
                if (ImGui::IsWindowAppearing() || !ImGui::IsAnyItemActive())
                {
                    ImGui::SetKeyboardFocusHere();
                }
                if (ImGui::InputText("##FolderName", folderNameBuffer, sizeof(folderNameBuffer),
                                     ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll))
                {
                    string name = folderNameBuffer;
                    std::replace(name.begin(), name.end(), '/', '_');
                    if (!name.empty())
                    {
                        const string parent = slash == string::npos ? string() : folder.substr(0, slash + 1);
                        folderIndex.InvalidateRoots();
                        RenameOutlinerFolder(folder, parent + name);
                    }
                    renamingFolder.clear();
                }
                if (ImGui::IsKeyPressed(ImGuiKey_Escape, false) ||
                    (!ImGui::IsItemActive() && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !ImGui::IsItemHovered()))
                {
                    renamingFolder.clear();
                }
            }
            if (open)
            {
                folderIndex.VisitChildFolders(outlinerFolders, folder, drawFolder);
                folderIndex.VisitRoots(children[g_kINVALID_ENTITY], folder, folderOf, drawEntity);
                ImGui::TreePop();
            }
            ImGui::PopID();
        };
        for (const string& folder : outlinerFolders)
        {
            if (folder.find('/') == string::npos)
            {
                drawFolder(folder);
            }
        }
        folderIndex.VisitRoots(children[g_kINVALID_ENTITY], {}, folderOf, drawEntity, false);
    }
    visibleCount = static_cast<int>(visible.size());
    if (clicked != g_kINVALID_ENTITY)
    {
        if (!ImGui::GetIO().KeyCtrl && !ImGui::GetIO().KeyShift && IsEntitySelected(clicked) &&
            m_SelectedEntities.size() > 1)
        {
            // Keep a multi-selection intact while the user starts dragging one of its rows.
            pendingClick = clicked;
            selectionDragged = false;
        }
        else if (ImGui::GetIO().KeyShift)
        {
            SelectEntityRange(clicked, visible);
        }
        else
        {
            SelectEntity(clicked, ImGui::GetIO().KeyCtrl);
        }
    }
    if (ImGui::IsMouseReleased(ImGuiMouseButton_Left))
    {
        if (pendingClick != g_kINVALID_ENTITY && !selectionDragged && Registry::IsAlive(pendingClick))
        {
            SelectEntity(pendingClick);
        }
        pendingClick = g_kINVALID_ENTITY;
        selectionDragged = false;
    }
    if (hierarchyFocused && ImGui::GetIO().KeyCtrl && !ImGui::GetIO().WantTextInput &&
        ImGui::IsKeyPressed(ImGuiKey_A, false) && !visible.empty())
    {
        m_SelectedEntities = visible;
        m_SelectedEntity = visible.back();
    }
    // 親子関係を解除するドロップ先は、行をドラッグしている間だけ出す（普段は意味のない行が一覧の末尾に残らない）
    const ImGuiPayload* dragPayload = ImGui::GetDragDropPayload();
    if (dragPayload != nullptr && dragPayload->IsDataType("SCENE_ENTITIES"))
    {
        ImGui::Spacing();
        ImVec4 dropBackground = EditorPreferences::Accent();
        dropBackground.w = 0.16f;
        ImGui::PushStyleColor(ImGuiCol_Header, dropBackground);
        ImGui::PushStyleColor(ImGuiCol_Text, EditorPreferences::Accent());
        ImGui::Selectable("ここにドロップ: 親子関係を解除して最上位へ", true, ImGuiSelectableFlags_None,
                          ImVec2(0.0f, ImGui::GetFrameHeight()));
        ImGui::PopStyleColor(2);
        if (ImGui::BeginDragDropTarget())
        {
            if (ImGui::AcceptDragDropPayload("SCENE_ENTITIES"))
            {
                reparentRequested = true;
            }
            ImGui::EndDragDropTarget();
        }
    }
    // 一覧の何もないところをクリックしたら選択を外す（UE / Unity と同じ）
    if (ImGui::IsWindowHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !ImGui::IsAnyItemHovered() &&
        !ImGui::GetIO().KeyCtrl && !ImGui::GetIO().KeyShift && clicked == g_kINVALID_ENTITY)
    {
        SelectEntity(g_kINVALID_ENTITY);
    }
    if (reparentRequested)
    {
        ReparentSelection(dropParent);
    }
    if (folderMoveRequested)
    {
        MoveSelectionToFolder(folderMoveTarget);
    }
    // 空の状態：シーンが空なのか、絞り込みで隠れているのかを分けて伝え、次の一手を出す
    if (visibleCount == 0)
    {
        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_Text, EditorPreferences::TextDim());
        if (totalCount == 0)
        {
            ImGui::TextWrapped("シーンにオブジェクトがありません。右上の「追加」かビューポートの Shift+A で置けます。");
            ImGui::PopStyleColor();
        }
        else
        {
            ImGui::TextWrapped("条件に合うオブジェクトがありません（全 %d 件）。", totalCount);
            ImGui::PopStyleColor();
            if (ImGui::Button("絞り込みを解除"))
            {
                entityFilter.Clear();
                typeFilter = 0;
            }
        }
    }
    if (ImGui::BeginPopupContextWindow("HierarchyBackgroundActions",
                                       ImGuiPopupFlags_MouseButtonRight | ImGuiPopupFlags_NoOpenOverItems))
    {
        EditorMenus::Section("作成");
        if (EditorMenus::Menu(VectorIcons::Icon::Add, "追加"))
        {
            EditorShell::DrawAddMenuItems();
            ImGui::EndMenu();
        }
        EditorMenus::Section("フォルダー");
        if (EditorMenus::Item(VectorIcons::Icon::NewFolder, "新しいフォルダー"))
        {
            m_EmptyOutlinerFolders.push_back(MakeUniqueFolderName(outlinerFolders, ""));
        }
        if (EditorMenus::Item(VectorIcons::Icon::Folder, "選択を新しいフォルダーへ", nullptr, !m_SelectedEntities.empty(),
                              IM_COL32(196, 168, 116, 255)))
        {
            MoveSelectionToFolder(MakeUniqueFolderName(outlinerFolders, ""));
        }
        EditorMenus::Section("選択");
        if (EditorMenus::Item(VectorIcons::Icon::SelectAll, "選択を解除", nullptr, !m_SelectedEntities.empty()))
        {
            SelectEntity(g_kINVALID_ENTITY);
        }
        ImGui::EndPopup();
    }
    ImGui::EndChild();
    if (duplicateRequested)
    {
        DuplicateSelectedEntity();
    }
    if (deleteRequested)
    {
        DeleteSelectedEntity();
    }
    if (anyFilterActive)
    {
        ImGui::TextDisabled("%d / %d 件を表示（絞り込み中）  ·  %zu 個を選択", visibleCount, totalCount,
                            m_SelectedEntities.size());
    }
    else
    {
        ImGui::TextDisabled("%d 件  ·  %zu 個を選択", totalCount, m_SelectedEntities.size());
    }
    ImGui::End();
}

bool ImGuiManager::IsEntitySelected(EntityID entity)
{
    return find(m_SelectedEntities.begin(), m_SelectedEntities.end(), entity) != m_SelectedEntities.end();
}

void ImGuiManager::SyncEntitySelection()
{
    if (!Registry::IsAlive(m_SelectedEntity))
    {
        m_SelectedEntity = g_kINVALID_ENTITY;
        m_SelectedEntities.clear();
        return;
    }
    // Existing creation/import commands still assign the active entity directly.
    if (!IsEntitySelected(m_SelectedEntity))
    {
        m_SelectedEntities = {m_SelectedEntity};
        m_EntitySelectionAnchor = m_SelectedEntity;
    }
    erase_if(m_SelectedEntities, [](EntityID entity) {
        return !Registry::IsAlive(entity);
    });
}

void ImGuiManager::SelectEntity(EntityID entity, bool toggle)
{
    FinalizeUndoCaptureIfIdle(true);
    SyncEntitySelection();
    if (!toggle)
    {
        m_SelectedEntities.clear();
    }
    if (toggle && IsEntitySelected(entity))
    {
        erase(m_SelectedEntities, entity);
        m_SelectedEntity = g_kINVALID_ENTITY;
        if (!m_SelectedEntities.empty())
        {
            m_SelectedEntity = m_SelectedEntities.back();
        }
    }
    else
    {
        if (Registry::IsAlive(entity))
        {
            m_SelectedEntities.push_back(entity);
        }
        m_SelectedEntity = entity;
    }
    m_EntitySelectionAnchor = entity;
}

void ImGuiManager::SelectEntityRange(EntityID entity, const vector<EntityID>& visible)
{
    const auto anchor = find(visible.begin(), visible.end(), m_EntitySelectionAnchor);
    const auto target = find(visible.begin(), visible.end(), entity);
    if (anchor == visible.end() || target == visible.end())
    {
        SelectEntity(entity, ImGui::GetIO().KeyCtrl);
        return;
    }
    FinalizeUndoCaptureIfIdle(true);
    const auto first = min(anchor, target);
    const auto last = max(anchor, target);
    // drawn により visible の ID は一意。Ctrl 併用時だけ既存の選択との重複を除く。
    if (!ImGui::GetIO().KeyCtrl)
    {
        m_SelectedEntities.assign(first, last + 1);
    }
    else
    {
        const auto selectedSet = OutlinerSelectionMask(m_SelectedEntities);
        for (auto it = first; it != last + 1; ++it)
        {
            if (!selectedSet.test(*it))
            {
                m_SelectedEntities.push_back(*it);
            }
        }
    }
    m_SelectedEntity = entity;
}

void ImGuiManager::ReparentSelection(EntityID parent)
{
    SyncEntitySelection();
    const auto roots = EntityHierarchy::SelectionRoots(m_SelectedEntities, SceneHierarchy::Parent);
    for (EntityID entity : roots)
    {
        if (!EntityHierarchy::CanReparent(entity, parent, SceneHierarchy::Parent))
        {
            AddLog("親子関係は設定できません: 自分自身や子孫を親にはできません");
            return;
        }
    }
    FinalizeUndoCaptureIfIdle(true);
    SceneHierarchy::Update();
    vector<EntitySnapshot> before;
    for (EntityID entity : roots)
    {
        if (SceneHierarchy::Parent(entity) != parent)
        {
            before.push_back(CaptureEntity(entity));
            SceneHierarchy::SetParent(entity, parent);
        }
    }
    PushUndoGroup(before);
}

void ImGuiManager::DrawParentSelector()
{
    const EntityID current = SceneHierarchy::Parent(m_SelectedEntity);
    bool mixed = false;
    for (EntityID entity : m_SelectedEntities)
    {
        mixed |= SceneHierarchy::Parent(entity) != current;
    }
    const char* label = "なし（ルート）";
    if (mixed)
    {
        label = "複数の親";
    }
    else if (current != g_kINVALID_ENTITY)
    {
        label = GetEntityDisplayName(current);
    }
    if (ImGui::BeginCombo(EditorProps::RowLabel("親").c_str(), label))
    {
        if (ImGui::Selectable("なし（ルート）", !mixed && current == g_kINVALID_ENTITY))
        {
            ReparentSelection(g_kINVALID_ENTITY);
        }
        const auto roots = EntityHierarchy::SelectionRoots(m_SelectedEntities, SceneHierarchy::Parent);
        for (EntityID candidate : SceneHierarchy::Entities())
        {
            bool valid = IsEditableEntity(candidate);
            for (EntityID entity : roots)
            {
                valid &= EntityHierarchy::CanReparent(entity, candidate, SceneHierarchy::Parent);
            }
            if (!valid)
            {
                continue;
            }
            ImGui::PushID(static_cast<int>(candidate));
            if (ImGui::Selectable(GetEntityDisplayName(candidate), !mixed && candidate == current))
            {
                ReparentSelection(candidate);
            }
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
}

void ImGuiManager::ApplySelectionTransform(const TransformComponent& before, const TransformComponent& after)
{
    SyncEntitySelection();
    // Property edits describe a delta in the displayed TRS frame. Apply that delta
    // in double precision so large scales (e.g. 10,000+) keep exact values and sheared
    // children preserve their shape without FP32 inverse/decompose drift.
    const XMMATRIX original = TransformMath::World(before.Position, before.Rotation, before.Scale);
    if (std::abs(XMVectorGetX(XMMatrixDeterminant(original))) < 0.0000001f)
    {
        return;
    }
    const XMMATRIX targetWorld = TransformMath::World(after.Position, after.Rotation, after.Scale);
    const auto batch = EntityHierarchy::BuildTransformSelection(
        m_SelectedEntities, ComponentManager::GetDenseEntities<TransformComponent>(), SceneHierarchy::Parent);
    BeginTransformUndoBatch(batch.Roots, batch.UndoOrder);
    for (EntityID entity : batch.Roots)
    {
        auto& transform = ComponentManager::GetComponentUnchecked<TransformComponent>(entity);
        if (entity == m_SelectedEntity && !TransformMath::IsShearedTransform(transform))
        {
            transform.Position = TransformMath::SanitizeFloat3(after.Position);
            transform.Rotation = TransformMath::SanitizeFloat3(after.Rotation);
            transform.Scale = TransformMath::SanitizeFloat3(after.Scale);
            transform.HasAffineWorld = false;
            XMStoreFloat4x4(&transform.WorldMatrix,
                            TransformMath::World(transform.Position, transform.Rotation, transform.Scale));
            transform.IsDirty = true;
        }
        else
        {
            const XMMATRIX updatedWorld =
                TransformMath::ApplyAffineDeltaDouble(TransformMath::World(transform), original, targetWorld);
            TransformMath::SetWorld(transform, updatedWorld);
        }
    }
    SceneHierarchy::Update();
    for (EntityID entity : batch.Affected)
    {
        if (ComponentManager::HasComponent<SunComponent>(entity))
        {
            Sun::Sync(entity);
        }
        else
        {
            ApplyLightEntityToRuntime(entity);
        }
    }
}

void ImGuiManager::DeleteSelectedEntity()
{
    SyncEntitySelection();
    FinalizeUndoCaptureIfIdle(true);
    const auto entities =
        EntityHierarchy::WithDescendants(m_SelectedEntities, SceneHierarchy::Entities(), SceneHierarchy::Parent);
    vector<EntitySnapshot> before;
    for (EntityID entity : entities)
    {
        before.push_back(CaptureEntity(entity));
    }
    PushUndoGroup(before);
    for (EntityID entity : entities)
    {
        if (m_RenamingEntity == entity)
        {
            CancelRename();
        }
        World::DestroyEntity(Entity(entity));
    }
    SelectEntity(g_kINVALID_ENTITY);
}

// Unity の "Cube" → "Cube (1)" → "Cube (2)" と同じ規則で、重複しない名前を作る。
string ImGuiManager::MakeDuplicateName(const string& sourceName)
{
    string baseName = sourceName;
    // 末尾の " (数字)" を外して基準名にする
    if (!baseName.empty() && baseName.back() == ')')
    {
        const size_t open = baseName.rfind(" (");
        if (open != string::npos && open + 2 < baseName.size() - 1)
        {
            bool digits = true;
            for (size_t i = open + 2; i + 1 < baseName.size(); ++i)
            {
                if (!isdigit(static_cast<unsigned char>(baseName[i])))
                {
                    digits = false;
                    break;
                }
            }
            if (digits)
            {
                baseName.erase(open);
            }
        }
    }

    // 全エンティティの名前を集合に入れ直さず、「<基準名> (数字)」の形の名前から使用済みの番号だけを拾う。
    // 番号は to_string の形（先頭に 0 を付けない）だけを使用済みとみなす（従来の完全一致と同じ判定）。
    const string prefix = baseName + " (";
    unordered_set<int> usedIndices;
    for (EntityID entity : World::GetView<NameComponent>())
    {
        const string& name = ComponentManager::GetComponentUnchecked<NameComponent>(entity).Name;
        if (name.size() <= prefix.size() + 1 || name.back() != ')' || name.compare(0, prefix.size(), prefix) != 0)
        {
            continue;
        }
        const size_t digitsBegin = prefix.size();
        const size_t digitsEnd = name.size() - 1;
        if (name[digitsBegin] == '0' || digitsEnd - digitsBegin > 5)
        {
            continue; // 先頭が 0、または 100000 以上
        }
        int value = 0;
        bool digits = true;
        for (size_t i = digitsBegin; i < digitsEnd; ++i)
        {
            if (!isdigit(static_cast<unsigned char>(name[i])))
            {
                digits = false;
                break;
            }
            value = value * 10 + (name[i] - '0');
        }
        if (digits && value < 100000)
        {
            usedIndices.insert(value);
        }
    }
    for (int index = 1; index < 100000; ++index)
    {
        if (usedIndices.find(index) == usedIndices.end())
        {
            return baseName + " (" + to_string(index) + ")";
        }
    }
    return baseName + " (copy)";
}

EntityID ImGuiManager::PlaceNiagaraAsset(const filesystem::path& path)
{
    if (ProjectManager::IsPlaying())
    {
        AddLog("Niagara: stop scene playback before placing an effect");
        return g_kINVALID_ENTITY;
    }
    FinalizeUndoCaptureIfIdle(true);
    string error;
    const EntityID entity = NiagaraScene::Create(path, error);
    if (entity == g_kINVALID_ENTITY)
    {
        AddLog("Niagara: %s", error.c_str());
        return entity;
    }
    EntitySnapshot undo{};
    undo.Entity = entity;
    undo.WasAlive = false;
    PushUndoSnapshot(undo);
    SelectEntity(entity);
    AddLog("Niagara: placed effect in scene");
    return entity;
}

// Ctrl+D：選択中のエンティティを同じ位置に複製し、複製した側を選択する（Unityと同じ）。
// ・モデル / メッシュ / マテリアル / GPUバッファは参照を共有する（静的モデルのキャッシュと同じ扱い）
// ・物理ボディは物理システムが新しいエンティティ用に作り直す
// ・太陽(SunComponent)は1つだけの前提なので、複製側には付けない（平行光源として複製される）
// ・メインのゲームカメラ指定は複製しない
// ・Ctrl+Z で複製を取り消せる
EntityID ImGuiManager::DuplicateSelectedEntity()
{
    const EntityID source = m_SelectedEntity;
    if (source == g_kINVALID_ENTITY || !Registry::IsAlive(source) || !IsEditableEntity(source) ||
        source == Camera::GetEditorCameraEntity())
    {
        return g_kINVALID_ENTITY;
    }

    if (GetPrefabRoot(source) == source)
    {
        const string asset = ComponentManager::GetComponentUnchecked<NameComponent>(source).PrefabAssetPath;
        const auto placement = ComponentManager::GetComponentUnchecked<TransformComponent>(source);
        return LoadPrefabInstance(filesystem::u8path(asset), g_kINVALID_ENTITY, &placement);
    }
    EntitySnapshot copy = CaptureEntity(source);
    const EntityID duplicate = World::CreateEntity().GetID();
    if (duplicate == g_kINVALID_ENTITY || !Registry::IsAlive(duplicate))
    {
        AddLog("複製に失敗しました（エンティティ数の上限）");
        return g_kINVALID_ENTITY;
    }

    copy.Entity = duplicate;
    copy.WasAlive = true;
    if (copy.HasName)
    {
        copy.Name.Name = MakeDuplicateName(copy.Name.Name);
        copy.Name.PrefabAssetPath.clear();
        copy.Name.PrefabLocalId = g_kINVALID_ENTITY;
        copy.Name.IsPrefabRoot = false;
    }
    if (copy.HasTransform)
    {
        copy.Transform.HasPreviousWorld = false; // 初回フレームのモーションベクトルを出さない
        copy.Transform.IsDirty = true;
    }
    copy.HasSun = false;
    if (copy.HasCamera)
    {
        copy.Camera.IsMainGameCamera = false;
    }
    if (copy.HasAnimationModel)
    {
        copy.AnimationModel.CurrentTime = 0.0f;
        copy.AnimationModel.NextTime = 0.0f;
    }
    if (copy.HasTimeline)
    {
        copy.Timeline.CurrentTime = 0.0f;
    }
    ApplySnapshot(copy);

    // スナップショットに含まれないコンポーネント
    if (ComponentManager::HasComponent<InstancingComponent>(source))
    {
        const InstancingComponent instancing = ComponentManager::GetComponentUnchecked<InstancingComponent>(source);
        if (!ComponentManager::HasComponent<InstancingComponent>(duplicate))
        {
            ComponentManager::AddComponent(duplicate, ComponentType::INSTANCING);
        }
        ComponentManager::GetComponentUnchecked<InstancingComponent>(duplicate) = instancing;
    }
    GpuSceneChanges::Notify(duplicate);
    MaterialManager::NotifyAssignmentsChanged();

    // 取り消し用：「存在しなかった」状態を積む → Ctrl+Z で複製が消える
    EntitySnapshot undo{};
    undo.Entity = duplicate;
    undo.WasAlive = false;
    PushUndoSnapshot(undo);

    m_SelectedEntity = duplicate;
    AddLog("エンティティ複製: %s", GetEntityDisplayName(duplicate));
    return duplicate;
}

EntityID ImGuiManager::CreateLightEntity(LightType type)
{
    Light::CreateDesc desc = Light::MakeDefaultDesc(type);
    desc.Name = string(GetLightTypeName(type)) + " Light";
    const EntityID entity = Light::Create(desc);
    ApplyLightEntityToRuntime(entity);
    AddLog("ライト追加: %s #%u", GetEntityDisplayName(entity), entity);
    return entity;
}

bool ImGuiManager::GetSceneViewRay(const ImVec2& sceneMouse, XMVECTOR& outOrigin, XMVECTOR& outDirection)
{
    if (m_SceneViewSize.x <= 1.0f || m_SceneViewSize.y <= 1.0f)
    {
        return false;
    }

    XMMATRIX view;
    XMMATRIX proj;
    if (!TryGetSceneOverlayMatrices(view, proj))
    {
        return false;
    }
    outOrigin = XMVector3Unproject(XMVectorSet(sceneMouse.x, sceneMouse.y, 1.0f, 1.0f), 0.0f, 0.0f, m_SceneViewSize.x,
                                   m_SceneViewSize.y, 0.0f, 1.0f, proj, view, XMMatrixIdentity());
    XMVECTOR farPoint =
        XMVector3Unproject(XMVectorSet(sceneMouse.x, sceneMouse.y, 0.5f, 1.0f), 0.0f, 0.0f, m_SceneViewSize.x,
                           m_SceneViewSize.y, 0.0f, 1.0f, proj, view, XMMatrixIdentity());
    outDirection = XMVector3Normalize(XMVectorSubtract(farPoint, outOrigin));
    return true;
}

void ImGuiManager::PickEntityFromMouse()
{
    ImGuiIO& io = ImGui::GetIO();
    // UE と同じく、ドラッグせずに離したときだけ選択する（左ドラッグはカメラ操作 / Ctrl+Alt は矩形選択）
    if (EditorSceneNavigation::LeftDrag().BoxReleased)
    {
        const auto& drag = EditorSceneNavigation::LeftDrag();
        BoxSelectEntities(drag.BoxMin, drag.BoxMax, io.KeyShift);
        return;
    }
    if (!EditorSceneNavigation::LeftDrag().ClickReleased || io.KeyAlt || // Alt+左ドラッグはオービット操作
        !m_IsSceneViewHovered || m_SceneGizmoCapturesMouse)
    {
        return;
    }

    const float width = m_SceneViewSize.x;
    const float height = m_SceneViewSize.y;
    if (width <= 0.0f || height <= 0.0f)
    {
        return;
    }

    ImVec2 mouse = io.MousePos;
    mouse.x -= m_SceneViewPos.x;
    mouse.y -= m_SceneViewPos.y;
    if (mouse.x < 0.0f || mouse.y < 0.0f || mouse.x >= width || mouse.y >= height)
    {
        return;
    }

    XMVECTOR nearPoint;
    XMVECTOR rayDir;
    if (!GetSceneViewRay(mouse, nearPoint, rayDir))
    {
        return;
    }

    struct PickHit
    {
        EntityID Entity = g_kINVALID_ENTITY;
        float Distance = 0.0f;
    };

    vector<PickHit> hits;

    for (EntityID entity : World::GetView<TransformComponent>())
    {
        // #5 ロック中 / 非表示はビューポートのクリックで選ばない
        if (!IsEditableEntity(entity) || EditorVisibility::IsLocked(entity) || EditorVisibility::IsHiddenByUser(entity))
        {
            continue;
        }

        XMFLOAT3 center{};
        XMFLOAT3 extents{};
        if (!GetLocalAabb(entity, center, extents))
        {
            continue;
        }

        auto& transform = ComponentManager::GetComponentUnchecked<TransformComponent>(entity);
        const XMMATRIX worldMatrix = BuildWorldMatrix(transform);
        // ブロードフェーズ：ワールド空間の外接球とレイ（直線）の距離で、明らかに外れるものを先に除く。
        // 外接球の半径 = ローカルの半対角線 × 最大スケール。直線との距離が半径より大きければ、レイは箱に当たらない。
        {
            const XMVECTOR sphereCenter = XMVector3Transform(XMLoadFloat3(&center), worldMatrix);
            const float maxScale = (std::max)({XMVectorGetX(XMVector3Length(worldMatrix.r[0])),
                                               XMVectorGetX(XMVector3Length(worldMatrix.r[1])),
                                               XMVectorGetX(XMVector3Length(worldMatrix.r[2]))});
            const float radius = XMVectorGetX(XMVector3Length(XMLoadFloat3(&extents))) * maxScale * 1.001f + 0.0001f;
            const XMVECTOR toCenter = XMVectorSubtract(sphereCenter, nearPoint);
            const float along = XMVectorGetX(XMVector3Dot(toCenter, rayDir));
            const float distanceSquared = XMVectorGetX(XMVector3LengthSq(toCenter)) - along * along;
            if (distanceSquared > radius * radius)
            {
                continue;
            }
        }
        BoundingOrientedBox localBox(center, extents, XMFLOAT4(0.0f, 0.0f, 0.0f, 1.0f));
        BoundingOrientedBox worldBox;
        localBox.Transform(worldBox, worldMatrix);

        float distance = 0.0f;
        if (worldBox.Intersects(nearPoint, rayDir, distance))
        {
            hits.push_back({entity, distance});
        }
    }

    sort(hits.begin(), hits.end(), [](const PickHit& lhs, const PickHit& rhs) {
        if (fabsf(lhs.Distance - rhs.Distance) > 0.0001f)
        {
            return lhs.Distance < rhs.Distance;
        }
        return lhs.Entity < rhs.Entity;
    });

    vector<EntityID> candidates;
    candidates.reserve(hits.size());
    for (const PickHit& hit : hits)
    {
        candidates.push_back(hit.Entity);
    }

    if (hits.empty())
    {
        if (!ImGui::GetIO().KeyCtrl && !ImGui::GetIO().KeyShift)
        {
            SelectEntity(g_kINVALID_ENTITY);
        }
        m_LastPickCandidates.clear();
        m_LastPickMouse = mouse;
        return;
    }

    const float pickDx = mouse.x - m_LastPickMouse.x;
    const float pickDy = mouse.y - m_LastPickMouse.y;
    const bool samePickSpot = (pickDx * pickDx + pickDy * pickDy) <= 36.0f;
    const bool sameCandidateStack = samePickSpot && candidates == m_LastPickCandidates;

    size_t pickIndex = 0;
    if (sameCandidateStack)
    {
        for (size_t i = 0; i < candidates.size(); ++i)
        {
            if (candidates[i] == m_SelectedEntity)
            {
                pickIndex = (i + 1) % candidates.size();
                break;
            }
        }
    }

    SelectEntity(hits[pickIndex].Entity, ImGui::GetIO().KeyCtrl || ImGui::GetIO().KeyShift);
    m_LastPickCandidates = move(candidates);
    m_LastPickMouse = mouse;
}

bool ImGuiManager::IsEditableEntity(EntityID entity)
{
    if (entity == Camera::GetEditorCameraEntity())
    {
        return false;
    }
    if (!Registry::IsAlive(entity) || !ComponentManager::HasComponent<TransformComponent>(entity))
    {
        return false;
    }
    if (ComponentManager::HasComponent<TerrainChunkComponent>(entity))
    {
        return false;
    }

    if (ComponentManager::HasComponent<CameraComponent>(entity) ||
        ComponentManager::HasComponent<GeometryGraphComponent>(entity))
    {
        return true;
    }

    if (ComponentManager::HasComponent<MeshComponent>(entity) ||
        ComponentManager::HasComponent<StaticModelComponent>(entity) ||
        ComponentManager::HasComponent<AnimationModelComponent>(entity))
    {
        return true;
    }

    if (ComponentManager::HasComponent<SpriteComponent>(entity))
    {
        const auto& sprite = ComponentManager::GetComponentUnchecked<SpriteComponent>(entity);
        return sprite.Is3D;
    }

    if (ComponentManager::HasComponent<LightComponent>(entity))
    {
        return true;
    }

    return ComponentManager::HasComponent<NameComponent>(entity);
}

void ImGuiManager::BeginRename(EntityID entity)
{
    if (entity == g_kINVALID_ENTITY || !Registry::IsAlive(entity) ||
        !ComponentManager::HasComponent<NameComponent>(entity))
    {
        return;
    }

    m_RenamingEntity = entity;
    m_RenameNeedsFocus = true;
    m_RenameBuffer = ComponentManager::GetComponentUnchecked<NameComponent>(entity).Name;
}

void ImGuiManager::CommitRename()
{
    if (m_RenamingEntity == g_kINVALID_ENTITY || !Registry::IsAlive(m_RenamingEntity) ||
        !ComponentManager::HasComponent<NameComponent>(m_RenamingEntity))
    {
        CancelRename();
        return;
    }

    if (!m_RenameBuffer.empty())
    {
        PushUndoSnapshot(CaptureEntity(m_RenamingEntity));
        auto& name = ComponentManager::GetComponentUnchecked<NameComponent>(m_RenamingEntity);
        name.Name = m_RenameBuffer;
        World::RegisterName(m_RenamingEntity, name.Name);
        AddLog("リネーム: %s #%u", name.Name.c_str(), m_RenamingEntity);
    }

    CancelRename();
}

void ImGuiManager::CancelRename()
{
    m_RenamingEntity = g_kINVALID_ENTITY;
    m_RenameBuffer.clear();
    m_RenameNeedsFocus = false;
}

bool ImGuiManager::DrawRenameInput(EntityID entity)
{
    if (entity != m_RenamingEntity)
    {
        return false;
    }

    char buffer[256]{};
    strncpy_s(buffer, m_RenameBuffer.c_str(), _TRUNCATE);
    ImGui::SetNextItemWidth(-1.0f);
    ImGui::PushID(static_cast<int>(entity));
    if (m_RenameNeedsFocus)
    {
        ImGui::SetKeyboardFocusHere();
        m_RenameNeedsFocus = false;
    }
    const bool submitted = ImGui::InputText("##Rename", buffer, IM_ARRAYSIZE(buffer),
                                            ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
    m_RenameBuffer = buffer;
    const bool deactivated = ImGui::IsItemDeactivatedAfterEdit();
    ImGui::PopID();

    if (submitted || deactivated)
    {
        CommitRename();
        return true;
    }
    return false;
}

const char* ImGuiManager::GetLightTypeName(LightType type)
{
    switch (type)
    {
        case LightType::Directional:
            return "Directional";
        case LightType::Point:
            return "Point";
        case LightType::Spot:
            return "Spot";
        case LightType::Volume:
            return "Volume";
        case LightType::Rect:
            return "Rect";
        case LightType::Capsule:
            return "Capsule";
        default:
            return "Unknown";
    }
}

const char* ImGuiManager::GetEntityDisplayName(EntityID entity)
{
    static string label;
    if (entity == g_kINVALID_ENTITY || !Registry::IsAlive(entity))
    {
        return "なし";
    }

    if (ComponentManager::HasComponent<NameComponent>(entity))
    {
        label = ComponentManager::GetComponentUnchecked<NameComponent>(entity).Name;
    }
    else
    {
        label = "エンティティ";
    }
    label += " #";
    label += to_string(entity);
    return label.c_str();
}

// ============================================================================
// シーンシステム（Unity風）
//  ・.scene（JSON）への保存 / 読み込み / 新規作成
//  ・変更検知：保存対象と同じ項目からハッシュを作り、保存時のハッシュと比べる（0.25秒ごと）
//  ・未保存のまま切り替える・終了するときは「保存しますか？」を出す
//  ・cfg の scene= に現在のシーンを記録し、次回起動時に開く
// ============================================================================
namespace
{
    // Directly fill the vertices that UploadVertices consumes. The .scene payload is twelve native floats
    // per vertex; keep its established offsets, including unusual floating-point bit patterns.
    bool DecodeSceneVertices(std::string_view encoded, vector<Vertex>& vertices)
    {
        using V = Vertex;
        static_assert(std::is_standard_layout_v<V> && std::is_trivially_copyable_v<V>);
        static_assert(sizeof(float) == 4 && sizeof(V) == 12 * sizeof(float));
        static_assert(std::is_same_v<decltype(V::Pos), XMFLOAT3> && offsetof(V, Pos) == 0);
        static_assert(std::is_same_v<decltype(V::Normal), XMFLOAT3> && offsetof(V, Normal) == 3 * sizeof(float));
        static_assert(std::is_same_v<decltype(V::Tex), XMFLOAT2> && offsetof(V, Tex) == 6 * sizeof(float));
        static_assert(std::is_same_v<decltype(V::Color), XMFLOAT4> && offsetof(V, Color) == 8 * sizeof(float));
        // SceneVertexBytes below also checks the layout of the individual XMFLOAT types.
        if (encoded.size() % 4 != 0)
        {
            vertices.clear();
            return false;
        }
        const size_t maxBytes = encoded.size() / 4 * 3;
        vertices.resize(maxBytes / sizeof(V) + (maxBytes % sizeof(V) != 0));
        auto bytes = std::as_writable_bytes(std::span(vertices));
        size_t written = 0;
        if (!SceneFile::DecodeBase64Quartets(encoded, [&](uint8_t byte) { bytes[written++] = std::byte(byte); }) ||
            written % sizeof(V) != 0)
        {
            vertices.clear();
            return false;
        }
        // The legacy decoder accepts '=' inside any quartet, so the actual size can be below the upper bound.
        vertices.resize(written / sizeof(V));
        return true;
    }

    std::span<const std::byte> SceneVertexBytes(std::span<const StaticModelVertex> vertices)
    {
        // .scene の頂点は位置・法線・UV・色の順に float 12 個。CPU 側の配置が変わった場合は
        // ファイル形式を変えず、ここで各要素を明示的に詰め直すこと。
        using V = StaticModelVertex;
        constexpr size_t floatSize = sizeof(float);
        static_assert(std::is_standard_layout_v<V> && std::is_trivially_copyable_v<V>);
        static_assert(floatSize == 4 && sizeof(V) == 12 * floatSize);
        static_assert(std::is_same_v<decltype(V::Position), XMFLOAT3> &&
                      std::is_same_v<decltype(V::Normal), XMFLOAT3> &&
                      std::is_same_v<decltype(V::TexCoord), XMFLOAT2> &&
                      std::is_same_v<decltype(V::Diffuse), XMFLOAT4>);
        static_assert(offsetof(V, Position) == 0 && offsetof(V, Normal) == 3 * floatSize &&
                      offsetof(V, TexCoord) == 6 * floatSize && offsetof(V, Diffuse) == 8 * floatSize);
        static_assert(sizeof(XMFLOAT2) == 2 * floatSize && offsetof(XMFLOAT2, x) == 0 &&
                      offsetof(XMFLOAT2, y) == floatSize);
        static_assert(sizeof(XMFLOAT3) == 3 * floatSize && offsetof(XMFLOAT3, x) == 0 &&
                      offsetof(XMFLOAT3, y) == floatSize && offsetof(XMFLOAT3, z) == 2 * floatSize);
        static_assert(sizeof(XMFLOAT4) == 4 * floatSize && offsetof(XMFLOAT4, x) == 0 &&
                      offsetof(XMFLOAT4, y) == floatSize && offsetof(XMFLOAT4, z) == 2 * floatSize &&
                      offsetof(XMFLOAT4, w) == 3 * floatSize);
        return std::as_bytes(vertices);
    }

    template <typename T> void VisitLiveComponent(SceneFile::Archive& archive, const char* key, EntityID entity)
    {
        bool present = ComponentManager::HasComponent<T>(entity);
        if (!present)
        {
            if (archive.Hashing())
            {
                const uint8_t none = 0;
                archive.HashBytes(&none, 1);
            }
            return;
        }
        SceneFile::Component(archive, key, present, ComponentManager::GetComponentUnchecked<T>(entity));
    }

    // 書き込み / ハッシュ共通：1エンティティ分のコンポーネントを列挙する
    void VisitLiveEntity(SceneFile::Archive& archive, EntityID entity)
    {
        // 昼夜サイクルが動かしている太陽の位置・光は、変更検知の対象から外す（保存はする）
        bool drivenSun = false;
        if (archive.Hashing() && ComponentManager::HasComponent<SunComponent>(entity))
        {
            const auto& cycle = DayNightCycle::GetSettings();
            drivenSun = cycle.TimeDriven || cycle.AutomaticLighting;
        }
        VisitLiveComponent<NameComponent>(archive, "name", entity);
        if (!drivenSun)
        {
            VisitLiveComponent<TransformComponent>(archive, "transform", entity);
        }
        VisitLiveComponent<ShaderComponent>(archive, "shader", entity);
        VisitLiveComponent<StaticModelComponent>(archive, "staticModel", entity);
        VisitLiveComponent<AnimationModelComponent>(archive, "animationModel", entity);
        if (!drivenSun)
        {
            VisitLiveComponent<LightComponent>(archive, "light", entity);
        }
        VisitLiveComponent<SunComponent>(archive, "sun", entity);
        VisitLiveComponent<ProceduralTerrainComponent>(archive, "terrain", entity);
        VisitLiveComponent<PlaneChunkComponent>(archive, "planeChunks", entity);
        VisitLiveComponent<ProceduralMotionComponent>(archive, "motion", entity);
        VisitLiveComponent<NiagaraComponent>(archive, "niagara", entity);
        // 使っていないシーンの保存結果とハッシュを変えないよう、ある場合だけ書く
        if (ComponentManager::HasComponent<GeometryGraphComponent>(entity))
        {
            VisitLiveComponent<GeometryGraphComponent>(archive, "geometryGraph", entity);
        }
        VisitLiveComponent<ScriptComponent>(archive, "script", entity);
        VisitLiveComponent<Science::NaturalScienceComponent>(archive, "naturalScience", entity);
        VisitLiveComponent<MaterialComponent>(archive, "material", entity);
        VisitLiveComponent<AABBComponent>(archive, "aabb", entity);
        VisitLiveComponent<SpriteComponent>(archive, "sprite", entity);
        VisitLiveComponent<MeshComponent>(archive, "mesh", entity);
        VisitLiveComponent<CameraComponent>(archive, "camera", entity);
        VisitLiveComponent<PostProcessComponent>(archive, "postProcess", entity);
        VisitLiveComponent<InputComponent>(archive, "input", entity);
        VisitLiveComponent<MoveComponent>(archive, "move", entity);
        VisitLiveComponent<PhysicsComponent>(archive, "physics", entity);
        VisitLiveComponent<TimelineComponent>(archive, "timeline", entity);
        VisitLiveComponent<OBBComponent>(archive, "obb", entity);
        VisitLiveComponent<LODComponent>(archive, "lod", entity);
        VisitLiveComponent<InstancingComponent>(archive, "instancing", entity);

        // プリミティブ・地形以外のメッシュは頂点そのものが形状。ハッシュでは頂点の代わりにジオメトリハッシュを使う
        if (ComponentManager::HasComponent<MeshComponent>(entity) &&
            !ComponentManager::HasComponent<ProceduralTerrainComponent>(entity))
        {
            auto& mesh = ComponentManager::GetComponentUnchecked<MeshComponent>(entity);
            if (mesh.PrimitiveType == 0)
            {
                if (archive.Hashing())
                {
                    archive.HashBytes(&mesh.GeometryHash, sizeof(mesh.GeometryHash));
                }
                else if (archive.Writing() && mesh.NaniteMesh && !mesh.NaniteMesh->CpuVertices.empty())
                {
                    const auto bytes = SceneVertexBytes(mesh.NaniteMesh->CpuVertices);
                    archive.Object("meshVertices", [&](SceneFile::Archive& v) {
                        int floatsPerVertex = 12;
                        v("floatsPerVertex", floatsPerVertex);
                        v.WriteBase64("data", bytes.data(), bytes.size());
                    });
                }
            }
        }
    }

    string ToUtf8(const filesystem::path& path)
    {
        const auto text = path.generic_u8string();
        return string(text.begin(), text.end());
    }

    wstring Utf8ToWide(const string& text)
    {
        if (text.empty())
        {
            return {};
        }
        const int length = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), nullptr, 0);
        wstring result(static_cast<size_t>(max(length, 0)), L'\0');
        if (length > 0)
        {
            MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), result.data(), length);
        }
        return result;
    }

    // 作業フォルダからの相対パス（日本語を含むパスも壊さないよう path のまま扱う）
    filesystem::path RelativeToWorkingDirectory(const filesystem::path& path)
    {
        error_code error;
        const filesystem::path relative = filesystem::relative(path, filesystem::current_path(error), error);
        return error || relative.empty() ? path.lexically_normal() : relative;
    }

    const char* kSaveChangesPopup = "シーンの変更を保存##SceneSaveChanges";
    const char* kSaveAsPopup = "名前を付けて保存##SceneSaveAs";
}

bool ImGuiManager::SceneTrackingAllowed()
{
    if (RenderingValidation::IsEnabled())
    {
        return false;
    }
    char validationMode[8]{};
    return !(GetEnvironmentVariableA("DX12_VALIDATION_MODE", validationMode, sizeof(validationMode)) > 0 &&
             atoi(validationMode) != 0);
}

bool ImGuiManager::IsSceneFile(const filesystem::path& path)
{
    string extension = path.extension().generic_string();
    transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char c) {
        return static_cast<char>(tolower(c));
    });
    return extension == SceneFile::kExtension;
}

string ImGuiManager::GetSceneDisplayName()
{
    return m_ScenePath.empty() ? string("Untitled") : ToUtf8(m_ScenePath.stem());
}

// シーンに属するエンティティ：Transformを持ち、エディターカメラではないもの（EntityID昇順）
vector<EntityID> ImGuiManager::CollectSceneEntities()
{
    const EntityID editorCamera = Camera::GetEditorCameraEntity();
    // Transform / TerrainChunk の追加・削除とエディターカメラが変わらない間は、前回の結果を使う
    // （毎回の全エンティティの走査と判定をやめる）。呼び出し側が結果を変更・保持しても影響しないよう、コピーを返す。
    static vector<EntityID> cached;
    static uint64_t cachedTransformStamp = UINT64_MAX;
    static uint64_t cachedTerrainStamp = UINT64_MAX;
    static EntityID cachedCamera = g_kINVALID_ENTITY;
    const uint64_t transformStamp = World::GetViewStamp<TransformComponent>();
    const uint64_t terrainStamp = World::GetViewStamp<TerrainChunkComponent>();
    if (transformStamp != cachedTransformStamp || terrainStamp != cachedTerrainStamp || editorCamera != cachedCamera)
    {
        cached.clear();
        for (EntityID entity : World::GetView<TransformComponent>()) // EntityID昇順
        {
            if (entity != editorCamera && !ComponentManager::HasComponent<TerrainChunkComponent>(entity))
            {
                cached.push_back(entity);
            }
        }
        cachedTransformStamp = transformStamp;
        cachedTerrainStamp = terrainStamp;
        cachedCamera = editorCamera;
    }
    return cached;
}

uint64_t ImGuiManager::ComputeSceneHash()
{
    uint64_t hash = 1469598103934665603ull;
    const vector<EntityID> entities = CollectSceneEntities();
    unordered_map<EntityID, EntityID> fileIds;
    fileIds.reserve(entities.size());
    for (size_t i = 0; i < entities.size(); ++i)
    {
        fileIds[entities[i]] = static_cast<EntityID>(i);
    }
    SceneFile::Archive archive(hash);
    archive.EntityMap = &fileIds;
    const uint64_t count = entities.size();
    archive.HashBytes(&count, sizeof(count));
    for (EntityID entity : entities)
    {
        VisitLiveEntity(archive, entity);
    }
    return hash;
}

namespace
{
    // 高速保存：Json::Value の木を作らず、文字列へ直接書き出す（Archive の Stream モード）
    string StreamSceneJson(const vector<EntityID>& entities, const unordered_map<EntityID, EntityID>& fileIds,
                           void (*visit)(SceneFile::Archive&, EntityID))
    {
        string out;
        out.reserve(entities.size() * 640 + 256);
        out.append("{\"format\":\"DX12Scene\",\"version\":");
        out.append(to_string(SceneFile::kVersion));
        out.append(",\"entities\":[");
        for (size_t index = 0; index < entities.size(); ++index)
        {
            if (index)
            {
                out.push_back(',');
            }
            out.append("{\"id\":");
            out.append(to_string(fileIds.at(entities[index])));
            string body;
            SceneFile::Archive archive(body);
            archive.EntityMap = &fileIds;
            visit(archive, entities[index]);
            if (!body.empty())
            {
                out.push_back(',');
                out.append(body);
            }
            out.push_back('}');
            out.push_back('\n'); // 1 エンティティ 1 行（差分ツールで見やすく）
        }
        out.append("]}\n");
        return out;
    }

    // ---- 決定論的な差分保存
    //   出力は「シーンの状態」だけで決まる（同じ状態なら毎回バイト単位で同じファイル。キャッシュの有無・スレッド数に依存しない）
    //   ・エンティティは EntityID 昇順、ファイル内 ID は 0 からの連番、キーは Visit の順、数値は最短往復表現
    //   ・エンティティごとの書き出し結果を、内容のハッシュ（参照先のファイル内 ID も含む）をキーに再利用する
    //   ・並列に作ってもエンティティの順に連結するので、出力は 1 スレッドと同じ
    //   ・昼夜サイクルが動かす太陽はハッシュが位置を見ないので、毎回書き出す
    struct EntityRecordCache
    {
        uint64_t Hash = 0;
        EntityID FileId = 0;
        bool Valid = false;
        string Body; // {"id":N, の後ろから } の手前まで（コンポーネント部分）
    };

    vector<EntityRecordCache> g_RecordCache;
    constexpr uint64_t kRecordFormat = 1; // 書き出し形式を変えたら上げる（古いキャッシュを使わない）

    bool IsDrivenSun(EntityID entity)
    {
        if (!ComponentManager::HasComponent<SunComponent>(entity))
        {
            return false;
        }
        const auto& cycle = DayNightCycle::GetSettings();
        return cycle.TimeDriven || cycle.AutomaticLighting;
    }

    uint64_t HashEntityRecord(EntityID entity, EntityID fileId, const unordered_map<EntityID, EntityID>& fileIds)
    {
        uint64_t hash = 1469598103934665603ull ^ (kRecordFormat * 0x9e3779b97f4a7c15ull);
        SceneFile::Archive archive(hash);
        archive.EntityMap = &fileIds;
        archive.HashBytes(&fileId, sizeof(fileId));
        VisitLiveEntity(archive, entity);
        return hash;
    }

    void StreamEntityBody(EntityID entity, const unordered_map<EntityID, EntityID>& fileIds, string& out)
    {
        out.clear();
        SceneFile::Archive archive(out);
        archive.EntityMap = &fileIds;
        VisitLiveEntity(archive, entity);
    }

    struct DeterministicSaveStats
    {
        size_t Reused = 0;
        size_t Written = 0;
    };

    string StreamSceneDeterministic(const vector<EntityID>& entities, const unordered_map<EntityID, EntityID>& fileIds,
                                    DeterministicSaveStats& stats)
    {
        // キャッシュは EntityID で引く（並列に書くので先に大きさを確保する）
        EntityID maxEntity = 0;
        for (EntityID entity : entities)
        {
            maxEntity = (std::max)(maxEntity, entity);
        }
        if (g_RecordCache.size() <= maxEntity)
        {
            g_RecordCache.resize(static_cast<size_t>(maxEntity) + 1);
        }

        // エンティティを塊に分けて並列に処理（各塊は自分の担当エンティティのキャッシュだけを読み書きする）
        const size_t count = entities.size();
        const size_t workers =
            (std::max)(size_t(1), (std::min)(size_t(std::thread::hardware_concurrency()), count / 256 + 1));
        vector<size_t> reused(workers, 0);
        auto work = [&](size_t worker) {
            const size_t first = count * worker / workers;
            const size_t last = count * (worker + 1) / workers;
            for (size_t index = first; index < last; ++index)
            {
                const EntityID entity = entities[index];
                const EntityID fileId = static_cast<EntityID>(index);
                auto& cache = g_RecordCache[entity];
                if (IsDrivenSun(entity))
                {
                    StreamEntityBody(entity, fileIds, cache.Body);
                    cache.Valid = false;
                    continue;
                }
                const uint64_t hash = HashEntityRecord(entity, fileId, fileIds);
                if (cache.Valid && cache.Hash == hash && cache.FileId == fileId)
                {
                    ++reused[worker];
                    continue;
                }
                StreamEntityBody(entity, fileIds, cache.Body);
                cache.Hash = hash;
                cache.FileId = fileId;
                cache.Valid = true;
            }
        };
        vector<std::future<void>> tasks;
        for (size_t worker = 1; worker < workers; ++worker)
        {
            tasks.push_back(std::async(std::launch::async, work, worker));
        }
        work(0);
        for (auto& task : tasks)
        {
            task.get();
        }
        for (size_t value : reused)
        {
            stats.Reused += value;
        }
        stats.Written = count - stats.Reused;

        // エンティティの順に連結（ここが出力の順序を決める唯一の場所）
        size_t total = 64;
        for (EntityID entity : entities)
        {
            total += g_RecordCache[entity].Body.size() + 24;
        }
        string out;
        out.reserve(total);
        out.append("{\"format\":\"DX12Scene\",\"version\":");
        out.append(to_string(SceneFile::kVersion));
        out.append(",\"entities\":[");
        for (size_t index = 0; index < count; ++index)
        {
            if (index)
            {
                out.push_back(',');
            }
            out.append("{\"id\":");
            out.append(to_string(index));
            const string& body = g_RecordCache[entities[index]].Body;
            if (!body.empty())
            {
                out.push_back(',');
                out.append(body);
            }
            out.push_back('}');
            out.push_back('\n');
        }
        out.append("]}\n");
        return out;
    }

    // ---- 非同期保存（文字列化 + 一時ファイル + 置き換え）
    struct SaveResult
    {
        bool Success = false;
        string Path;
        double Milliseconds = 0.0;
    };

    std::future<SaveResult> g_PendingSave;
    std::mutex g_SaveFileMutex; // 同じファイルへの書き込みを直列化

    // 変更判定のハッシュを複数フレームに分けて計算する（以前は 0.25 秒ごとに全エンティティを 1 フレームで処理し、
    // 数千オブジェクトのシーンで定期的にフレームが引っかかっていた）
    struct IncrementalSceneHash
    {
        vector<EntityID> Entities;
        unordered_map<EntityID, EntityID> FileIds;
        unordered_map<EntityID, EntityID> Identity;
        uint64_t Hash = 0;
        size_t Next = 0;
        bool Active = false;
        bool MapsValid = false;

        void SetEntities(vector<EntityID> entities);
    };

    IncrementalSceneHash g_TrackingHash;

    // ---- 変更点の可視化（独自 QOL）：保存時点のエンティティごとの記録と、今のハッシュ
    //  参照先は EntityID のまま（恒等写像）で書き出すので、ほかのエンティティの追加・削除で差分が出ない
    unordered_map<EntityID, uint64_t> g_EntityHashes;   // 今の内容（変更判定の周回ごとに更新）
    unordered_map<EntityID, uint64_t> g_BaselineHashes; // 保存 / 読み込み時点
    unordered_map<EntityID, string> g_BaselineBodies;   // 保存 / 読み込み時点の記録（元に戻す / 差分の表示に使う）
    bool g_BaselineValid = false;
    bool g_BaselineStale = true;

    uint64_t HashEntityStable(EntityID entity, const unordered_map<EntityID, EntityID>& identity)
    {
        uint64_t hash = 1469598103934665603ull;
        SceneFile::Archive archive(hash);
        archive.EntityMap = &identity;
        VisitLiveEntity(archive, entity);
        return hash;
    }

    unordered_map<EntityID, EntityID> MakeIdentityMap(const vector<EntityID>& entities)
    {
        unordered_map<EntityID, EntityID> identity;
        identity.reserve(entities.size());
        for (EntityID entity : entities)
        {
            identity[entity] = entity;
        }
        return identity;
    }

    void IncrementalSceneHash::SetEntities(vector<EntityID> entities)
    {
        // ID の並びだけで両方の対応表が決まる。ID が再利用されても生存判定と内容の読み取りは毎回行う。
        if (MapsValid && Entities == entities)
        {
            return;
        }
        // 再構築中にメモリ確保が失敗した場合、途中までの対応表は再利用しない。
        MapsValid = false;
        FileIds.clear();
        FileIds.reserve(entities.size());
        for (size_t i = 0; i < entities.size(); ++i)
        {
            FileIds[entities[i]] = static_cast<EntityID>(i);
        }
        Identity = MakeIdentityMap(entities);
        Entities = std::move(entities);
        MapsValid = true;
    }

    void CaptureChangeBaseline(const IncrementalSceneHash& tracking)
    {
        const auto& entities = tracking.Entities;
        const auto& identity = tracking.Identity;
        g_BaselineHashes.clear();
        g_BaselineBodies.clear();
        g_BaselineHashes.reserve(entities.size());
        g_BaselineBodies.reserve(entities.size());
        for (EntityID entity : entities)
        {
            if (!Registry::IsAlive(entity))
            {
                continue;
            }
            const uint64_t hash = HashEntityStable(entity, identity);
            g_BaselineHashes[entity] = hash;
            g_EntityHashes[entity] = hash;
            StreamEntityBody(entity, identity, g_BaselineBodies[entity]);
        }
        g_BaselineValid = true;
        g_BaselineStale = false;
    }

    bool ParseEntityBody(const string& body, Json::Value& out)
    {
        const string text = "{" + body + "}";
        Json::CharReaderBuilder builder;
        std::unique_ptr<Json::CharReader> reader(builder.newCharReader());
        string errors;
        return reader->parse(text.data(), text.data() + text.size(), &out, &errors) && out.isObject();
    }

    bool g_SavedHashPending = false;
    uint64_t g_SavedHashRevision = 0;
    constexpr size_t kHashEntitiesPerFrame = 768;

    SaveResult WriteSceneFile(string contents, filesystem::path path, string displayPath, bool replaceExisting = true)
    {
        const auto begin = std::chrono::steady_clock::now();
        SaveResult result;
        result.Path = std::move(displayPath);
        std::lock_guard<std::mutex> lock(g_SaveFileMutex);
        error_code error;
        filesystem::path temporary = path;
        if (replaceExisting)
        {
            temporary += L".tmp";
        }
        else
        {
            // All calls are under g_SaveFileMutex; don't reuse a stale sibling staging file.
            static uint64_t nextPrefabSave = 0;
            temporary = path.parent_path() / (L".prefab-create-" + to_wstring(GetCurrentProcessId()) + L"-" +
                                               to_wstring(++nextPrefabSave) + L".tmp");
            if (filesystem::exists(temporary, error) || error)
            {
                return result;
            }
        }
        {
            ofstream file(temporary, ios::binary | ios::trunc);
            if (!file)
            {
                return result;
            }
            file.write(contents.data(), static_cast<streamsize>(contents.size()));
            file.close();
            if (!file)
            {
                filesystem::remove(temporary, error);
                return result;
            }
        }
        // 置き換えは原子的（途中で落ちても古いファイルか新しいファイルのどちらかが残る）。
        // WRITE_THROUGH（ディスクへの物理書き出し待ち）は数百 ms〜秒かかるので使わない
        const DWORD flags = replaceExisting ? MOVEFILE_REPLACE_EXISTING : 0;
        if (!MoveFileExW(temporary.c_str(), path.c_str(), flags))
        {
            filesystem::remove(temporary, error);
            return result;
        }
        result.Success = true;
        result.Milliseconds = std::chrono::duration<double, milli>(std::chrono::steady_clock::now() - begin).count();
        return result;
    }

    void VisitLiveEntityThunk(SceneFile::Archive& archive, EntityID entity)
    {
        VisitLiveEntity(archive, entity);
    }
}

string ImGuiManager::SerializeScene()
{
    const vector<EntityID> entities = CollectSceneEntities();
    unordered_map<EntityID, EntityID> fileIds;
    fileIds.reserve(entities.size());
    for (size_t i = 0; i < entities.size(); ++i)
    {
        fileIds[entities[i]] = static_cast<EntityID>(i);
    }
    return StreamSceneJson(entities, fileIds, VisitLiveEntityThunk);
}

// 保存中の非同期書き込みが終わっていればログを出す（毎フレーム）。wait = true なら終わるまで待つ
void ImGuiManager::PollPendingSceneSave(bool wait)
{
    if (!g_PendingSave.valid())
    {
        return;
    }
    if (!wait && g_PendingSave.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
    {
        return;
    }
    bool saved = false;
    try
    {
        const SaveResult result = g_PendingSave.get();
        saved = result.Success;
        if (saved)
        {
            AddLog("シーンを保存: %s（書き込み %.0f ms・バックグラウンド）", result.Path.c_str(), result.Milliseconds);
        }
        else
        {
            AddLog("シーンの保存に失敗しました: %s", result.Path.c_str());
        }
    }
    catch (const std::exception& error)
    {
        AddLog("シーンの保存に失敗しました: %s", error.what());
    }

    if (saved && m_EditRevision == g_SavedHashRevision)
    {
        return;
    }

    // 書き込み失敗や保存中の追加編集を、次の分割ハッシュや読込直後の安定待ちで消さない。
    g_SavedHashPending = false;
    m_SceneSettleUntil = 0.0;
    m_SceneSavedHash = 0;
    if (m_ExecuteSceneAction)
    {
        m_ExecuteSceneAction = false;
        m_PendingSceneAction = SceneAction::None;
        m_PendingScenePath.clear();
        AddLog("未保存の変更があるため、シーンの切り替えまたは終了を中止しました");
    }
}

bool ImGuiManager::SaveScene(const filesystem::path& path)
{
    if (ProjectManager::IsPlaying())
    {
        AddLog("再生中はシーンを保存できません。停止してから保存してください");
        return false;
    }
    // 負荷削減：メインスレッドでは ECS の読み取り（JSON の木を作る）と変更判定のハッシュだけを行い、
    // 文字列化・ファイル書き込み・ディスクへの書き出し待ちは別スレッドで行う（以前は全部メインスレッドで数秒止まっていた）
    const auto begin = std::chrono::steady_clock::now();
    PollPendingSceneSave(true); // 前の保存が残っていれば先に終わらせる（順序を守る）
    error_code error;
    if (path.has_parent_path())
    {
        filesystem::create_directories(path.parent_path(), error);
    }
    const vector<EntityID> entities = CollectSceneEntities();
    unordered_map<EntityID, EntityID> fileIds;
    fileIds.reserve(entities.size());
    for (size_t i = 0; i < entities.size(); ++i)
    {
        fileIds[entities[i]] = static_cast<EntityID>(i);
    }
    DeterministicSaveStats saveStats;
    string contents = StreamSceneDeterministic(entities, fileIds, saveStats);
    // 検証（環境変数 DX12_VERIFY_SAVE=1）：キャッシュを使わない書き出しとバイト単位で比較
    char verify[8]{};
    if (GetEnvironmentVariableA("DX12_VERIFY_SAVE", verify, sizeof(verify)) > 0 && atoi(verify) != 0)
    {
        const string reference = StreamSceneJson(entities, fileIds, VisitLiveEntityThunk);
        AddLog(reference == contents ? "保存の検証: 一致（%zu bytes）" : "保存の検証: 不一致！（%zu bytes）",
               contents.size());
    }
    m_ScenePath = RelativeToWorkingDirectory(path);
    g_PendingSave = std::async(std::launch::async, WriteSceneFile, std::move(contents), path, ToUtf8(m_ScenePath), true);
    // 変更判定の基準は、保存直後から始める分割ハッシュの結果を使う（ここで全エンティティをハッシュしない）。
    // 結果が出るまでは「保存済み」と表示し、その間に編集されたら基準を更新しない（= 未保存 * に戻る）
    g_SavedHashPending = true;
    g_SavedHashRevision = m_EditRevision;
    g_TrackingHash.Active = false;
    m_SceneNextHashTime = 0.0;
    m_SceneSavedHash = m_SceneCurrentHash;
    SaveProjectSettings(); // cfg の scene= を更新
    AddLog("シーンを保存中: %s（メインスレッド %.0f ms・再利用 %zu / 書き出し %zu）", ToUtf8(m_ScenePath).c_str(),
           std::chrono::duration<double, milli>(std::chrono::steady_clock::now() - begin).count(), saveStats.Reused,
           saveStats.Written);
    return true;
}

bool ImGuiManager::DestroySceneEntities()
{
    PollPendingSceneSave(true);
    // 旧シーンの GPU リソースを解放する前に一度だけ待つ。失敗時は選択・履歴も残す。
    if (!GraphicsDevice::WaitForGpuIdle())
    {
        AddLog("GPU の同期に失敗したため、シーンの切り替えを中止しました");
        return false;
    }
    // Opening or creating a scene keeps the editor camera ID, even for an empty scene.
    // Cut once after the old scene's fence succeeds, not on every restored object.
    ++m_FieldGraphSceneEpoch;
    Camera::NotifyCut();
    EditorVisibility::Clear();
    g_TrackingHash.Active = false; // 途中の変更判定は捨てる（エンティティが入れ替わるため）
    g_RecordCache.clear();         // 別のシーンの書き出し結果は使わない（ハッシュで弾かれるが、メモリを解放する）
    GeometryGraphRuntime::Shutdown();
    ProceduralScene::ShutdownTerrainChunks();
    if (ProjectManager::IsPlaying())
    {
        ProjectManager::Stop();
    }
    CancelRename();
    m_SelectedEntity = g_kINVALID_ENTITY;
    m_LastPickCandidates.clear();
    m_SelectedEntities.clear();
    m_EntitySelectionAnchor = g_kINVALID_ENTITY;
    m_UndoStack.clear();
    m_RedoStack.clear();
    m_HasPendingUndo = false;
    m_PendingUndo = {};
    primitiveCreation = {};
    // コードで作られたタイムライン（Director）は破棄するエンティティを参照しているため、一緒に破棄する
    TimeLineSystem::Clear();
    Registry::DestroySceneEntities(CollectSceneEntities());
    return true;
}

void ImGuiManager::RestoreLoadedEntityAfterGpuIdle(EntityID entity, Json::Value& record,
                                                   const unordered_map<EntityID, EntityID>& entityMap)
{
    EntitySnapshot snapshot{};
    snapshot.Entity = entity;
    snapshot.WasAlive = true;
    SceneFile::Archive archive(SceneFile::Mode::Read, record);
    archive.EntityMap = &entityMap;
    SceneFile::Component(archive, "name", snapshot.HasName, snapshot.Name);
    SceneFile::Component(archive, "transform", snapshot.HasTransform, snapshot.Transform);
    SceneFile::Component(archive, "shader", snapshot.HasShader, snapshot.Shader);
    SceneFile::Component(archive, "staticModel", snapshot.HasStaticModel, snapshot.StaticModel);
    SceneFile::Component(archive, "animationModel", snapshot.HasAnimationModel, snapshot.AnimationModel);
    SceneFile::Component(archive, "light", snapshot.HasLight, snapshot.Light);
    SceneFile::Component(archive, "sun", snapshot.HasSun, snapshot.Sun);
    SceneFile::Component(archive, "terrain", snapshot.HasProceduralTerrain, snapshot.ProceduralTerrain);
    SceneFile::Component(archive, "planeChunks", snapshot.HasPlaneChunk, snapshot.PlaneChunk);
    SceneFile::Component(archive, "motion", snapshot.HasProceduralMotion, snapshot.ProceduralMotion);
    SceneFile::Component(archive, "niagara", snapshot.HasNiagara, snapshot.Niagara);
    SceneFile::Component(archive, "geometryGraph", snapshot.HasGeometryGraph, snapshot.GeometryGraph);
    SceneFile::Component(archive, "script", snapshot.HasScript, snapshot.Script);
    SceneFile::Component(archive, "naturalScience", snapshot.HasNaturalScience, snapshot.NaturalScience);
    SceneFile::Component(archive, "material", snapshot.HasMaterial, snapshot.Material);
    SceneFile::Component(archive, "aabb", snapshot.HasAabb, snapshot.Aabb);
    SceneFile::Component(archive, "sprite", snapshot.HasSprite, snapshot.Sprite);
    SceneFile::Component(archive, "mesh", snapshot.HasMesh, snapshot.Mesh);
    SceneFile::Component(archive, "camera", snapshot.HasCamera, snapshot.Camera);
    SceneFile::Component(archive, "postProcess", snapshot.HasPostProcess, snapshot.PostProcess);
    SceneFile::Component(archive, "input", snapshot.HasInput, snapshot.Input);
    SceneFile::Component(archive, "move", snapshot.HasMove, snapshot.Move);
    SceneFile::Component(archive, "physics", snapshot.HasPhysics, snapshot.Physics);
    SceneFile::Component(archive, "timeline", snapshot.HasTimeline, snapshot.Timeline);
    SceneFile::Component(archive, "obb", snapshot.HasObb, snapshot.Obb);
    SceneFile::Component(archive, "lod", snapshot.HasLod, snapshot.Lod);
    if (!snapshot.HasTransform)
    {
        snapshot.HasTransform = true; // シーンのエンティティは必ずTransformを持つ
    }
    snapshot.Transform.IsDirty = true;
    snapshot.Transform.HasPreviousWorld = false;
    ApplySnapshotAfterGpuIdle(snapshot);

    bool hasInstancing = false;
    InstancingComponent instancing{};
    SceneFile::Component(archive, "instancing", hasInstancing, instancing);
    if (hasInstancing)
    {
        ComponentManager::AddComponent(entity, ComponentType::INSTANCING);
        ComponentManager::GetComponentUnchecked<InstancingComponent>(entity) = instancing;
    }
    RebuildLoadedEntity(entity, record);
}

void ImGuiManager::RebuildLoadedEntity(EntityID entity, const Json::Value& record)
{

    if (ComponentManager::HasComponent<StaticModelComponent>(entity))
    {
        auto& model = ComponentManager::GetComponentUnchecked<StaticModelComponent>(entity);
        model.ModelId =
            model.ModelPath.empty() ? -1 : ModelManager::LoadStaticModel(model.ModelPath.c_str(), model.IsConvert);
        if (model.ModelId < 0)
        {
            AddLog("シーン: モデルを読み込めません: %s", model.ModelPath.c_str());
        }
        else if (!record.isMember("aabb") && ComponentManager::HasComponent<AABBComponent>(entity))
        {
            if (auto* resource = ModelManager::GetStaticModel(model.ModelId))
            {
                auto& bounds = ComponentManager::GetComponentUnchecked<AABBComponent>(entity);
                bounds.Center = resource->GetAabbCenter();
                bounds.Extents = resource->GetAabbExtents();
            }
        }
    }

    if (ComponentManager::HasComponent<AnimationModelComponent>(entity))
    {
        auto& animation = ComponentManager::GetComponentUnchecked<AnimationModelComponent>(entity);
        animation.ModelId = animation.ModelPath.empty()
                                ? -1
                                : ModelManager::LoadAnimModel(animation.ModelPath.c_str(), animation.IsConvert);
        if (animation.ModelId >= 0 && animation.UseIndependentPose)
        {
            auto instance = make_unique<AnimationModelResource>();
            TextureManager::BeginTextureLoading();
            const bool loaded = instance->LoadPoseInstance(*ModelManager::GetAnimModel(animation.ModelId),
                                                           GraphicsDevice::GetDevice(), false);
            TextureManager::EndTextureLoading();
            animation.ModelId =
                loaded ? ModelManager::RegisterAnimModelInstance(move(instance), animation.PoseOwner) : -1;
        }
        if (animation.ModelId < 0)
        {
            AddLog("シーン: アニメーションモデルを読み込めません: %s", animation.ModelPath.c_str());
        }
        else
        {
            const size_t count = min(animation.AnimationPaths.size(), animation.Animations.size());
            for (size_t i = 0; i < count; ++i)
            {
                if (!ModelManager::LoadAnimation(animation.ModelId, animation.AnimationPaths[i].c_str(),
                                                 animation.Animations[i].c_str()))
                {
                    AddLog("シーン: アニメーションを読み込めません: %s", animation.AnimationPaths[i].c_str());
                }
            }
            const bool playing = animation.IsPlaying;
            vector<string> layers;
            for (const auto& layer : animation.ActiveAnimationLayers)
            {
                layers.push_back(layer.AnimationName);
            }
            if (playing && !layers.empty())
            {
                Animator::Play(animation, layers);
            }
            else if (playing && !animation.CurrentAnimation.empty())
            {
                Animator::Play(animation, animation.CurrentAnimation);
            }
        }
    }

    if (ComponentManager::HasComponent<MeshComponent>(entity))
    {
        auto& mesh = ComponentManager::GetComponentUnchecked<MeshComponent>(entity);
        if (ComponentManager::HasComponent<ProceduralTerrainComponent>(entity))
        {
            const auto settings = ComponentManager::GetComponentUnchecked<ProceduralTerrainComponent>(entity).Settings;
            if (ProceduralScene::GenerateTerrain(settings, entity) == g_kINVALID_ENTITY)
            {
                AddLog("シーン: 地形を生成できません");
            }
        }
        else if (mesh.PrimitiveType != 0)
        {
            VertexResource resource{};
            resource.entityid = entity;
            resource.objectType = static_cast<ObjectType>(mesh.PrimitiveType);
            resource.color = static_cast<Color>(mesh.PrimitiveColor);
            PrimitiveSettings settings;
            settings.Radius = mesh.PrimitiveRadius;
            settings.Height = mesh.PrimitiveHeight;
            settings.Width = mesh.PrimitiveWidth;
            settings.Depth = mesh.PrimitiveDepth;
            settings.Segments = mesh.PrimitiveSegments;
            settings.Rings = mesh.PrimitiveRings;
            settings.FaceDivisions = mesh.PrimitiveFaceDivisions;
            PrimitiveGeometry::CreateObjectVertex(resource, settings);
        }
        else if (record.isMember("meshVertices") && record["meshVertices"]["data"].isString())
        {
            const auto& payload = record["meshVertices"];
            const int floatsPerVertex = payload.get("floatsPerVertex", 12).asInt();
            // JSON が所有する文字列をこの場で復号する。途中の NUL も元の asString() と同じく長さに含める。
            const char* first = nullptr;
            const char* last = nullptr;
            std::string_view encoded;
            if (payload["data"].getString(&first, &last))
            {
                encoded = std::string_view(first, static_cast<size_t>(last - first));
            }
            vector<Vertex> vertices;
            if (floatsPerVertex == 12 && DecodeSceneVertices(encoded, vertices))
            {
                if (!PrimitiveGeometry::UploadVertices(entity, vertices))
                {
                    AddLog("シーン: メッシュを復元できません #%u", entity);
                }
            }
        }
    }

    if (ComponentManager::HasComponent<SpriteComponent>(entity))
    {
        const auto& sprite = ComponentManager::GetComponentUnchecked<SpriteComponent>(entity);
        if (sprite.SourceShape != 0)
        {
            VertexResource resource{};
            resource.entityid = entity;
            resource.shapetype = static_cast<ShapeType>(sprite.SourceShape);
            resource.radius = sprite.SourceRadius;
            resource.color = static_cast<Color>(sprite.SourceColor);
            PrimitiveGeometry::CreateSpriteVertex(resource);
        }
    }

    if (ComponentManager::HasComponent<MaterialComponent>(entity))
    {
        auto& material = ComponentManager::GetComponentUnchecked<MaterialComponent>(entity);
        if (!material.TexturePath.empty())
        {
            material.TextureID = TextureManager::LoadTexture(material.TexturePath.c_str());
        }
        else if (material.UseTexture)
        {
            material.TextureID = TextureManager::GetDefaultTextureIndex();
        }
        if (!material.NormalMapPath.empty())
        {
            material.NormalMapID = TextureManager::LoadNormalTexture(material.NormalMapPath.c_str());
        }
        if (!material.MeshShadingOverrides.empty())
        {
            ApplyMeshShadingOverridesToModel(entity);
        }
    }

    if (ComponentManager::HasComponent<CameraComponent>(entity))
    {
        const auto& camera = ComponentManager::GetComponentUnchecked<CameraComponent>(entity);
        if (camera.IsGameCamera && camera.IsMainGameCamera)
        {
            Camera::SetMainGameCamera(entity);
        }
    }
    GpuSceneChanges::Notify(entity);
}

bool ImGuiManager::LoadScene(const filesystem::path& path)
{
    return LoadSceneWithOutcome(path) == SceneLoadResult::Complete;
}

ImGuiManager::SceneLoadResult ImGuiManager::LoadSceneWithOutcome(const filesystem::path& path)
{
    using Clock = std::chrono::steady_clock;
    const auto begin = Clock::now();
    ifstream stream(path, ios::binary);
    if (!stream)
    {
        AddLog("シーンを開けません: %s", ToUtf8(path).c_str());
        return SceneLoadResult::Rejected;
    }
    Json::Value root;
    Json::CharReaderBuilder reader;
    reader["collectComments"] = false;
    string parseError;
    bool parseOk = false;
    try
    {
        parseOk = SceneFile::ParseJsonInput(stream, reader, root, parseError);
    }
    catch (const Json::Exception& error)
    {
        // JsonCpp throws instead of returning false when nesting exceeds its stack limit.
        parseError = error.what();
    }
    const Json::Value& scene = root;
    if (!parseOk || !scene.isObject() || scene["format"] != "DX12Scene" || !scene["entities"].isArray())
    {
        AddLog("シーンファイルが不正です: %s %s", ToUtf8(path).c_str(), parseError.c_str());
        return SceneLoadResult::Rejected;
    }
    const auto& version = scene["version"]; // Missing and explicit null both convert to zero.
    if (!version.isConvertibleTo(Json::intValue))
    {
        AddLog("シーンファイルが不正です: version を整数に変換できません");
        return SceneLoadResult::Rejected;
    }
    if (const int fileVersion = version.asInt(); fileVersion > SceneFile::kVersion)
    {
        AddLog("新しい形式のシーンです（version %d）。読める項目だけ読み込みます", fileVersion);
    }
    const auto parsed = Clock::now();
    const Json::Value& records = scene["entities"];
    const auto recordCount = records.size();
    if (recordCount + CollectSceneEntities().size() > g_kMAX_ENTITIES)
    {
        AddLog("シーンのエンティティ数が上限を超えています");
        return SceneLoadResult::Rejected;
    }
    // Validate the empty-scene flag before tearing down the current scene.
    bool createDefaults = false;
    if (recordCount == 0)
    {
        const auto& flag = scene["createDefaults"];
        if (!flag.isConvertibleTo(Json::booleanValue))
        {
            AddLog("シーンファイルが不正です: createDefaults を真偽値に変換できません");
            return SceneLoadResult::Rejected;
        }
        createDefaults = flag.asBool();
    }

    // 現在のシーンを破棄する前にエンティティ表全体を検証する。ファイル ID が重複していたり
    // 不正だったりすると参照の再割り当てが曖昧になり、従来は ModelTest の
    // 実行時リソースが一部だけ再構築された状態で残ることがあった。
    unordered_map<EntityID, EntityID> idMap;
    idMap.reserve(recordCount);
    vector<EntityID> fileIds;
    fileIds.reserve(recordCount);
    // JsonCpp stores array entries in a map. Walk it in order, rejecting gaps at the first missing index.
    Json::ArrayIndex nextIndex = 0;
    for (auto row = records.begin(), end = records.end(); row != end; ++row)
    {
        const Json::ArrayIndex i = nextIndex++;
        if (row.index() != i || !row->isObject())
        {
            AddLog("シーンファイルが不正です: entities[%u] がオブジェクトではありません", i);
            return SceneLoadResult::Rejected;
        }
        const Json::Value& id = (*row)["id"];
        if (!id.isNull() && !id.isUInt())
        {
            AddLog("シーンファイルが不正です: entities[%u].id が不正です", i);
            return SceneLoadResult::Rejected;
        }
        const EntityID fileId = id.isUInt() ? id.asUInt() : static_cast<EntityID>(i);
        if (fileId == g_kINVALID_ENTITY || !idMap.emplace(fileId, g_kINVALID_ENTITY).second)
        {
            AddLog("シーンファイルが不正です: entity id %u が無効または重複しています", fileId);
            return SceneLoadResult::Rejected;
        }
        fileIds.push_back(fileId);
    }

    // 静的モデルのベイクを並列に先読みする（エンティティの破棄・ID の確保と並行してファイルを読む）
    {
        vector<pair<string, bool>> models;
        for (auto row = records.begin(), end = records.end(); row != end; ++row)
        {
            const auto& model = (*row)["staticModel"];
            if (!model.isObject())
            {
                continue;
            }
            const auto& modelPath = model["path"];
            if (!modelPath.isString())
            {
                continue;
            }
            // Absent means true, explicit null means false. Don't copy a malformed subtree to check its type.
            const auto* convert = model.find("convert");
            if (convert && !convert->isConvertibleTo(Json::booleanValue))
            {
                AddLog("シーンファイルが不正です: entities[%u].staticModel.convert を真偽値に変換できません",
                       row.index());
                return SceneLoadResult::Rejected;
            }
            models.emplace_back(modelPath.asString(), !convert || convert->asBool());
        }
        ModelManager::PrefetchStaticModels(models);
    }

    const auto beforeRelease = Clock::now();
    const auto firstIdleSignal = GraphicsDevice::GetIdleSignalCount();
    if (!DestroySceneEntities())
    {
        ModelManager::EndStaticModelPrefetch();
        return SceneLoadResult::Rejected;
    }
    // 旧シーンの破棄後は、復元が途中で失敗しても Ctrl+S で元のファイルを上書きしない。
    m_ScenePath.clear();
    const auto released = Clock::now();
    const auto markPartialSceneUnsaved = [] {
        m_SceneTracking = SceneTrackingAllowed();
        g_BaselineValid = false;
        g_BaselineStale = false;
        g_EntityHashes.clear();
        g_BaselineHashes.clear();
        g_BaselineBodies.clear();
        g_SavedHashPending = false;
        m_SceneSavedHash = 0;
        // Mark unsaved immediately, even before the first incremental hash of the session.
        if (m_SceneCurrentHash == 0)
        {
            m_SceneCurrentHash = 1;
        }
        m_SceneSettleUntil = 0.0;
        m_SceneNextHashTime = 0.0;
        EditorQol::OnSceneChanged();
    };

    // 1回目：ID を確保（カメラの追従対象やタイムラインの参照を付け替えるため）
    for (EntityID fileId : fileIds)
    {
        idMap.at(fileId) = World::CreateEntity().GetID();
    }

    // 旧シーンは同期・破棄済み。新規の空エンティティを一度ずつ復元するだけなので、
    // すでに復元した別のエンティティのアップロードをここで直列化しない。
    auto& mutableRecords = root["entities"]; // 読み込み用 Archive は非 const 参照を取る。JSON 木を複製しない。
    Json::ArrayIndex restored = 0;
    for (auto row = mutableRecords.begin(), end = mutableRecords.end(); row != end; ++row)
    {
        const Json::ArrayIndex i = row.index();
        const EntityID entity = idMap.at(fileIds[i]);
        if (entity == g_kINVALID_ENTITY)
        {
            continue;
        }
        try
        {
            RestoreLoadedEntityAfterGpuIdle(entity, *row, idMap);
            ++restored;
            continue;
        }
        catch (const std::exception& error)
        {
            AddLog("シーン: entity #%u の復元を中止しました: %s", entity, error.what());
        }
        catch (...)
        {
            AddLog("シーン: entity #%u の復元中に不明な例外が発生しました", entity);
        }
        // 部分的にアップロードしたリソースを破棄する場合は、改めて同期する。
        if (!GraphicsDevice::WaitForGpuIdle())
        {
            // 復元途中のエンティティは GPU リソースを持ち得るので触らない。
            // ID を確保しただけの後続エンティティだけを回収する。
            for (Json::ArrayIndex j = i + 1; j < recordCount; ++j)
            {
                World::DestroyEntity(Entity(idMap.at(fileIds[j])));
            }
            ModelManager::EndStaticModelPrefetch();
            markPartialSceneUnsaved();
            AddLog("シーン復元中の GPU 同期に失敗しました（復元 %u/%u）。保存する場合は別名で保存してください",
                   restored, recordCount);
            return SceneLoadResult::Partial;
        }
        World::DestroyEntity(Entity(entity));
        idMap.at(fileIds[i]) = g_kINVALID_ENTITY;
    }

    ModelManager::EndStaticModelPrefetch(); // 使わなかった先読み（読み込みに失敗したモデルなど）を捨てる

    const auto rebuilt = Clock::now();
    // アセットブラウザの「シーン作成」で作った空シーン：新規シーンと同じ既定のカメラと太陽を置く
    if (createDefaults)
    {
        Camera::CreateGameCamera("Main Camera", {0.0f, 1.0f, -10.0f}, {0.0f, 1.0f, 0.0f}, XM_PIDIV4, true);
        Sun::CreateDefault();
    }

    if (auto* physics = SystemManager::GetSystem<PhysicsSystem>())
    {
        physics->ResetSimulation();
    }
    MaterialManager::NotifyAssignmentsChanged();
    const bool complete = restored == recordCount;
    if (complete)
    {
        m_ScenePath = RelativeToWorkingDirectory(path);
        BeginSceneBaseline(3.0);
        SaveProjectSettings();
    }
    else
    {
        markPartialSceneUnsaved();
    }
    root.clear();
    const auto end = Clock::now();
    const auto ms = [](Clock::time_point a, Clock::time_point b) {
        return std::chrono::duration<double, std::milli>(b - a).count();
    };
    if (complete)
    {
        AddLog("シーンを開きました: %s（復元 %u/%u・合計 %.1f ms）", ToUtf8(m_ScenePath).c_str(), restored,
               recordCount, ms(begin, end));
    }
    else
    {
        AddLog("シーンを一部だけ復元しました: %s（%u/%u）。保存する場合は別名で保存してください",
               ToUtf8(path).c_str(), restored, recordCount);
    }
    AddLog("シーン切替 (ms): 読込 %.1f・検証/先読み %.1f・同期/破棄 %.1f・復元 %.1f・後処理 %.1f・フェンス増分 %llu",
           ms(begin, parsed), ms(parsed, beforeRelease), ms(beforeRelease, released), ms(released, rebuilt),
           ms(rebuilt, end), GraphicsDevice::GetIdleSignalCount() - firstIdleSignal);
    if (ms(begin, end) >= 50.0 || IsStartupTimingEnabled())
    {
        WriteGraphicsLog("Scene switch (%u/%u): parse %.2f ms, validate/prefetch %.2f ms, idle/release %.2f ms, "
                         "restore %.2f ms, finalize %.2f ms, total %.2f ms, idle signals %llu\n",
                         restored, recordCount, ms(begin, parsed), ms(parsed, beforeRelease),
                         ms(beforeRelease, released), ms(released, rebuilt), ms(rebuilt, end), ms(begin, end),
                         GraphicsDevice::GetIdleSignalCount() - firstIdleSignal);
    }
    return complete ? SceneLoadResult::Complete : SceneLoadResult::Partial;
}

// 新規シーン：Unityと同じく「Main Camera」と平行光源（太陽）だけを置く
void ImGuiManager::CreateNewScene()
{
    if (!DestroySceneEntities())
    {
        return;
    }
    Camera::CreateGameCamera("Main Camera", {0.0f, 1.0f, -10.0f}, {0.0f, 1.0f, 0.0f}, XM_PIDIV4, true);
    Sun::CreateDefault();
    if (auto* physics = SystemManager::GetSystem<PhysicsSystem>())
    {
        physics->ResetSimulation();
    }
    MaterialManager::NotifyAssignmentsChanged();
    m_ScenePath.clear();
    BeginSceneBaseline(1.5);
    SaveProjectSettings();
    AddLog("新しいシーンを作成しました");
}

void ImGuiManager::BeginSceneBaseline(double settleSeconds)
{
    m_SceneTracking = SceneTrackingAllowed();
    if (!m_SceneTracking)
    {
        return;
    }
    m_SceneSavedHash = ComputeSceneHash();
    m_SceneCurrentHash = m_SceneSavedHash;
    g_BaselineValid = false;
    g_BaselineStale = true;
    EditorQol::OnSceneChanged(); // 選択履歴を捨て、このシーンのブックマークを読む
    g_EntityHashes.clear();
    g_BaselineHashes.clear();
    g_BaselineBodies.clear();
    m_SceneSettleUntil = ImGui::GetTime() + settleSeconds;
    m_SceneSettleRevision = m_EditRevision;
    m_SceneNextHashTime = 0.0;
}

// 毎フレーム（Update の最後）。0.25秒ごとにハッシュを取り直す。

void ImGuiManager::UpdateSceneTracking()
{
    PollPendingSceneSave(false);
    if (m_SceneTracking && !ProjectManager::IsPlaying())
    {
        const double now = ImGui::GetTime();
        auto& tracking = g_TrackingHash;
        // シーン切替の集計が終わった後も、分割ハッシュと基準の取り直しはメインスレッドで動く。
        // DX12_SCENE_TRACE=1 で初回・安定待ち中の進捗、以降の遅いハッシュと基準取得を記録する。
        static const bool trace = [] {
            char flag[2]{};
            return GetEnvironmentVariableA("DX12_SCENE_TRACE", flag, sizeof(flag)) == 1 && flag[0] == '1';
        }();
        using Clock = std::chrono::steady_clock;
        const bool starting = !tracking.Active && now >= m_SceneNextHashTime;
        const bool measure = trace && (tracking.Active || starting);
        const bool progress = measure && (m_SceneNextHashTime == 0.0 || now < m_SceneSettleUntil);
        if (progress)
        {
            WriteGraphicsLog("Scene tracking hash begin: next %zu\n", starting ? size_t{0} : tracking.Next);
        }
        const auto hashStart = measure ? Clock::now() : Clock::time_point{};
        if (starting)
        {
            // 新しい周回を始める（ComputeSceneHash と同じ順序・同じ内容）
            tracking.SetEntities(CollectSceneEntities());
            tracking.Hash = 1469598103934665603ull;
            SceneFile::Archive start(tracking.Hash);
            const uint64_t count = tracking.Entities.size();
            start.HashBytes(&count, sizeof(count));
            tracking.Next = 0;
            tracking.Active = true;
        }
        bool completed = false;
        if (tracking.Active)
        {
            SceneFile::Archive archive(tracking.Hash);
            archive.EntityMap = &tracking.FileIds;
            const size_t end = (std::min)(tracking.Entities.size(), tracking.Next + kHashEntitiesPerFrame);
            for (; tracking.Next < end; ++tracking.Next)
            {
                const EntityID entity = tracking.Entities[tracking.Next];
                if (Registry::IsAlive(entity))
                {
                    VisitLiveEntity(archive, entity);
                    // 変更点の可視化：エンティティごとのハッシュ（基準が無い間は計算しない）
                    if (g_BaselineValid)
                    {
                        g_EntityHashes[entity] = HashEntityStable(entity, tracking.Identity);
                    }
                }
            }
            if (tracking.Next >= tracking.Entities.size())
            {
                tracking.Active = false;
                completed = true;
                m_SceneNextHashTime = now + 0.25;
            }
        }
        if (measure)
        {
            const double ms = std::chrono::duration<double, std::milli>(Clock::now() - hashStart).count();
            if (progress || ms >= 50.0)
            {
                WriteGraphicsLog("Scene tracking hash end: next %zu/%zu, %.2f ms\n", tracking.Next,
                                 tracking.Entities.size(), ms);
            }
        }
        if (completed)
        {
            m_SceneCurrentHash = tracking.Hash;
            if (g_SavedHashPending)
            {
                // 保存後、編集が無ければこの値が保存した内容のハッシュ
                if (m_EditRevision == g_SavedHashRevision)
                {
                    m_SceneSavedHash = tracking.Hash;
                    g_BaselineStale = true; // 保存した内容を変更点の基準にする
                }
                g_SavedHashPending = false;
            }
            // 読み込み直後はモデルの非同期読み込みや太陽の同期で値が落ち着くまで、ユーザーの編集がなければ基準を更新する
            if (now < m_SceneSettleUntil && m_EditRevision == m_SceneSettleRevision && !ImGui::IsAnyItemActive())
            {
                m_SceneSavedHash = m_SceneCurrentHash;
                g_BaselineStale = true;
            }
            // 変更点の基準：未保存の変更が無い時点の内容を記録する（読み込みの安定待ちの間は 1 秒おき）
            static double lastBaselineCapture = 0.0;
            if (g_BaselineStale && m_SceneSavedHash == m_SceneCurrentHash &&
                (now >= m_SceneSettleUntil || now - lastBaselineCapture >= 1.0 || !g_BaselineValid))
            {
                if (trace)
                {
                    WriteGraphicsLog("Scene tracking baseline begin: %zu entities\n", tracking.Entities.size());
                }
                const auto baselineStart = trace ? Clock::now() : Clock::time_point{};
                CaptureChangeBaseline(tracking);
                lastBaselineCapture = now;
                if (trace)
                {
                    const double ms = std::chrono::duration<double, std::milli>(Clock::now() - baselineStart).count();
                    WriteGraphicsLog("Scene tracking baseline end: %zu entities, %.2f ms\n",
                                     tracking.Entities.size(), ms);
                }
            }
        }
    }

    // ウィンドウタイトル：「DirectX12Window - シーン名*」（状態が変わったときだけ UTF-16 変換と Win32 更新を行う）
    static bool titleInitialized = false;
    static filesystem::path lastTitlePath;
    static bool lastTitleDirty = false;
    static bool lastTitlePlaying = false;
    const bool isDirty = IsSceneDirty();
    const bool isPlaying = ProjectManager::IsPlaying();
    if (!titleInitialized || m_ScenePath != lastTitlePath || isDirty != lastTitleDirty || isPlaying != lastTitlePlaying)
    {
        string title = "DirectX12Window - " + GetSceneDisplayName();
        if (isDirty)
        {
            title += "*";
        }
        if (isPlaying)
        {
            title += "  [再生中]";
        }
        const wstring wideTitle = Utf8ToWide(title);
        if (wideTitle != m_LastWindowTitle)
        {
            ImGuiViewport* viewport = ImGui::GetMainViewport();
            HWND hwnd = nullptr;
            if (viewport != nullptr)
            {
                hwnd = static_cast<HWND>(viewport->PlatformHandleRaw);
                if (hwnd == nullptr)
                {
                    hwnd = static_cast<HWND>(viewport->PlatformHandle);
                }
            }
            if (hwnd != nullptr && SetWindowTextW(hwnd, wideTitle.c_str()))
            {
                m_LastWindowTitle = wideTitle;
                lastTitlePath = m_ScenePath;
                lastTitleDirty = isDirty;
                lastTitlePlaying = isPlaying;
                titleInitialized = true;
            }
        }
        else
        {
            lastTitlePath = m_ScenePath;
            lastTitleDirty = isDirty;
            lastTitlePlaying = isPlaying;
            titleInitialized = true;
        }
    }
}

void ImGuiManager::RequestSceneAction(SceneAction action, const filesystem::path& path)
{
    if (m_PendingSceneAction != SceneAction::None)
    {
        return; // 確認中
    }
    if (ProjectManager::IsPlaying())
    {
        ProjectManager::Stop(); // Unityと同じく、シーン操作の前に再生を止める（編集時の状態に戻る）
    }
    m_PendingSceneAction = action;
    m_PendingScenePath = path;
    if (IsSceneDirty())
    {
        m_RequestSaveChangesPopup = true;
    }
    else
    {
        m_ExecuteSceneAction = true;
    }
}

void ImGuiManager::RequestQuit()
{
    if (!NiagaraWindow::CanQuit())
    {
        m_ShowNiagaraWindow = true;
        return;
    }
    if (!UnaBlueprintWindow::CanQuit())
    {
        return; // 未保存の確認をブループリントエディターで出す
    }
    if (!IsSceneDirty() && !g_PendingSave.valid())
    {
        PostQuitMessage(0);
        return;
    }
    RequestSceneAction(SceneAction::Quit);
}

// Update の先頭（ImGui::NewFrame の前）で呼ぶ。描画中ではないのでエンティティを安全に作り直せる。
void ImGuiManager::ProcessSceneAction()
{
    if (!m_ExecuteSceneAction)
    {
        return;
    }
    // 同じファイルを開き直す場合も、保存先の置換が終わってから読む。
    // 保存中は描画を続け、失敗や追加編集があれば PollPendingSceneSave が操作を取り消す。
    PollPendingSceneSave(false);
    if (!m_ExecuteSceneAction || g_PendingSave.valid())
    {
        return;
    }
    const SceneAction action = m_PendingSceneAction;
    const filesystem::path path = m_PendingScenePath;
    m_ExecuteSceneAction = false;
    m_PendingSceneAction = SceneAction::None;
    m_PendingScenePath.clear();
    switch (action)
    {
        case SceneAction::Open:
            LoadScene(path);
            break;
        case SceneAction::New:
            CreateNewScene();
            break;
        case SceneAction::Quit:
            m_SceneTracking = false;
            PostQuitMessage(0);
            break;
        default:
            break;
    }
}

void ImGuiManager::SaveCurrentScene(bool saveAs)
{
    if (ProjectManager::IsPlaying())
    {
        AddLog("再生中はシーンを保存できません。停止してから保存してください");
        return;
    }
    if (saveAs || m_ScenePath.empty())
    {
        const string name = m_ScenePath.empty() ? string("NewScene") : ToUtf8(m_ScenePath.stem());
        snprintf(m_SaveAsName, sizeof(m_SaveAsName), "%s", name.c_str());
        const string directory = m_ScenePath.empty() ? string("asset/Scenes") : ToUtf8(m_ScenePath.parent_path());
        snprintf(m_SaveAsDirectory, sizeof(m_SaveAsDirectory), "%s", directory.c_str());
        m_RequestSaveAsPopup = true;
        return;
    }
    SaveScene(m_ScenePath);
}

void ImGuiManager::DrawSceneFileMenu()
{
    const bool playing = ProjectManager::IsPlaying();
    if (ImGui::MenuItem("新規シーン", "Ctrl+N"))
    {
        RequestNewScene();
    }
    if (ImGui::BeginMenu("シーンを開く"))
    {
        // asset 以下の .scene を一覧表示（メニューを開いている間だけ走査）
        vector<filesystem::path> scenes;
        error_code error;
        for (filesystem::recursive_directory_iterator
                 it(m_AssetRoot, filesystem::directory_options::skip_permission_denied, error),
             end;
             !error && it != end && scenes.size() < 200; it.increment(error))
        {
            if (it->is_regular_file(error) && IsSceneFile(it->path()))
            {
                scenes.push_back(it->path());
            }
        }
        sort(scenes.begin(), scenes.end());
        if (scenes.empty())
        {
            ImGui::TextDisabled("asset フォルダに .scene がありません");
        }
        for (const auto& scene : scenes)
        {
            const string label = ToUtf8(scene.lexically_relative(m_AssetRoot));
            const bool current = !m_ScenePath.empty() && filesystem::equivalent(scene, m_ScenePath, error);
            if (ImGui::MenuItem(label.c_str(), nullptr, current))
            {
                RequestOpenScene(scene);
            }
        }
        ImGui::EndMenu();
    }
    ImGui::Separator();
    if (ImGui::MenuItem("保存", "Ctrl+S", false, !playing))
    {
        SaveCurrentScene(false);
    }
    if (ImGui::MenuItem("名前を付けて保存...", "Ctrl+Shift+S", false, !playing))
    {
        SaveCurrentScene(true);
    }
}

void ImGuiManager::DrawScenePopups()
{
    if (m_RequestSaveChangesPopup)
    {
        ImGui::OpenPopup(kSaveChangesPopup);
        m_RequestSaveChangesPopup = false;
    }
    if (m_RequestSaveAsPopup)
    {
        ImGui::OpenPopup(kSaveAsPopup);
        m_RequestSaveAsPopup = false;
    }

    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal(kSaveChangesPopup, nullptr, ImGuiWindowFlags_AlwaysAutoResize))
    {
        ImGui::Text("シーン「%s」に保存されていない変更があります。", GetSceneDisplayName().c_str());
        ImGui::Text("変更を保存しますか？");
        ImGui::TextDisabled("保存しないと、変更は失われます。");
        ImGui::Spacing();
        if (ImGui::Button("保存", ImVec2(110.0f, 0.0f)) || ImGui::IsKeyPressed(ImGuiKey_Enter, false))
        {
            ImGui::CloseCurrentPopup();
            if (m_ScenePath.empty())
            {
                m_ContinueAfterSaveAs = true;
                SaveCurrentScene(true);
            }
            else if (SaveScene(m_ScenePath))
            {
                m_ExecuteSceneAction = true;
            }
            else
            {
                m_PendingSceneAction = SceneAction::None;
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("保存しない", ImVec2(110.0f, 0.0f)))
        {
            ImGui::CloseCurrentPopup();
            m_ExecuteSceneAction = true;
        }
        ImGui::SameLine();
        if (ImGui::Button("キャンセル", ImVec2(110.0f, 0.0f)) || ImGui::IsKeyPressed(ImGuiKey_Escape, false))
        {
            ImGui::CloseCurrentPopup();
            m_PendingSceneAction = SceneAction::None;
            m_PendingScenePath.clear();
        }
        ImGui::EndPopup();
    }

    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal(kSaveAsPopup, nullptr, ImGuiWindowFlags_AlwaysAutoResize))
    {
        ImGui::SetNextItemWidth(360.0f);
        ImGui::InputText("フォルダ", m_SaveAsDirectory, sizeof(m_SaveAsDirectory));
        ImGui::SetNextItemWidth(360.0f);
        if (ImGui::IsWindowAppearing())
        {
            ImGui::SetKeyboardFocusHere();
        }
        const bool enter =
            ImGui::InputText("ファイル名", m_SaveAsName, sizeof(m_SaveAsName), ImGuiInputTextFlags_EnterReturnsTrue);
        string name = m_SaveAsName;
        while (!name.empty() && (name.back() == ' ' || name.back() == '.'))
        {
            name.pop_back();
        }
        filesystem::path target = filesystem::u8path(m_SaveAsDirectory) / filesystem::u8path(name);
        if (!IsSceneFile(target))
        {
            target += SceneFile::kExtension;
        }
        const bool validName = !name.empty() && name.find_first_of("\\/:*?\"<>|") == string::npos;
        error_code error;
        const bool exists = validName && filesystem::exists(target, error);
        ImGui::TextDisabled("保存先: %s", ToUtf8(target).c_str());
        if (!validName)
        {
            ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.4f, 1.0f), "ファイル名に使えない文字が含まれています");
        }
        else if (exists)
        {
            ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.3f, 1.0f), "同じ名前のシーンがあります。上書きします");
        }
        ImGui::Spacing();
        ImGui::BeginDisabled(!validName);
        if (ImGui::Button(exists ? "上書き保存" : "保存", ImVec2(120.0f, 0.0f)) || (enter && validName))
        {
            if (SaveScene(target))
            {
                ImGui::CloseCurrentPopup();
                if (m_ContinueAfterSaveAs)
                {
                    m_ExecuteSceneAction = true;
                }
                m_ContinueAfterSaveAs = false;
            }
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("キャンセル", ImVec2(120.0f, 0.0f)) || ImGui::IsKeyPressed(ImGuiKey_Escape, false))
        {
            ImGui::CloseCurrentPopup();
            if (m_ContinueAfterSaveAs)
            {
                m_PendingSceneAction = SceneAction::None;
                m_PendingScenePath.clear();
            }
            m_ContinueAfterSaveAs = false;
        }
        ImGui::EndPopup();
    }
}

bool ImGuiManager::IsPrefabFile(const filesystem::path& path)
{
    string extension = path.extension().generic_string();
    transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char character) {
        return static_cast<char>(tolower(character));
    });
    return extension == ".prefab";
}

EntityID ImGuiManager::GetPrefabRoot(EntityID entity)
{
    unordered_set<EntityID> visited;
    while (entity != g_kINVALID_ENTITY && visited.insert(entity).second)
    {
        if (ComponentManager::HasComponent<NameComponent>(entity))
        {
            const auto& name = ComponentManager::GetComponentUnchecked<NameComponent>(entity);
            if (name.IsPrefabRoot && !name.PrefabAssetPath.empty())
            {
                return entity;
            }
        }
        entity = SceneHierarchy::Parent(entity);
    }
    return g_kINVALID_ENTITY;
}

bool ImGuiManager::SavePrefabAsset(EntityID root, const filesystem::path& path, bool createOnly)
{
    if (!SceneHierarchy::HasTransform(root) || !IsInsideAssetRoot(path))
    {
        return false;
    }
    FinalizeUndoCaptureIfIdle(true);
    SceneHierarchy::Update();
    const auto entities = EntityHierarchy::WithDescendants({root}, SceneHierarchy::Entities(), SceneHierarchy::Parent);
    if (createOnly &&
        (GetPrefabRoot(root) != g_kINVALID_ENTITY || std::any_of(entities.begin(), entities.end(), [](EntityID entity) {
             return ComponentManager::HasComponent<NameComponent>(entity) &&
                    !ComponentManager::GetComponentUnchecked<NameComponent>(entity).PrefabAssetPath.empty();
         })))
    {
        AddLog("既存のプレハブを含むため新規作成できません。"
               "元を更新する場合は対象を選び「プレハブに適用」を押してください。");
        return false;
    }
    const string source = MakeRelativeAssetPath(path);
    unordered_map<EntityID, EntityID> fileIds{{root, 0}};
    unordered_set<EntityID> used{0};
    for (EntityID entity : entities)
    {
        if (entity == root || !ComponentManager::HasComponent<NameComponent>(entity))
        {
            continue;
        }
        const auto& name = ComponentManager::GetComponentUnchecked<NameComponent>(entity);
        if (name.PrefabAssetPath == source && name.PrefabLocalId != g_kINVALID_ENTITY &&
            used.insert(name.PrefabLocalId).second)
        {
            fileIds[entity] = name.PrefabLocalId;
        }
    }
    EntityID next = 1;
    for (EntityID entity : entities)
    {
        if (!fileIds.count(entity))
        {
            while (used.count(next))
            {
                ++next;
            }
            fileIds[entity] = next;
            used.insert(next++);
        }
    }
    Json::Value prefab;
    string error;
    // Parse the generated bytes directly and release them before writing the prefab.
    {
        Json::CharReaderBuilder builder;
        const string contents = StreamSceneJson(entities, fileIds, VisitLiveEntityThunk);
        std::unique_ptr<Json::CharReader> reader(builder.newCharReader());
        if (!reader->parse(contents.data(), contents.data() + contents.size(), &prefab, &error))
        {
            AddLog("プレハブ作成失敗: %s", error.c_str());
            return false;
        }
    }
    prefab["format"] = "DX12Prefab";
    prefab["root"] = 0;
    for (auto& record : prefab["entities"])
    {
        record["name"]["prefabAsset"] = "";
        record["name"]["prefabLocalId"] = Json::UInt(g_kINVALID_ENTITY);
        record["name"]["prefabRoot"] = false;
    }
    if (!PrefabFormat::Validate(prefab, error))
    {
        AddLog("プレハブ作成失敗: %s", error.c_str());
        return false;
    }
    Json::StreamWriterBuilder writer;
    writer["indentation"] = "  ";
    const auto result = WriteSceneFile(Json::writeString(writer, prefab), path, source, !createOnly);
    if (!result.Success)
    {
        AddLog("プレハブの書き込みに失敗しました: %s", source.c_str());
        return false;
    }
    vector<EntitySnapshot> before;
    for (EntityID entity : entities)
    {
        before.push_back(CaptureEntity(entity));
        if (!ComponentManager::HasComponent<NameComponent>(entity))
        {
            ComponentManager::AddComponent(entity, ComponentType::NAME);
        }
        auto& name = ComponentManager::GetComponentUnchecked<NameComponent>(entity);
        name.PrefabAssetPath = source;
        name.PrefabLocalId = fileIds.at(entity);
        name.IsPrefabRoot = entity == root;
    }
    if (!createOnly)
    {
        // Apply to other linked instances while retaining their placement in the scene.
        vector<EntityID> instances;
        for (EntityID entity : SceneHierarchy::Entities())
        {
            if (entity != root && GetPrefabRoot(entity) == entity &&
                ComponentManager::GetComponentUnchecked<NameComponent>(entity).PrefabAssetPath == source)
            {
                instances.push_back(entity);
            }
        }
        for (EntityID instance : instances)
        {
            LoadPrefabInstance(path, instance, nullptr, nullptr, &before);
        }
    }
    PushUndoGroup(before);
    SelectEntity(root);
    m_AssetBrowserRescan = true;
    AddLog("プレハブ保存: %s", source.c_str());
    return true;
}

EntityID ImGuiManager::LoadPrefabInstance(const filesystem::path& path, EntityID existing,
                                          const TransformComponent* placement, const XMFLOAT3* position,
                                          vector<EntitySnapshot>* history)
{
    Json::Value prefab;
    Json::CharReaderBuilder reader;
    string error;
    ifstream stream(path, ios::binary);
    if (!stream || !Json::parseFromStream(reader, stream, &prefab, &error) || !PrefabFormat::Validate(prefab, error))
    {
        AddLog("プレハブを読み込めません: %s %s", ToUtf8(path).c_str(), error.c_str());
        return g_kINVALID_ENTITY;
    }
    const auto& records = prefab["entities"];
    if (SceneHierarchy::Entities().size() + records.size() > g_kMAX_ENTITIES)
    {
        AddLog("プレハブ配置失敗: オブジェクト数が上限を超えます");
        return g_kINVALID_ENTITY;
    }
    if (!GraphicsDevice::WaitForGpuIdle())
    {
        return g_kINVALID_ENTITY;
    }
    FinalizeUndoCaptureIfIdle(true);
    SceneHierarchy::Update();
    const string source = MakeRelativeAssetPath(path);
    const EntityID rootFileId = prefab["root"].asUInt();
    vector<EntityID> oldEntities;
    vector<EntitySnapshot> before;
    unordered_map<EntityID, EntityID> entityMap;
    TransformComponent desired;
    bool keepPlacement = placement != nullptr;
    if (placement)
    {
        desired = *placement;
    }
    if (SceneHierarchy::HasTransform(existing))
    {
        desired = ComponentManager::GetComponentUnchecked<TransformComponent>(existing);
        keepPlacement = true;
        oldEntities = EntityHierarchy::WithDescendants({existing}, SceneHierarchy::Entities(), SceneHierarchy::Parent);
        entityMap[rootFileId] = existing;
        for (EntityID entity : oldEntities)
        {
            before.push_back(CaptureEntity(entity));
            if (entity != existing && ComponentManager::HasComponent<NameComponent>(entity))
            {
                const auto& name = ComponentManager::GetComponentUnchecked<NameComponent>(entity);
                if (name.PrefabAssetPath == source && name.PrefabLocalId != g_kINVALID_ENTITY)
                {
                    entityMap.emplace(name.PrefabLocalId, entity);
                }
            }
        }
    }
    vector<EntityID> loaded;
    for (const auto& record : records)
    {
        const EntityID fileId = record["id"].asUInt();
        if (!entityMap.count(fileId))
        {
            const EntityID created = World::CreateEntity().GetID();
            if (created == g_kINVALID_ENTITY)
            {
                for (const auto& snapshot : before)
                {
                    if (!snapshot.WasAlive)
                    {
                        World::DestroyEntity(Entity(snapshot.Entity));
                    }
                }
                return g_kINVALID_ENTITY;
            }
            entityMap[fileId] = created;
            EntitySnapshot missing{};
            missing.Entity = created;
            before.push_back(missing);
        }
        loaded.push_back(entityMap.at(fileId));
    }
    for (EntityID entity : oldEntities)
    {
        World::DestroyEntity(Entity(entity));
    }
    try
    {
        for (auto& record : prefab["entities"])
        {
            const EntityID fileId = record["id"].asUInt();
            const EntityID entity = entityMap.at(fileId);
            RestoreLoadedEntityAfterGpuIdle(entity, record, entityMap);
            if (!ComponentManager::HasComponent<NameComponent>(entity))
            {
                ComponentManager::AddComponent(entity, ComponentType::NAME);
            }
            auto& name = ComponentManager::GetComponentUnchecked<NameComponent>(entity);
            name.PrefabAssetPath = source;
            name.PrefabLocalId = fileId;
            name.IsPrefabRoot = fileId == rootFileId;
        }
        const EntityID root = entityMap.at(rootFileId);
        if (position || keepPlacement)
        {
            const auto original = ComponentManager::GetComponentUnchecked<TransformComponent>(root);
            const XMMATRIX originalWorld = TransformMath::World(original);
            if (std::abs(XMVectorGetX(XMMatrixDeterminant(originalWorld))) < 0.0000001f)
            {
                throw std::runtime_error("プレハブのルートのスケールが 0 です");
            }
            const XMMATRIX delta = position ? XMMatrixIdentity()
                                            : XMMatrixInverse(nullptr, originalWorld) * TransformMath::World(desired);
            for (EntityID entity : loaded)
            {
                auto& transform = ComponentManager::GetComponentUnchecked<TransformComponent>(entity);
                XMMATRIX world = TransformMath::World(transform);
                if (position)
                {
                    // ドロップは平行移動のみ。TRS に戻すと親から継承したせん断が失われ、子の位置までずれる。
                    const auto offset = XMVectorSubtract(world.r[3], originalWorld.r[3]);
                    world.r[3] = XMVectorSetW(XMVectorAdd(offset, XMLoadFloat3(position)), 1.0f);
                }
                else
                {
                    world *= delta;
                }
                if (!TransformMath::SetWorld(transform, world))
                {
                    throw std::runtime_error("プレハブの変形を復元できません");
                }
            }
            if (!position)
            {
                SceneHierarchy::SetParent(root, desired.Parent);
            }
        }
        for (EntityID entity : loaded)
        {
            SceneHierarchy::ResetParentFrame(entity);
        }
        SceneHierarchy::Update();
        if (history)
        {
            history->insert(history->end(), before.begin(), before.end());
        }
        else
        {
            PushUndoGroup(before);
        }
        SelectEntity(root);
        MaterialManager::NotifyAssignmentsChanged();
        AddLog("プレハブ配置 / 更新: %s", source.c_str());
        return root;
    }
    catch (const std::exception& exception)
    {
        // 再構築中に発行されたアップロードも、ロールバックによる解放の前に完了させる。
        if (!GraphicsDevice::WaitForGpuIdle())
        {
            AddLog("プレハブの復元中に GPU 同期に失敗しました: %s", exception.what());
            return g_kINVALID_ENTITY;
        }
        for (EntityID entity : loaded)
        {
            World::DestroyEntity(Entity(entity));
        }
        RestoreHistoryGroupAfterGpuIdle(before);
        AddLog("プレハブ復元失敗: %s", exception.what());
        return g_kINVALID_ENTITY;
    }
}

bool ImGuiManager::DrawPrefabInspector()
{
    const EntityID root = GetPrefabRoot(m_SelectedEntity);
    if (root != g_kINVALID_ENTITY)
    {
        const string source = ComponentManager::GetComponentUnchecked<NameComponent>(root).PrefabAssetPath;
        ImGui::TextColored(EditorPreferences::PrefabColor(), "プレハブ: %s", source.c_str());
        ImGui::TextWrapped("適用すると、同じプレハブの全インスタンスを更新します。各インスタンスの配置は保持します。");
        if (ImGui::Button("プレハブに適用"))
        {
            SavePrefabAsset(root, filesystem::u8path(source));
            return true;
        }
        ImGui::SameLine();
        if (ImGui::Button("元に戻す"))
        {
            LoadPrefabInstance(filesystem::u8path(source), root);
            return true;
        }
        if (ImGui::Button("プレハブのリンクを解除"))
        {
            FinalizeUndoCaptureIfIdle(true);
            vector<EntitySnapshot> before;
            for (EntityID entity :
                 EntityHierarchy::WithDescendants({root}, SceneHierarchy::Entities(), SceneHierarchy::Parent))
            {
                if (ComponentManager::HasComponent<NameComponent>(entity))
                {
                    before.push_back(CaptureEntity(entity));
                    auto& name = ComponentManager::GetComponentUnchecked<NameComponent>(entity);
                    name.PrefabAssetPath.clear();
                    name.PrefabLocalId = g_kINVALID_ENTITY;
                    name.IsPrefabRoot = false;
                }
            }
            PushUndoGroup(before);
        }
    }
    // 「選択からプレハブを作成」はインスペクター見出しの操作メニュー（⋯）へ移した
    return false;
}

Registry::EntityRef ImGuiManager::CapturePrefabDragRoot()
{
    const auto roots = EntityHierarchy::SelectionRoots(m_SelectedEntities, SceneHierarchy::Parent);
    return roots.size() == 1 ? Registry::GetEntityRef(roots.front()) : Registry::EntityRef{};
}

bool ImGuiManager::CanCreatePrefabFromSelection()
{
    return EntityHierarchy::SelectionRoots(m_SelectedEntities, SceneHierarchy::Parent).size() == 1;
}

bool ImGuiManager::CreatePrefabFromSelection()
{
    const auto root = CapturePrefabDragRoot();
    if (root.Id == g_kINVALID_ENTITY)
    {
        return false;
    }
    auto directory = m_CurrentAssetDirectory;
    error_code error;
    if (!filesystem::is_directory(directory, error) || !IsInsideAssetRoot(directory))
    {
        directory = m_AssetRoot;
    }
    // ドロップと同じ新規作成処理を使い、既存のリンクやファイルは上書きしない。
    return !CreatePrefabFromDrop(root, directory).empty();
}

const char* ImGuiManager::DrawEntityTypeIcon(EntityID entity)
{
    const OutlinerTypeInfo info = ClassifyOutlinerEntity(entity);
    ImGui::PushStyleColor(ImGuiCol_Text, info.Color);
    ImGui::TextUnformatted(info.Icon);
    ImGui::PopStyleColor();
    return info.Type;
}

void ImGuiManager::ValidateEditorObjects()
{
    static bool checked = false;
    char enabled[8]{};
    if (checked || !GetEnvironmentVariableA("DX12_EDITOR_OBJECT_TEST", enabled, sizeof(enabled)) || atoi(enabled) == 0)
    {
        return;
    }
    checked = true;
    const auto previousSelection = m_SelectedEntities;
    const auto previousActive = m_SelectedEntity;
    const auto previousAnchor = m_EntitySelectionAnchor;
    const auto previousUndo = m_UndoStack;
    const auto previousRedo = m_RedoStack;
    const auto previousPending = m_PendingUndo;
    const bool hadPending = m_HasPendingUndo;
    const auto revision = m_EditRevision;
    const auto originalEntities = SceneHierarchy::Entities();
    const unordered_set<EntityID> originalSet(originalEntities.begin(), originalEntities.end());
    const auto path = MakeUniqueAssetPath(m_AssetRoot, "__editor_object_validation", ".prefab");
    int failures = 0;
    auto check = [&](bool condition, const char* description) {
        WriteGraphicsLog("Editor object validation: %s %s\n", description, condition ? "PASS" : "FAIL");
        if (!condition)
        {
            throw std::runtime_error(description);
        }
    };
    auto position = [](EntityID entity) -> float {
        return ComponentManager::GetComponentUnchecked<TransformComponent>(entity).Position.x;
    };
    try
    {
        check(!IsEditableEntity(Camera::GetEditorCameraEntity()), "editor camera excluded from batch selection");
        TransformComponent affine;
        affine.Rotation.z = 0.5f;
        const XMMATRIX sheared = TransformMath::World(affine) * XMMatrixScaling(2, 1, 1);
        check(TransformMath::SetWorld(affine, sheared), "affine hierarchy transform");
        Json::Value serialized;
        SceneFile::Archive write(SceneFile::Mode::Write, serialized);
        SceneFile::Visit(write, affine);
        TransformComponent restored;
        SceneFile::Archive read(SceneFile::Mode::Read, serialized);
        SceneFile::Visit(read, restored);
        XMFLOAT4X4 restoredMatrix;
        XMFLOAT4X4 expectedMatrix;
        XMStoreFloat4x4(&restoredMatrix, TransformMath::World(restored));
        XMStoreFloat4x4(&expectedMatrix, sheared);
        check(std::memcmp(&restoredMatrix, &expectedMatrix, sizeof(expectedMatrix)) == 0, "affine scene serialization");
        m_UndoStack.clear();
        m_RedoStack.clear();
        m_PendingUndo.clear();
        m_HasPendingUndo = false;
        auto affineEntity = World::CreateEntity().Add<TransformComponent>().Add<NameComponent>();
        affineEntity.Get<TransformComponent>() = affine;
        SelectEntity(affineEntity.GetID());
        auto movedAffine = affine;
        movedAffine.Position.x += 3;
        ApplySelectionTransform(affine, movedAffine);
        FinalizeUndoCaptureIfIdle(true);
        const auto& movedMatrix = affineEntity.Get<TransformComponent>().WorldMatrix;
        bool shapePreserved = true;
        for (int row = 0; row < 3; ++row)
        {
            for (int column = 0; column < 3; ++column)
            {
                shapePreserved &= std::abs(movedMatrix.m[row][column] - expectedMatrix.m[row][column]) < 0.0001f;
            }
        }
        check(shapePreserved && std::abs(movedMatrix._41 - 3) < 0.0001f, "affine property translation preserves shape");
        auto parent = World::CreateEntity().Add<TransformComponent>().Add<NameComponent>();
        auto child = World::CreateEntity().Add<TransformComponent>().Add<NameComponent>();
        parent.SetName("Prefab validation root");
        child.SetName("Prefab validation child");
        parent.Get<TransformComponent>().Position.x = 1;
        child.Get<TransformComponent>().Position.x = 3;
        const EntityID root = parent.GetID();
        const EntityID childId = child.GetID();
        check(SceneHierarchy::SetParent(childId, root), "parent assignment");
        check(!SceneHierarchy::SetParent(root, childId), "cycle rejection");
        SelectEntity(root);
        SelectEntity(affineEntity.GetID(), true);
        SelectEntity(childId, true);
        const auto before = child.Get<TransformComponent>();
        auto intermediate = before;
        intermediate.Position.x += 2;
        ApplySelectionTransform(before, intermediate);
        auto after = intermediate;
        after.Position.x += 3;
        ApplySelectionTransform(intermediate, after);
        check(m_PendingUndo.size() == 3 && m_PendingUndo.front().Entity == root,
              "one snapshot per affected entity across repeated drag updates");
        FinalizeUndoCaptureIfIdle(true);
        check(std::abs(position(root) - 6) < 0.0001f && std::abs(position(childId) - 8) < 0.0001f &&
                  std::abs(position(affineEntity.GetID()) - 8) < 0.0001f,
              "parent and child selection transforms once alongside another root");
        const auto undoFence = GraphicsDevice::GetIdleSignalCount();
        Undo();
        check(GraphicsDevice::GetIdleSignalCount() == undoFence + 1, "one GPU wait per undo group");
        check(std::abs(position(root) - 1) < 0.0001f && std::abs(position(childId) - 3) < 0.0001f &&
                  std::abs(position(affineEntity.GetID()) - 3) < 0.0001f,
              "group undo");
        const auto redoFence = GraphicsDevice::GetIdleSignalCount();
        Redo();
        check(GraphicsDevice::GetIdleSignalCount() == redoFence + 1, "one GPU wait per redo group");
        check(std::abs(position(childId) - 8) < 0.0001f && std::abs(position(affineEntity.GetID()) - 8) < 0.0001f,
              "group redo");
        DrawInspectorWindow();
        DrawHierarchyWindow();
        SelectEntity(root);
        // A rotated child of a non-uniformly scaled parent can be saved as an affine prefab root.
        auto& prefabTransform = ComponentManager::GetComponentUnchecked<TransformComponent>(root);
        check(TransformMath::SetWorld(prefabTransform, sheared * XMMatrixTranslation(position(root), 0, 0)),
              "affine prefab root");
        SceneHierarchy::ResetParentFrame(childId);
        check(SavePrefabAsset(root, path), "prefab creation");
        const XMFLOAT3 dropPosition{20, 0, 0};
        const auto prefabFence = GraphicsDevice::GetIdleSignalCount();
        const EntityID instance = LoadPrefabInstance(path, g_kINVALID_ENTITY, nullptr, &dropPosition);
        check(GraphicsDevice::GetIdleSignalCount() == prefabFence + 1, "one GPU wait per transform-only prefab");
        check(instance != g_kINVALID_ENTITY, "prefab placement");
        const auto& placedRoot = ComponentManager::GetComponentUnchecked<TransformComponent>(instance);
        check(TransformMath::Same(placedRoot.Position, dropPosition) &&
                  std::abs(placedRoot.WorldMatrix._21 - expectedMatrix._21) < 0.0001f &&
                  std::abs(placedRoot.WorldMatrix._22 - expectedMatrix._22) < 0.0001f,
              "prefab drop moves the exact affine basis without changing shape");
        EntityID instanceChild = g_kINVALID_ENTITY;
        for (EntityID entity : SceneHierarchy::Entities())
        {
            if (SceneHierarchy::Parent(entity) == instance)
            {
                instanceChild = entity;
            }
        }
        check(instanceChild != g_kINVALID_ENTITY && std::abs(position(instanceChild) - 22) < 0.0001f,
              "prefab hierarchy and placement restored");
        const XMFLOAT3 secondPosition{30, 0, 0};
        const EntityID secondInstance = LoadPrefabInstance(path, g_kINVALID_ENTITY, nullptr, &secondPosition);
        EntityID secondChild = g_kINVALID_ENTITY;
        for (EntityID entity : SceneHierarchy::Entities())
        {
            if (SceneHierarchy::Parent(entity) == secondInstance)
            {
                secondChild = entity;
            }
        }
        check(secondChild != g_kINVALID_ENTITY, "second prefab instance");
        child.Get<TransformComponent>().Position.x += 2;
        child.Get<TransformComponent>().IsDirty = true;
        check(SavePrefabAsset(root, path), "apply prefab");
        check(Registry::IsAlive(instanceChild) && SceneHierarchy::Parent(instanceChild) == instance &&
                  std::abs(position(instance) - 20) < 0.0001f && std::abs(position(instanceChild) - 24) < 0.0001f,
              "apply keeps instance IDs and placement");
        Undo();
        check(std::abs(position(instanceChild) - 22) < 0.0001f && std::abs(position(secondChild) - 32) < 0.0001f,
              "prefab apply undo groups all instances");
        Redo();
        check(std::abs(position(instanceChild) - 24) < 0.0001f && std::abs(position(secondChild) - 34) < 0.0001f,
              "prefab apply redo groups all instances");
        ComponentManager::GetComponentUnchecked<TransformComponent>(instanceChild).Position.x = 99;
        ComponentManager::GetComponentUnchecked<TransformComponent>(instanceChild).IsDirty = true;
        check(LoadPrefabInstance(path, instance) == instance && std::abs(position(instanceChild) - 24) < 0.0001f,
              "revert prefab instance");
        DrawInspectorWindow();
        DrawHierarchyWindow();
        SelectEntity(root);
        SelectEntity(instance, true);
        DeleteSelectedEntity();
        check(!Registry::IsAlive(root) && !Registry::IsAlive(childId) && !Registry::IsAlive(instanceChild),
              "batch deletion includes children");
        Undo();
        check(Registry::IsAlive(root) && Registry::IsAlive(childId) && Registry::IsAlive(instanceChild) &&
                  SceneHierarchy::Parent(childId) == root && GetPrefabRoot(instanceChild) == instance,
              "deletion undo restores hierarchy and prefab links");
    }
    catch (const std::exception& exception)
    {
        ++failures;
        WriteGraphicsLog("Editor object validation exception: %s\n", exception.what());
    }
    for (EntityID entity : SceneHierarchy::Entities())
    {
        if (!originalSet.count(entity))
        {
            World::DestroyEntity(Entity(entity));
        }
    }
    error_code error;
    filesystem::remove(path, error);
    auto temporary = path;
    temporary += L".tmp";
    filesystem::remove(temporary, error);
    m_SelectedEntities = previousSelection;
    m_SelectedEntity = previousActive;
    m_EntitySelectionAnchor = previousAnchor;
    m_UndoStack = previousUndo;
    m_RedoStack = previousRedo;
    m_PendingUndo = previousPending;
    m_HasPendingUndo = hadPending;
    m_EditRevision = revision;
    WriteGraphicsLog("Editor object validation failures = %d\n", failures);
}


// ============================================================================ 変更点の可視化（独自 QOL）
//  保存 / 読み込み時点の記録と今の内容を、エンティティごとに比べる（UpdateSceneTracking の周回で更新）
ImGuiManager::EntityChangeState ImGuiManager::GetEntityChangeState(EntityID entity)
{
    if (!g_BaselineValid || !m_SceneTracking || ProjectManager::IsPlaying() || m_SceneSavedHash == m_SceneCurrentHash)
    {
        return EntityChangeState::None;
    }
    const auto current = g_EntityHashes.find(entity);
    if (current == g_EntityHashes.end() || !Registry::IsAlive(entity))
    {
        return EntityChangeState::None;
    }
    const auto baseline = g_BaselineHashes.find(entity);
    if (baseline == g_BaselineHashes.end())
    {
        return EntityChangeState::Added;
    }
    return baseline->second != current->second ? EntityChangeState::Modified : EntityChangeState::None;
}

namespace
{
    struct SceneChangeSummaryCache
    {
        uint64_t CurrentHash = 0;
        uint64_t SavedHash = 0;
        size_t BaselineKey = SIZE_MAX;
        bool Playing = false;
        vector<EntityID> Added;
        vector<EntityID> Modified;
        vector<string> Removed;
    };

    SceneChangeSummaryCache g_SceneChangeCache;
}

void ImGuiManager::RefreshSceneChangeCache()
{
    const bool playing = ProjectManager::IsPlaying();
    size_t baselineKey = SIZE_MAX - 1;
    if (g_BaselineValid)
    {
        baselineKey = g_BaselineHashes.size();
    }
    if (g_SceneChangeCache.CurrentHash == m_SceneCurrentHash &&
        g_SceneChangeCache.SavedHash == m_SceneSavedHash &&
        g_SceneChangeCache.Playing == playing &&
        g_SceneChangeCache.BaselineKey == baselineKey)
    {
        return;
    }
    g_SceneChangeCache.CurrentHash = m_SceneCurrentHash;
    g_SceneChangeCache.SavedHash = m_SceneSavedHash;
    g_SceneChangeCache.Playing = playing;
    g_SceneChangeCache.BaselineKey = baselineKey;
    g_SceneChangeCache.Added.clear();
    g_SceneChangeCache.Modified.clear();
    g_SceneChangeCache.Removed.clear();
    if (!g_BaselineValid || !m_SceneTracking || playing || m_SceneSavedHash == m_SceneCurrentHash)
    {
        return;
    }
    const vector<EntityID> entities = CollectSceneEntities();
    const unordered_set<EntityID> alive(entities.begin(), entities.end());
    for (EntityID entity : entities)
    {
        switch (GetEntityChangeState(entity))
        {
            case EntityChangeState::Added:
                g_SceneChangeCache.Added.push_back(entity);
                break;
            case EntityChangeState::Modified:
                g_SceneChangeCache.Modified.push_back(entity);
                break;
            default:
                break;
        }
    }
    for (const auto& [entity, body] : g_BaselineBodies)
    {
        if (alive.contains(entity))
        {
            continue;
        }
        Json::Value record;
        string name = "(名前なし) #" + to_string(entity);
        if (ParseEntityBody(body, record) && record["name"].isObject() && record["name"]["name"].isString())
        {
            name = record["name"]["name"].asString();
        }
        g_SceneChangeCache.Removed.push_back(std::move(name));
    }
    sort(g_SceneChangeCache.Removed.begin(), g_SceneChangeCache.Removed.end());
}

size_t ImGuiManager::GetSceneChangeCount()
{
    RefreshSceneChangeCache();
    size_t count = g_SceneChangeCache.Removed.size();
    for (EntityID entity : g_SceneChangeCache.Added)
    {
        if (Registry::IsAlive(entity))
        {
            ++count;
        }
    }
    for (EntityID entity : g_SceneChangeCache.Modified)
    {
        if (Registry::IsAlive(entity))
        {
            ++count;
        }
    }
    return count;
}

void ImGuiManager::CollectSceneChanges(vector<EntityID>& added, vector<EntityID>& modified, vector<string>& removed)
{
    RefreshSceneChangeCache();
    added.clear();
    added.reserve(g_SceneChangeCache.Added.size());
    for (EntityID entity : g_SceneChangeCache.Added)
    {
        if (Registry::IsAlive(entity))
        {
            added.push_back(entity);
        }
    }
    modified.clear();
    modified.reserve(g_SceneChangeCache.Modified.size());
    for (EntityID entity : g_SceneChangeCache.Modified)
    {
        if (Registry::IsAlive(entity))
        {
            modified.push_back(entity);
        }
    }
    removed = g_SceneChangeCache.Removed;
}

vector<string> ImGuiManager::GetModifiedComponents(EntityID entity)
{
    // 同じ内容なら前回の結果を使う（Details で毎フレーム呼ぶため）
    static EntityID cachedEntity = g_kINVALID_ENTITY;
    static uint64_t cachedHash = 0;
    static uint64_t cachedBaseline = 0;
    static vector<string> cached;
    if (GetEntityChangeState(entity) != EntityChangeState::Modified)
    {
        return {};
    }
    const uint64_t hash = g_EntityHashes[entity];
    const uint64_t baselineHash = g_BaselineHashes[entity];
    if (cachedEntity == entity && cachedHash == hash && cachedBaseline == baselineHash)
    {
        return cached;
    }
    cachedEntity = entity;
    cachedHash = hash;
    cachedBaseline = baselineHash;
    cached.clear();
    Json::Value baseline;
    Json::Value current;
    string body;
    StreamEntityBody(entity, MakeIdentityMap(CollectSceneEntities()), body);
    if (!ParseEntityBody(g_BaselineBodies[entity], baseline) || !ParseEntityBody(body, current))
    {
        return cached;
    }
    vector<string> keys = baseline.getMemberNames();
    for (const string& key : current.getMemberNames())
    {
        if (!baseline.isMember(key))
        {
            keys.push_back(key);
        }
    }
    sort(keys.begin(), keys.end());
    keys.erase(unique(keys.begin(), keys.end()), keys.end());
    for (const string& key : keys)
    {
        if (baseline[key] != current[key])
        {
            cached.push_back(key);
        }
    }
    return cached;
}

bool ImGuiManager::RevertEntityToSaved(EntityID entity, const string& componentKey)
{
    const auto found = g_BaselineBodies.find(entity);
    if (found == g_BaselineBodies.end() || !Registry::IsAlive(entity) || ProjectManager::IsPlaying())
    {
        return false;
    }
    Json::Value baseline;
    if (!ParseEntityBody(found->second, baseline))
    {
        return false;
    }
    const auto identity = MakeIdentityMap(CollectSceneEntities());
    Json::Value record = baseline;
    if (!componentKey.empty())
    {
        string body;
        StreamEntityBody(entity, identity, body);
        if (!ParseEntityBody(body, record))
        {
            return false;
        }
        if (baseline.isMember(componentKey))
        {
            record[componentKey] = baseline[componentKey];
        }
        else
        {
            record.removeMember(componentKey);
        }
    }
    if (!GraphicsDevice::WaitForGpuIdle())
    {
        return false;
    }
    FinalizeUndoCaptureIfIdle(true);
    PushUndoSnapshot(CaptureEntity(entity));
    RestoreLoadedEntityAfterGpuIdle(entity, record, identity);
    GpuSceneChanges::Notify(entity);
    ++m_EditRevision;
    m_SceneNextHashTime = 0.0; // 次のフレームで判定し直す
    return true;
}

const char* ImGuiManager::SceneComponentLabel(const string& key)
{
    static const pair<const char*, const char*> kLabels[] = {
        {"name", "名前 / フォルダー"}, {"transform", "トランスフォーム"}, {"shader", "シェーダー"},
        {"staticModel", "スタティックモデル"}, {"animationModel", "アニメーションモデル"}, {"light", "ライト"},
        {"sun", "太陽光"}, {"terrain", "地形"}, {"planeChunks", "地形チャンク"}, {"motion", "プロシージャルモーション"},
        {"niagara", "Niagara"}, {"geometryGraph", "ジオメトリグラフ"}, {"script", "UNA スクリプト"}, {"naturalScience", "NaturalScience"}, {"material", "マテリアル"}, {"aabb", "AABB"}, {"sprite", "スプライト"},
        {"mesh", "メッシュ"}, {"meshVertices", "メッシュ頂点"}, {"camera", "カメラ"}, {"postProcess", "ポストプロセス"},
        {"input", "入力"}, {"move", "移動"}, {"physics", "物理"}, {"timeline", "タイムライン"}, {"obb", "OBB"},
        {"lod", "LOD"}, {"instancing", "インスタンシング"},
    };
    for (const auto& [id, label] : kLabels)
    {
        if (key == id)
        {
            return label;
        }
    }
    return key.c_str();
}

// ============================================================================ UE 風の選択 / 配置操作
void ImGuiManager::BoxSelectEntities(ImVec2 screenMin, ImVec2 screenMax, bool additive)
{
    XMMATRIX view;
    XMMATRIX projection;
    if (m_SceneViewSize.x <= 0.0f || m_SceneViewSize.y <= 0.0f || !TryGetSceneOverlayMatrices(view, projection))
    {
        return;
    }
    const XMMATRIX viewProjection = view * projection;
    vector<EntityID> hits;
    for (EntityID entity : World::GetView<TransformComponent>())
    {
        if (!IsEditableEntity(entity) || EditorVisibility::IsLocked(entity) || EditorVisibility::IsHiddenByUser(entity))
        {
            continue;
        }
        XMFLOAT3 center{};
        XMFLOAT3 extents{};
        if (!GetLocalAabb(entity, center, extents))
        {
            center = {0.0f, 0.0f, 0.0f};
            extents = {0.05f, 0.05f, 0.05f}; // 形の無いもの（空 / ライト等）は原点の小さな箱
        }
        const XMMATRIX world = BuildWorldMatrix(ComponentManager::GetComponentUnchecked<TransformComponent>(entity));
        ImVec2 boundsMin(FLT_MAX, FLT_MAX);
        ImVec2 boundsMax(-FLT_MAX, -FLT_MAX);
        int inFront = 0;
        for (int corner = 0; corner < 8; ++corner)
        {
            const XMVECTOR local = XMVectorSet(center.x + ((corner & 1) ? extents.x : -extents.x),
                                               center.y + ((corner & 2) ? extents.y : -extents.y),
                                               center.z + ((corner & 4) ? extents.z : -extents.z), 1.0f);
            const XMVECTOR clip = XMVector4Transform(XMVector3Transform(local, world), viewProjection);
            const float w = XMVectorGetW(clip);
            if (w <= 0.0001f)
            {
                continue; // カメラの後ろの角は使わない
            }
            ++inFront;
            const float x = m_SceneViewPos.x + (XMVectorGetX(clip) / w * 0.5f + 0.5f) * m_SceneViewSize.x;
            const float y = m_SceneViewPos.y + (0.5f - XMVectorGetY(clip) / w * 0.5f) * m_SceneViewSize.y;
            boundsMin = ImVec2((std::min)(boundsMin.x, x), (std::min)(boundsMin.y, y));
            boundsMax = ImVec2((std::max)(boundsMax.x, x), (std::max)(boundsMax.y, y));
        }
        if (inFront == 0)
        {
            continue;
        }
        if (boundsMax.x >= screenMin.x && boundsMin.x <= screenMax.x && boundsMax.y >= screenMin.y &&
            boundsMin.y <= screenMax.y)
        {
            hits.push_back(entity);
        }
    }
    FinalizeUndoCaptureIfIdle(true);
    if (!additive)
    {
        m_SelectedEntities.clear();
        m_SelectedEntity = g_kINVALID_ENTITY;
    }
    for (EntityID entity : hits)
    {
        if (!IsEntitySelected(entity))
        {
            m_SelectedEntities.push_back(entity);
        }
        m_SelectedEntity = entity;
    }
    if (m_SelectedEntity == g_kINVALID_ENTITY && !m_SelectedEntities.empty())
    {
        m_SelectedEntity = m_SelectedEntities.back();
    }
    m_EntitySelectionAnchor = m_SelectedEntity;
}

void ImGuiManager::DropSelectionToFloor()
{
    SyncEntitySelection();
    if (m_SelectedEntities.empty() || (ProjectManager::IsPlaying() && !ProjectManager::UsesEditorCamera()))
    {
        return;
    }
    const auto roots = EntityHierarchy::SelectionRoots(m_SelectedEntities, SceneHierarchy::Parent);
    const auto moving = EntityHierarchy::WithDescendants(roots, SceneHierarchy::Entities(), SceneHierarchy::Parent);
    const unordered_set<EntityID> excluded(moving.begin(), moving.end());
    auto worldBounds = [](EntityID entity, XMFLOAT3& minimum, XMFLOAT3& maximum) {
        XMFLOAT3 center{};
        XMFLOAT3 extents{};
        if (!GetLocalAabb(entity, center, extents))
        {
            center = {0.0f, 0.0f, 0.0f};
            extents = {0.0f, 0.0f, 0.0f};
        }
        const XMMATRIX world = BuildWorldMatrix(ComponentManager::GetComponentUnchecked<TransformComponent>(entity));
        minimum = {FLT_MAX, FLT_MAX, FLT_MAX};
        maximum = {-FLT_MAX, -FLT_MAX, -FLT_MAX};
        for (int corner = 0; corner < 8; ++corner)
        {
            XMFLOAT3 point;
            XMStoreFloat3(&point, XMVector3Transform(XMVectorSet(center.x + ((corner & 1) ? extents.x : -extents.x),
                                                                 center.y + ((corner & 2) ? extents.y : -extents.y),
                                                                 center.z + ((corner & 4) ? extents.z : -extents.z),
                                                                 1.0f),
                                                     world));
            minimum = {(std::min)(minimum.x, point.x), (std::min)(minimum.y, point.y), (std::min)(minimum.z, point.z)};
            maximum = {(std::max)(maximum.x, point.x), (std::max)(maximum.y, point.y), (std::max)(maximum.z, point.z)};
        }
    };
    int moved = 0;
    for (EntityID root : roots)
    {
        if (!ComponentManager::HasComponent<TransformComponent>(root) || EditorVisibility::IsLocked(root))
        {
            continue;
        }
        XMFLOAT3 minimum;
        XMFLOAT3 maximum;
        worldBounds(root, minimum, maximum);
        const XMVECTOR origin =
            XMVectorSet((minimum.x + maximum.x) * 0.5f, minimum.y + 0.001f, (minimum.z + maximum.z) * 0.5f, 1.0f);
        const XMVECTOR down = XMVectorSet(0.0f, -1.0f, 0.0f, 0.0f);
        float best = FLT_MAX;
        for (EntityID other : World::GetView<TransformComponent>())
        {
            if (excluded.contains(other) || !IsEditableEntity(other) || EditorVisibility::IsHidden(other))
            {
                continue;
            }
            XMFLOAT3 center{};
            XMFLOAT3 extents{};
            if (!GetLocalAabb(other, center, extents))
            {
                continue;
            }
            BoundingOrientedBox box;
            BoundingOrientedBox(center, extents, XMFLOAT4(0.0f, 0.0f, 0.0f, 1.0f))
                .Transform(box, BuildWorldMatrix(ComponentManager::GetComponentUnchecked<TransformComponent>(other)));
            float distance = 0.0f;
            if (box.Intersects(origin, down, distance) && distance < best)
            {
                best = distance;
            }
        }
        float floorY;
        if (best != FLT_MAX)
        {
            floorY = minimum.y + 0.001f - best;
        }
        else if (minimum.y > 0.0f)
        {
            floorY = 0.0f; // 下に何も無ければ Y=0 の地面
        }
        else
        {
            continue;
        }
        const float delta = floorY - minimum.y;
        if (fabsf(delta) < 1.0e-5f)
        {
            continue;
        }
        BeginUndoCapture(root, CaptureEntity(root));
        auto& transform = ComponentManager::GetComponentUnchecked<TransformComponent>(root);
        TransformMath::SetWorld(transform, TransformMath::World(transform) * XMMatrixTranslation(0.0f, delta, 0.0f));
        ++moved;
    }
    if (moved > 0)
    {
        SceneHierarchy::Update();
        for (EntityID entity : moving)
        {
            if (ComponentManager::HasComponent<SunComponent>(entity))
            {
                Sun::Sync(entity);
            }
            else
            {
                ApplyLightEntityToRuntime(entity);
            }
        }
        AddLog("接地: %d 個のオブジェクトを下の面へ移動しました", moved);
    }
}

void ImGuiManager::DuplicateSelectionForGizmoDrag()
{
    SyncEntitySelection();
    const EntityID primary = m_SelectedEntity;
    const auto roots = EntityHierarchy::SelectionRoots(m_SelectedEntities, SceneHierarchy::Parent);
    vector<EntityID> copies;
    EntityID primaryCopy = g_kINVALID_ENTITY;
    for (EntityID source : roots)
    {
        m_SelectedEntity = source;
        const EntityID copy = DuplicateSelectedEntity();
        if (copy == g_kINVALID_ENTITY)
        {
            continue;
        }
        copies.push_back(copy);
        if (source == primary)
        {
            primaryCopy = copy;
        }
    }
    if (copies.empty())
    {
        m_SelectedEntity = primary;
        return;
    }
    m_SelectedEntities = copies;
    m_SelectedEntity = primaryCopy != g_kINVALID_ENTITY ? primaryCopy : copies.back();
    m_EntitySelectionAnchor = m_SelectedEntity;
}

// ============================================================================ アウトライナーのフォルダー
void ImGuiManager::MoveSelectionToFolder(const string& folder)
{
    SyncEntitySelection();
    for (EntityID entity : EntityHierarchy::SelectionRoots(m_SelectedEntities, SceneHierarchy::Parent))
    {
        if (!ComponentManager::HasComponent<NameComponent>(entity) ||
            ComponentManager::GetComponentUnchecked<NameComponent>(entity).EditorFolder == folder)
        {
            continue;
        }
        BeginUndoCapture(entity, CaptureEntity(entity));
        ComponentManager::GetComponentUnchecked<NameComponent>(entity).EditorFolder = folder;
    }
    erase(m_EmptyOutlinerFolders, folder);
}

void ImGuiManager::RenameOutlinerFolder(const string& from, const string& to)
{
    if (from.empty() || to.empty() || from == to)
    {
        return;
    }
    for (EntityID entity : World::GetView<NameComponent>())
    {
        const string current = ComponentManager::GetComponentUnchecked<NameComponent>(entity).EditorFolder;
        if (current == from || current.starts_with(from + "/"))
        {
            BeginUndoCapture(entity, CaptureEntity(entity));
            ComponentManager::GetComponentUnchecked<NameComponent>(entity).EditorFolder = to + current.substr(from.size());
        }
    }
    for (auto& empty : m_EmptyOutlinerFolders)
    {
        if (empty == from || empty.starts_with(from + "/"))
        {
            empty = to + empty.substr(from.size());
        }
    }
}

void ImGuiManager::DeleteOutlinerFolder(const string& folder)
{
    if (folder.empty())
    {
        return;
    }
    const size_t slash = folder.rfind('/');
    const string parent = slash == string::npos ? string() : folder.substr(0, slash);
    for (EntityID entity : World::GetView<NameComponent>())
    {
        const string current = ComponentManager::GetComponentUnchecked<NameComponent>(entity).EditorFolder;
        if (current == folder || current.starts_with(folder + "/"))
        {
            BeginUndoCapture(entity, CaptureEntity(entity));
            const string rest = current.substr(folder.size()); // "" または "/子"
            ComponentManager::GetComponentUnchecked<NameComponent>(entity).EditorFolder =
                parent.empty() ? (rest.empty() ? string() : rest.substr(1)) : parent + rest;
        }
    }
    erase_if(m_EmptyOutlinerFolders,
             [&](const string& empty) { return empty == folder || empty.starts_with(folder + "/"); });
}
