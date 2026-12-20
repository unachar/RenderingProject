#include "pch.h"
#include "editorworkspace.h"
#include "editorscenenavigation.h"
#include "fieldgraphwindow.h"
#include "fieldvolumepreviewwindow.h"
#include "dlssupscaler.h"
#include "imguimanager.h"
#include "proceduralscene.h"
#include "proceduralio.h"
#include "projectmanager.h"
#include "terrainediting.h"
#include "vertexdeformation.h"
#include "nrddenoiser.h"
#include "raytracing.h"
#include "world.h"
#include "rendering/field/fieldmeshbridge.h"
#include "rendering/field/fieldmesheditorbake.h"
#include "rendering/field/fieldrecipe.h"
#include "rendering/field/planetpatchpreview.h"
#include "rendering/field/planetadaptivedemo.h"
#include "rendering/field/fieldstudiobake.h"
#include "rendering/field/planetglobesettings.h"
#include "rendering/field/planetcamera.h"
#include "daynightcycle.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <chrono>
#include <exception>
#include <future>
#include <fstream>
#include <optional>

namespace
{
    UnifiedField::Vec3 FindScenicPlanetDirection(int presetKind)
    {
        namespace Geo = UnifiedField::PlanetPreviewGeometry;
        const auto& settings = UnifiedField::PlanetGlobe::GetSettings();
        UnifiedField::Vec3 bestDir{0.0, 1.0, 0.0};
        double bestScore = -1e9;

        // Global Fibonacci sphere search so presets find authentic soaring mountain ranges,
        // lush valley rivers, or equatorial coastal mountains.
        constexpr int sampleCount = 720;
        constexpr double goldenAngle = 2.3999632297286533;
        for (int i = 0; i < sampleCount; ++i)
        {
            double polarAngle = 0.04 + 0.85 * std::sqrt(double(i) / double(sampleCount));
            if (presetKind == 2)
            {
                // Equator belt search (latitude within +/- 15 degrees)
                polarAngle = 1.57079632679 + (double(i % 61) / 60.0 - 0.5) * 0.52;
            }
            const double azimuth = double(i) * goldenAngle;
            const double sinP = std::sin(polarAngle);
            const UnifiedField::Vec3 dir{sinP * std::cos(azimuth), std::cos(polarAngle), sinP * std::sin(azimuth)};
            const auto sample = PlanetRelief::EvaluateDetailed(
                dir, Geo::EarthSurfaceWindow.seed, double(settings.RiverStrength),
                double(settings.CliffStrataStrength), double(settings.SeaLevelOffsetMetres));

            double score = -1e6;
            if (presetKind == 0)
            {
                // Dramatic high mountain peaks with steep cliffs and alpine relief
                score = sample.TerrainHeightMetres + sample.MountainMask * 3200.0 + sample.CliffMask * 1400.0;
            }
            else if (presetKind == 1)
            {
                // Scenic valley riverbank surrounded by forest & nearby mountains
                const double bankWeight = 1.0 - std::abs(sample.RiverMask - 0.18) * 4.2;
                if (sample.TerrainHeightMetres > settings.SeaLevelOffsetMetres + 15.0 &&
                    sample.TerrainHeightMetres < 1400.0)
                {
                    score = sample.ForestSuitability * 2.4 + bankWeight * 2.2 + sample.MountainMask * 1.4 -
                            sample.AridMask * 1.5;
                }
            }
            else
            {
                // Equator mountain/coastline view
                if (sample.TerrainHeightMetres > settings.SeaLevelOffsetMetres + 80.0)
                {
                    score = sample.TerrainHeightMetres * 0.6 + sample.MountainMask * 2500.0 +
                            sample.CliffMask * 1200.0 + sample.ForestSuitability * 800.0;
                }
            }

            if (score > bestScore)
            {
                bestScore = score;
                bestDir = dir;
            }
        }
        return bestDir;
    }

    void DrawGlobeGroundView()
    {
        namespace Nav = EditorSceneNavigation;
        namespace Geo = UnifiedField::PlanetPreviewGeometry;
        namespace Globe = UnifiedField::PlanetGlobe;
        namespace PCam = UnifiedField::PlanetCamera;

        EntityID id;
        if (!ProceduralScene::WantsGpuGlobe() || !Nav::GetEditorCamera(id))
        {
            return;
        }

        auto& transform = ComponentManager::GetComponentUnchecked<TransformComponent>(id);
        auto& camera = ComponentManager::GetComponentUnchecked<CameraComponent>(id);
        if (camera.IsOrthographic || camera.Animation.IsActive)
        {
            return;
        }

        static Registry::EntityRef saved{};
        static XMFLOAT3 savedPosition{};
        static XMFLOAT3 savedRotation{};
        static XMFLOAT3 savedTarget{};
        static XMFLOAT3 savedUp{};
        static EntityID savedLockOn = g_kINVALID_ENTITY;
        static float savedPivot = 1.0f;
        const bool canReturn = (saved.Id == id && Registry::IsCurrent(saved));

        auto saveOriginalCamera = [&]()
        {
            if (!canReturn)
            {
                saved = Registry::GetEntityRef(id);
                savedPosition = transform.Position;
                savedRotation = transform.Rotation;
                savedTarget = camera.Target;
                savedUp = camera.Up;
                savedLockOn = camera.LockOnTarget;
                savedPivot = Nav::PivotDistance();
            }
        };

        auto applyPlanetCameraToEntity = [&]()
        {
            auto& pcam = PCam::Get();
            if (Globe::IsPlanetCameraModeEnabled())
            {
                PCam::Vec3d right{};
                PCam::Vec3d camUp{};
                PCam::Vec3d ahead{};
                pcam.GetBasis(right, camUp, ahead);
                transform.Position = {static_cast<float>(pcam.Eye.x), static_cast<float>(pcam.Eye.y),
                                      static_cast<float>(pcam.Eye.z)};
                camera.Target = {transform.Position.x + static_cast<float>(ahead.x),
                                 transform.Position.y + static_cast<float>(ahead.y),
                                 transform.Position.z + static_cast<float>(ahead.z)};
                camera.Up = {static_cast<float>(camUp.x), static_cast<float>(camUp.y), static_cast<float>(camUp.z)};
            }
            else
            {
                pcam.SyncToStandardCamera(transform.Position, transform.Rotation, camera.Target, camera.Up);
                PCam::Reset();
            }
            camera.LockOnTarget = g_kINVALID_ENTITY;
            transform.IsDirty = true;
            Nav::Focus().Active = false;
            Camera::NotifyCut();
        };

        auto jumpToPlanetPoint = [&](UnifiedField::Vec3 unitDir, double altitudeAboveSurfaceMetres,
                                     double pitchRad)
        {
            saveOriginalCamera();
            const auto& settings = Globe::GetSettings();
            const auto sample = PlanetRelief::EvaluateDetailed(
                unitDir, Geo::EarthSurfaceWindow.seed, double(settings.RiverStrength),
                double(settings.CliffStrataStrength), double(settings.SeaLevelOffsetMetres));
            double surfaceHeight = sample.TerrainHeightMetres;
            if (sample.HasWater)
            {
                surfaceHeight = (std::max)(sample.TerrainHeightMetres, sample.WaterHeightMetres);
            }
            const double totalRadiusMetres = Geo::EarthSurfaceWindow.radius + surfaceHeight + altitudeAboveSurfaceMetres;
            const double totalRadiusScene = totalRadiusMetres / Geo::MetresPerSceneUnit;
            constexpr auto centre = Geo::CentreScene();

            const PCam::Vec3d eyeScene{
                centre.x + unitDir.x * totalRadiusScene,
                centre.y + unitDir.y * totalRadiusScene,
                centre.z + unitDir.z * totalRadiusScene};
            PCam::Vec3d refAxis{0.0, 1.0, 0.0};
            if (std::abs(unitDir.y) > 0.85)
            {
                refAxis = {0.0, 0.0, 1.0};
            }
            const PCam::Vec3d headingHint = PCam::Normalize(PCam::Cross(refAxis, {unitDir.x, unitDir.y, unitDir.z}),
                                                            {0.0, 0.0, 1.0});
            PCam::Get().SetHorizonView(eyeScene, headingHint, pitchRad);
            applyPlanetCameraToEntity();
        };

        {
            const bool isPlanetMode = Globe::IsPlanetCameraModeEnabled();
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted("カメラ操作:");
            ImGui::SameLine();
            if (ImGui::RadioButton("通常##PlanetCamModeStd", !isPlanetMode))
            {
                Nav::SetPlanetCameraMode(Globe::CameraNavigationMode::Standard);
            }
            ImGui::SetItemTooltip("通常のエディターカメラ操作（ワールド Y 軸固定）");
            ImGui::SameLine();
            if (ImGui::RadioButton("地球（水平追従）##PlanetCamModeEarth", isPlanetMode))
            {
                Nav::SetPlanetCameraMode(Globe::CameraNavigationMode::Planet);
            }
            ImGui::SetItemTooltip("地球向けの倍精度ホライゾンカメラ（赤道・極地で水平維持）");
        }

        if (ImGui::Button("軌道ビュー（宇宙）"))
        {
            saveOriginalCamera();
            constexpr auto centre = Geo::CentreScene();
            const double orbitRadiusScene = (Geo::EarthSurfaceWindow.radius + 11500000.0) / Geo::MetresPerSceneUnit;
            const PCam::Vec3d eyeScene{
                centre.x,
                centre.y + orbitRadiusScene * 0.42,
                centre.z - orbitRadiusScene * 0.91};
            const PCam::Vec3d targetScene{
                centre.x,
                centre.y + Geo::EarthSurfaceWindow.radius * 0.35 / Geo::MetresPerSceneUnit,
                centre.z};
            PCam::Get().SetLook(eyeScene, targetScene);
            applyPlanetCameraToEntity();
        }
        ImGui::SameLine();
        if (ImGui::Button("山脈・絶景"))
        {
            const auto peakDir = FindScenicPlanetDirection(0);
            jumpToPlanetPoint(peakDir, 420.0, -0.14);
        }
        ImGui::SameLine();
        if (ImGui::Button("川と森・地表"))
        {
            const auto riverDir = FindScenicPlanetDirection(1);
            jumpToPlanetPoint(riverDir, 12.0, -0.12);
        }

        if (ImGui::Button("赤道（山脈・海）"))
        {
            const auto eqDir = FindScenicPlanetDirection(2);
            jumpToPlanetPoint(eqDir, 280.0, -0.14);
        }
        ImGui::SameLine();
        if (ImGui::Button("地表へ（高さ 2 m）"))
        {
            const auto groundDir = FindScenicPlanetDirection(1);
            jumpToPlanetPoint(groundDir, 2.5, -0.06);
        }
        if (canReturn)
        {
            ImGui::SameLine();
            if (ImGui::Button("元の視点に戻る"))
            {
                Nav::Focus().Active = false;
                transform.Position = savedPosition;
                transform.Rotation = savedRotation;
                transform.IsDirty = true;
                camera.Target = savedTarget;
                camera.Up = savedUp;
                camera.LockOnTarget = savedLockOn;
                Nav::PivotDistance() = savedPivot;
                if (Globe::IsPlanetCameraModeEnabled())
                {
                    PCam::Get().SyncFromFloatCamera(savedPosition, savedTarget);
                }
                else
                {
                    PCam::Reset();
                }
                saved = {};
                Camera::NotifyCut();
            }
        }

        if (ImGui::CollapsingHeader("地球規模プロシージャル & 大気設定", ImGuiTreeNodeFlags_DefaultOpen))
        {
            auto& settings = Globe::GetSettings();
            ImGui::Checkbox("地球規模大気（Rayleigh/Mie/Ozone）", &settings.EnableAtmosphere);
            ImGui::SameLine();
            ImGui::Checkbox("軌道雲レイヤー", &settings.EnableOrbitalClouds);

            ImGui::Checkbox("海・川（水面）", &settings.EnableWater);
            ImGui::SameLine();
            ImGui::Checkbox("岩・崖クラッグ", &settings.EnableRocks);
            ImGui::SameLine();
            ImGui::Checkbox("木・森林", &settings.EnableTrees);

            ImGui::SliderFloat("大気散乱の強さ", &settings.AtmosphereIntensity, 0.0f, 2.5f, "%.2f");
            ImGui::SliderFloat("大気の霞み（エアロゾル）", &settings.HazeDensity, 0.0f, 3.0f, "%.2f");
            ImGui::SliderFloat("軌道雲の被覆率", &settings.OrbitalCloudCoverage, 0.0f, 1.0f, "%.2f");

            ImGui::Separator();
            ImGui::SliderFloat("川・渓谷の規模", &settings.RiverStrength, 0.0f, 1.5f, "%.2f");
            ImGui::SliderFloat("崖・地層の強調", &settings.CliffStrataStrength, 0.0f, 1.5f, "%.2f");
            ImGui::SliderFloat("海面オフセット (m)", &settings.SeaLevelOffsetMetres, -300.0f, 300.0f, "%.0f");
            ImGui::SliderFloat("岩・崖の密度", &settings.RockDensity, 0.0f, 2.0f, "%.2f");
            ImGui::SliderFloat("森・樹木の密度", &settings.ForestDensity, 0.0f, 2.0f, "%.2f");
            ImGui::SliderFloat("LOD 分割しきい値 (px)", &settings.LodDetailPixels, 18.0f, 128.0f, "%.0f");
            ImGui::Checkbox("LOD 固定（検査用）", &settings.FreezeLod);

            ImGui::Separator();
            bool sunModified = ImGui::Checkbox("手動太陽方向（大気・陰影）", &settings.UseManualSun);
            if (settings.UseManualSun)
            {
                if (ImGui::SliderFloat("太陽高度 (度)", &settings.ManualSunElevationDeg, -10.0f, 85.0f, "%.1f"))
                {
                    sunModified = true;
                }
                if (ImGui::SliderFloat("太陽方位 (度)", &settings.ManualSunAzimuthDeg, -180.0f, 180.0f, "%.1f"))
                {
                    sunModified = true;
                }
                if (ImGui::SmallButton("夕焼け"))
                {
                    settings.ManualSunElevationDeg = 3.5f;
                    settings.HazeDensity = 1.65f;
                    sunModified = true;
                }
                ImGui::SameLine();
                if (ImGui::SmallButton("日中"))
                {
                    settings.ManualSunElevationDeg = 32.0f;
                    settings.HazeDensity = 1.0f;
                    sunModified = true;
                }
                ImGui::SameLine();
                if (ImGui::SmallButton("薄明（トワイライト）"))
                {
                    settings.ManualSunElevationDeg = -1.5f;
                    settings.HazeDensity = 1.4f;
                    sunModified = true;
                }

                if (sunModified)
                {
                    float sx = 0.0f;
                    float sy = 1.0f;
                    float sz = 0.0f;
                    Globe::ResolveManualSunDirection(settings, sx, sy, sz);
                    for (EntityID sunId : World::GetView<SunComponent, TransformComponent, LightComponent>())
                    {
                        const auto& sunComp = ComponentManager::GetComponentUnchecked<SunComponent>(sunId);
                        auto& sunTransform = ComponentManager::GetComponentUnchecked<TransformComponent>(sunId);
                        sunTransform.Position = {sunComp.Target.x + sx * 60.0f, sunComp.Target.y + sy * 60.0f,
                                                 sunComp.Target.z + sz * 60.0f};
                        sunTransform.IsDirty = true;

                        auto& sunLight = ComponentManager::GetComponentUnchecked<LightComponent>(sunId);
                        sunLight.Direction = {sx, sy, sz};
                    }
                }
            }
            Globe::Sanitize(settings);
        }
    }

    const char* kNoiseNames[] = {"Perlin",     "Value",       "Worley (Cellular)",     "fBm",
                                 "Ridged fBm", "Domain Warp", "Composite / 複合ノイズ"};
    const char* kMotionNames[] = {"Wave / 波", "Orbit / 軌道", "Noise / ゆらぎ"};

    struct FieldBake
    {
        FieldSurface::Status Status = FieldSurface::Status::InvalidGrid;
        FieldSurface::Mesh Mesh;
        UnifiedField::PlanetNestedEarth::Focus NestedFocus{};
        UnifiedField::FieldStudioBake::GlobeFocus GlobeFocus{};
    };

    bool DrawCrossFaceEarthFocus(UnifiedField::FieldStudioBake::GlobeFocus& focus)
    {
        const auto old = focus;
        ImGui::SliderFloat("経度 (度)", &focus.longitude, -180.0f, 180.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
        ImGui::SliderFloat("緯度 (度)", &focus.latitude, -90.0f, 90.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
        if (ImGui::SmallButton("2面の境界を試す"))
            focus = {45.0f, 0.0f};
        ImGui::SameLine();
        if (ImGui::SmallButton("経緯度をリセット"))
            focus = {};
        return !UnifiedField::FieldStudioBake::SameFocus(old, focus);
    }

    // A map of the selected direction on the -Z cube face, not a height map.
    // Keep only the canonical snapped key as editor state.
    bool DrawNestedEarthFocus(UnifiedField::PlanetNestedEarth::Focus& focus)
    {
        namespace Nested = UnifiedField::PlanetNestedEarth;
        constexpr Nested::Request defaults{};
        constexpr float extent = static_cast<float>(defaults.coarseCells << defaults.levels);
        constexpr float limit = 1.0f - 6.0f / defaults.coarseCells;
        const auto old = focus;
        const auto update = [&](float u, float v)
        {
            Nested::Focus snapped{};
            if (Nested::SnapFocus(defaults, u, v, snapped))
                focus = snapped;
        };

        const float side = std::clamp(ImGui::GetContentRegionAvail().x, 1.0f, ImGui::GetFontSize() * 12.0f);
        const ImVec2 top = ImGui::GetCursorScreenPos();
        const auto point = [&](float u, float v) -> ImVec2
        {
            return {top.x + (u + 1.0f) * side * 0.5f, top.y + (1.0f - v) * side * 0.5f};
        };
        ImGui::InvisibleButton("##NestedEarthFocusMap", {side,side});
        if (ImGui::IsItemActive() && ImGui::IsMouseDown(ImGuiMouseButton_Left))
        {
            const ImVec2 mouse = ImGui::GetMousePos();
            update(2.0f * (mouse.x - top.x) / side - 1.0f, 1.0f - 2.0f * (mouse.y - top.y) / side);
        }
        const float padding = std::min(3.0f, side * 0.03f);
        ImDrawList* draw = ImGui::GetWindowDrawList();
        draw->AddRectFilled(top, point(1, -1), ImGui::GetColorU32(ImGuiCol_FrameBg));
        draw->AddRect(point(-limit, limit), point(limit, -limit), ImGui::GetColorU32(ImGuiCol_Border));
        draw->AddLine(point(-limit, 0), point(limit, 0), ImGui::GetColorU32(ImGuiCol_Border));
        draw->AddLine(point(0, limit), point(0, -limit), ImGui::GetColorU32(ImGuiCol_Border));
        draw->AddCircleFilled(point(focus.u / extent, focus.v / extent), padding + 0.5f,
                              ImGui::GetColorU32(ImGuiCol_SliderGrabActive));
        ImGui::SetItemTooltip("内枠をクリックまたはドラッグして詳細地形の中心を指定します。");

        float uv[]{focus.u / extent, focus.v / extent};
        if (ImGui::SliderFloat2("詳細位置 (U, V)", uv, -limit, limit, "%.3f", ImGuiSliderFlags_AlwaysClamp))
            update(uv[0], uv[1]);
        if (ImGui::SmallButton("面の中央に戻す"))
            focus = {};
        return old.u != focus.u || old.v != focus.v;
    }

    const char* FieldBakeError(FieldSurface::Status error)
    {
        switch (error)
        {
        case FieldSurface::Status::InvalidGrid: return "サンプリング範囲または解像度が無効です。";
        case FieldSurface::Status::InvalidSample: return "フィールドの評価で無効な値を検出しました。";
        case FieldSurface::Status::LimitExceeded: return "生成予算を超えました。解像度を下げてください。";
        default: return "サンプリング範囲に表面がありません。";
        }
    }

    constexpr const wchar_t* kFieldRecipeFilter = L"Field Studio recipe (*.fieldrecipe)\0*.fieldrecipe\0";

    bool IsFieldRecipePath(const std::filesystem::path& path)
    {
        const auto extension = path.extension().wstring();
        return CompareStringOrdinal(extension.c_str(), -1, L".fieldrecipe", -1, TRUE) == CSTR_EQUAL;
    }

    // Stage in the selected directory, then publish without REPLACE_EXISTING.
    // A collision, partial write, or failed rename never truncates an existing file.
    bool PublishFieldRecipe(const std::filesystem::path& path, const std::string& data)
    {
        static unsigned nonce = 0;
        for (int i = 0; i < 8; ++i)
        {
            const auto staging = path.parent_path() / (L".field-recipe-" + std::to_wstring(GetCurrentProcessId()) +
                                                       L"-" + std::to_wstring(++nonce) + L".tmp");
            HANDLE file = CreateFileW(staging.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                      FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file == INVALID_HANDLE_VALUE)
            {
                const auto error = GetLastError();
                if (error == ERROR_FILE_EXISTS || error == ERROR_ALREADY_EXISTS)
                    continue;
                return false;
            }
            DWORD written = 0;
            const auto size = static_cast<DWORD>(data.size()); // Serialize emits a short bounded ASCII record.
            const bool flushed = WriteFile(file, data.data(), size, &written, nullptr) &&
                                 written == size && FlushFileBuffers(file);
            const bool closed = CloseHandle(file);
            if (flushed && closed && MoveFileExW(staging.c_str(), path.c_str(), 0))
                return true;
            DeleteFileW(staging.c_str());
            return false;
        }
        return false;
    }

    void SaveFieldRecipe(const FieldRecipes::Recipe& recipe, std::string& status)
    {
        std::string data;
        if (!FieldRecipes::Serialize(recipe, data))
        {
            status = "レシピの設定値が範囲外です。";
            return;
        }
        std::filesystem::path path;
        if (!ProceduralIO::SaveFileDialog(kFieldRecipeFilter, L"fieldrecipe", L"field.fieldrecipe", path))
            return;
        if (!IsFieldRecipePath(path))
        {
            status = "保存先は .fieldrecipe を指定してください。";
            return;
        }
        status = PublishFieldRecipe(path, data)
                     ? "SDFレシピを保存しました。シーンは変更していません。"
                     : "レシピを保存できませんでした。上書きは行いません。新しい名前と書き込める場所を指定してください。";
    }

    bool LoadFieldRecipe(FieldRecipes::Recipe& recipe, std::string& status)
    {
        std::filesystem::path path;
        if (!ProceduralIO::OpenFileDialog(kFieldRecipeFilter, path))
            return false;
        if (!IsFieldRecipePath(path))
        {
            status = ".fieldrecipe ファイルを選択してください。";
            return false;
        }
        std::ifstream stream(path, std::ios::binary);
        std::array<char, FieldRecipes::MaxRecipeBytes + 1> bytes{};
        stream.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        if (stream.bad() || (stream.fail() && !stream.eof()))
        {
            status = "レシピのファイルを読み込めません。";
            return false;
        }
        switch (FieldRecipes::Parse(std::string_view(bytes.data(), static_cast<std::size_t>(stream.gcount())), recipe))
        {
        case FieldRecipes::ParseStatus::Ok:
            status = "レシピを読み込みました。表面を生成すると配置できます。";
            return true;
        case FieldRecipes::ParseStatus::UnsupportedVersion:
            status = "このバージョンのレシピには対応していません。";
            break;
        case FieldRecipes::ParseStatus::InvalidParameters:
            status = "レシピに未対応のプリセットまたは範囲外の設定があります。";
            break;
        case FieldRecipes::ParseStatus::TooLarge:
            status = "レシピのファイルが大きすぎます。";
            break;
        default:
            status = "レシピ形式が正しくありません。";
            break;
        }
        return false;
    }

    using VolumeRecipe = FieldVolumePreviewWindow::Assets::Recipe;
    constexpr const wchar_t* kFieldVolumeFilter = L"Field volume (*.fieldvolume)\0*.fieldvolume\0";

    bool IsFieldVolumePath(const std::filesystem::path& path)
    {
        const auto extension = path.extension().wstring();
        return CompareStringOrdinal(extension.c_str(), -1, L".fieldvolume", -1, TRUE) == CSTR_EQUAL;
    }

    void SaveFieldVolume(const VolumeRecipe& recipe, std::string& status)
    {
        std::string data;
        if (!FieldVolumePreviewWindow::Assets::Serialize(recipe, data))
        {
            status = "ボリュームの設定値が範囲外です。";
            return;
        }
        std::filesystem::path path;
        if (!ProceduralIO::SaveFileDialog(kFieldVolumeFilter, L"fieldvolume", L"nebula.fieldvolume", path))
            return;
        if (!IsFieldVolumePath(path))
        {
            status = "保存先は .fieldvolume を指定してください。";
            return;
        }
        status = PublishFieldRecipe(path, data)
                   ? "ボリュームのレシピを保存しました。"
                   : "保存できませんでした。既存ファイルは上書きしません。";
    }

    bool LoadFieldVolume(VolumeRecipe& recipe, std::string& status)
    {
        namespace Assets = FieldVolumePreviewWindow::Assets;
        std::filesystem::path path;
        if (!ProceduralIO::OpenFileDialog(kFieldVolumeFilter, path))
            return false;
        if (!IsFieldVolumePath(path))
        {
            status = ".fieldvolume ファイルを選択してください。";
            return false;
        }
        std::ifstream stream(path, std::ios::binary);
        std::array<char, Assets::MaxRecipeBytes + 1> bytes{};
        stream.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        if (stream.bad() || (stream.fail() && !stream.eof()))
        {
            status = "ボリュームのレシピを読み込めません。";
            return false;
        }
        switch (Assets::Parse(std::string_view(bytes.data(), static_cast<std::size_t>(stream.gcount())), recipe))
        {
        case Assets::Status::Ok:
            status = "レシピを読み込みました。表示設定は変更していません。";
            return true;
        case Assets::Status::UnsupportedVersion:
        case Assets::Status::UnsupportedModel: status = "未対応のバージョンかボリューム形式です。"; break;
        case Assets::Status::FileLimit: status = "ボリュームのレシピが大きすぎます。"; break;
        default: status = "ボリュームのレシピの形式または数値が無効です。"; break;
        }
        return false;
    }

    void DrawRecipeParameters(FieldRecipes::Recipe& recipe)
    {
        using namespace FieldRecipes;
        ImGui::SliderInt("一辺のセル数", &recipe.Resolution, MinCells, MaxCells, "%d", ImGuiSliderFlags_AlwaysClamp);
        ImGui::SliderScalar("一様スケール", ImGuiDataType_Double, &recipe.Scale, &MinScale, &MaxScale,
                            "%.2f", ImGuiSliderFlags_AlwaysClamp);
        ImGui::SliderScalar("Y軸回転", ImGuiDataType_Double, &recipe.YawDegrees, &MinYawDegrees, &MaxYawDegrees,
                            "%.1f°", ImGuiSliderFlags_AlwaysClamp);
        ImGui::SliderScalar("等値面オフセット", ImGuiDataType_Double, &recipe.IsoOffset, &MinIsoOffset, &MaxIsoOffset,
                            "%.3f", ImGuiSliderFlags_AlwaysClamp);
        ImGui::SetItemTooltip("正でふくらませ、負で削ります。スケールを掛ける前のモデル座標です。");
        if (ImGui::SmallButton("数値を既定に戻す"))
            recipe = {recipe.Shape};
    }

    // The slice uses the same evaluator and bounds as mesh extraction, not a second preview shape.
    void DrawFieldSlice(const FieldRecipes::Recipe& recipe)
    {
        const FieldRecipes::Evaluator evaluator(recipe);
        const auto bounds = evaluator.WorldBounds();
        const auto zMin = static_cast<float>(bounds.min.z), zMax = static_cast<float>(bounds.max.z);
        static float sliceZ = 0.0f;
        sliceZ = std::clamp(sliceZ, zMin, zMax);
        ImGui::SliderFloat("断面位置 Z", &sliceZ, zMin, zMax, "%.2f", ImGuiSliderFlags_AlwaysClamp);
        sliceZ = std::isfinite(sliceZ) ? std::clamp(sliceZ, zMin, zMax) : 0.0f;
        constexpr int width = 56, height = 42;
        static std::array<ImU32, width * height> colors;
        static std::optional<FieldRecipes::Recipe> cachedRecipe;
        static float cachedZ = 0.0f;
        if (cachedRecipe != recipe || cachedZ != sliceZ)
        {
            const double dx = (bounds.max.x - bounds.min.x) / width;
            const double dy = (bounds.max.y - bounds.min.y) / height;
            for (int y = 0; y < height; ++y)
            {
                for (int x = 0; x < width; ++x)
                {
                    const auto sample =
                        evaluator.WorldSample({bounds.min.x + (x + 0.5) * dx, bounds.max.y - (y + 0.5) * dy, sliceZ});
                    colors[y * width + x] = !sample.IsValid() ? IM_COL32(230, 55, 125, 255)
                        : sample.value < 0.0 ? IM_COL32(72, 166, 155, 255) : IM_COL32(32, 39, 51, 255);
                }
            }
            cachedRecipe = recipe;
            cachedZ = sliceZ;
        }
        const float w = std::clamp(ImGui::GetContentRegionAvail().x, 1.0f, 300.0f);
        const float h = w * static_cast<float>((bounds.max.y - bounds.min.y) / (bounds.max.x - bounds.min.x));
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        // Fill runs of equal sign instead of issuing a rectangle for every voxel.
        auto* draw = ImGui::GetWindowDrawList();
        for (int y = 0; y < height; ++y)
        {
            for (int x = 0; x < width;)
            {
                const auto color = colors[y * width + x];
                int end = x + 1;
                while (end < width && colors[y * width + end] == color)
                    ++end;
                draw->AddRectFilled({origin.x + w * x / width, origin.y + h * y / height},
                                    {origin.x + w * end / width, origin.y + h * (y + 1) / height}, color);
                x = end;
            }
        }
        ImGui::Dummy({w, h});
        ImGui::TextDisabled("XY 断面  緑: 内側 / 濃紺: 外側 / 赤: 無効");
    }

    bool DrawNoiseParameters(Procedural::BasicNoiseSettings& noise)
    {
        bool changed = ImGui::InputScalar("Seed", ImGuiDataType_U32, &noise.Seed);
        changed |= ImGui::SliderFloat("周波数", &noise.Frequency, 0.005f, 0.5f, "%.3f");
        changed |= ImGui::SliderInt("オクターブ", &noise.Octaves, 1, 8);
        changed |= ImGui::SliderFloat("振幅の減衰", &noise.Persistence, 0.0f, 1.0f);
        changed |= ImGui::SliderFloat("周波数の倍率", &noise.Lacunarity, 1.0f, 4.0f);
        changed |= ImGui::SliderFloat("Warp 強度", &noise.WarpStrength, 0.0f, 10.0f);
        return changed;
    }

    void DrawNoisePreview(const Procedural::TerrainSettings& settings, bool changed)
    {
        constexpr int side = 48;
        static vector<float> preview;
        if (changed || preview.empty())
        {
            auto previewSettings = settings;
            previewSettings.Resolution = side - 1;
            previewSettings.Height = 0.5f;
            previewSettings.BaseHeight = 0.5f;
            preview = Procedural::BuildHeightMap(previewSettings);
        }
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        const ImVec2 available = ImGui::GetContentRegionAvail();
        const float extent = (max)(0.0f, (min)({available.x, available.y, 240.0f}));
        const float cell = extent / side;
        ImDrawList* drawList = ImGui::GetWindowDrawList();
        for (int row = 0; row < side; ++row)
        {
            for (int column = 0; column < side; ++column)
            {
                const float height = preview[row * side + column];
                const ImU32 color = ImGui::ColorConvertFloat4ToU32(ImVec4(height, height, height, 1.0f));
                drawList->AddRectFilled(ImVec2(origin.x + column * cell, origin.y + row * cell),
                                        ImVec2(origin.x + (column + 1) * cell, origin.y + (row + 1) * cell), color);
            }
        }
        ImGui::Dummy(ImVec2(extent, extent));
    }
}

namespace FieldStudioHooks
{
    void Shutdown()
    {
        FieldVolumePreviewWindow::Shutdown();
        FieldGraphWindow::Shutdown();
    }
    bool HasFocus() { return FieldGraphWindow::HasFocus(); }
}

// The preset, graph, and asset-drop paths share one mesh upload and Undo edit.
bool ImGuiManager::PlaceFieldMesh(const FieldSurface::Mesh& mesh, const char* name, const float* position)
{
    if (mesh.indices.empty() || !std::isfinite(position[0]) || !std::isfinite(position[1]) ||
        !std::isfinite(position[2]))
        return false;
    auto entity = World::CreateEntity();
    if (!entity.IsValid())
        return false;
    bool uploaded = false;
    try
    {
        entity.Add<TransformComponent>().Add<MeshComponent>().Add<MaterialComponent>().Add<NameComponent>();
        entity.SetName(std::string(name) + " " + std::to_string(entity.GetID()));
        auto& transform = entity.Get<TransformComponent>();
        transform.Position = {position[0], position[1], position[2]};
        XMStoreFloat4x4(&transform.WorldMatrix, XMMatrixTranslation(position[0], position[1], position[2]));
        transform.IsDirty = true;
        auto& material = entity.Get<MaterialComponent>();
        material.ShaderClassMode = MaterialMode::Manual;
        material.ShaderClass = ShaderClass::PBR;
        material.UseTexture = false;
        uploaded = FieldMeshBridge::Upload(entity.GetID(), mesh);
    }
    catch (const std::exception&)
    {
        // A failed setup or GPU allocation must not leave an entity or an Undo record.
    }
    if (!uploaded)
    {
        World::DestroyEntity(entity);
        return false;
    }
    EntitySnapshot missing{};
    missing.Entity = entity.GetID();
    PushUndoSnapshot(missing);
    SelectEntity(entity.GetID());
    return true;
}

void ImGuiManager::DrawProceduralWindow()
{
    ImGui::SetNextWindowSize(ImVec2(800.0f, 670.0f), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSizeConstraints(ImVec2(600.0f, 360.0f), ImVec2(FLT_MAX, FLT_MAX));
    if (!EditorWindowRegistry::BeginEditorWindow("プロシージャルエディター", &m_ShowProceduralWindow))
    {
        ImGui::End();
        return;
    }
    static Procedural::TerrainSettings settings;
    static Procedural::TerrainEditState terrainEdit;
    static char presetPath[260] = "Save/terrain.proc";
    static string status;
    const float statusHeight = ImGui::GetTextLineHeightWithSpacing() * 2.0f;
    if (ImGui::BeginTabBar("ProceduralTabs"))
    {
        if (ImGui::BeginTabItem("地形・マップ"))
        {
            const bool selectedTerrain = Registry::IsAlive(m_SelectedEntity) &&
                                         ComponentManager::HasComponent<ProceduralTerrainComponent>(m_SelectedEntity);
            const auto* selectedSettings =
                selectedTerrain
                    ? &ComponentManager::GetComponentUnchecked<ProceduralTerrainComponent>(m_SelectedEntity).Settings
                    : nullptr;
            const bool synchronized = terrainEdit.SynchronizeSelection(
                selectedTerrain ? m_SelectedEntity : Procedural::TerrainEditState::InvalidTarget, selectedSettings);
            if (synchronized && selectedTerrain)
            {
                settings = terrainEdit.GetSettings();
            }
            ImVec2 contentSize = ImGui::GetContentRegionAvail();
            contentSize.y = (max)(1.0f, contentSize.y - statusHeight - ImGui::GetStyle().ItemSpacing.y);
            const float previewWidth = clamp(contentSize.x * 0.32f, 160.0f, 260.0f);
            const float controlsWidth = contentSize.x - previewWidth - ImGui::GetStyle().ItemSpacing.x;
            ImGui::BeginChild("TerrainControls", ImVec2(controlsWidth, contentSize.y));
            bool liveUpdate = ProceduralScene::GetLiveUpdate();
            if (ImGui::Checkbox("選択した地形をリアルタイムで更新", &liveUpdate))
            {
                ProceduralScene::SetLiveUpdate(liveUpdate);
            }
            int method = static_cast<int>(settings.Noise.Method);
            bool changed = ImGui::Combo("生成手法", &method, kNoiseNames, IM_ARRAYSIZE(kNoiseNames)) || synchronized;
            settings.Noise.Method = static_cast<Procedural::NoiseMethod>(method);
            if (settings.Noise.Method == Procedural::NoiseMethod::Composite)
            {
                changed |= ImGui::SliderInt("合成するノイズ数", &settings.Noise.LayerCount, 2, 5);
                ImGui::SeparatorText("共通パラメータ");
                changed |= DrawNoiseParameters(settings.Noise);
                ImGui::TextWrapped("共通値を調整して一括反映してください。個別設定は反映するまで保持されます。");
                if (ImGui::Button("共通パラメータを全ノイズに反映"))
                {
                    Procedural::ApplyCommonNoiseParameters(settings.Noise);
                    changed = true;
                }
                ImGui::SeparatorText("個別パラメータ");
                ImGui::TextWrapped("合成比率で重み付き平均を取ります。比率が 0 のノイズは合成しません。");
                for (int index = 0; index < settings.Noise.LayerCount; ++index)
                {
                    ImGui::PushID(index);
                    auto& layer = settings.Noise.Layers[index];
                    if (ImGui::TreeNodeEx("Layer", ImGuiTreeNodeFlags_DefaultOpen, "ノイズ %d", index + 1))
                    {
                        int layerMethod = static_cast<int>(layer.Noise.Method);
                        changed |=
                            ImGui::Combo("ノイズの種類", &layerMethod, kNoiseNames, IM_ARRAYSIZE(kNoiseNames) - 1);
                        layer.Noise.Method = static_cast<Procedural::NoiseMethod>(layerMethod);
                        changed |= ImGui::SliderFloat("合成比率", &layer.Weight, 0.0f, 5.0f);
                        changed |= DrawNoiseParameters(layer.Noise);
                        ImGui::TreePop();
                    }
                    ImGui::PopID();
                }
            }
            else
            {
                changed |= DrawNoiseParameters(settings.Noise);
            }
            changed |= ImGui::SliderInt("チャンク表示半径", &settings.ChunkRadius, 0, 3);
            ImGui::SetItemTooltip("0 は単一メッシュ。1〜3 はカメラの周囲を XZ 方向に読み込みます。");
            const bool streamed = settings.ChunkRadius > 0;
            if (streamed && settings.Resolution > 32)
            {
                settings.Resolution = 32;
                changed = true;
            }
            changed |= ImGui::SliderInt("解像度", &settings.Resolution, 4, streamed ? 32 : 256);
            changed |= ImGui::SliderFloat(streamed ? "チャンクの幅" : "マップの幅", &settings.Size, 1.0f, 500.0f,
                                          "%.1f m");
            changed |= ImGui::SliderFloat("高さ", &settings.Height, 0.0f, 100.0f, "%.1f m");
            changed |= ImGui::SliderFloat("基準の高さ", &settings.BaseHeight, -100.0f, 100.0f, "%.1f m");
            const int resolution = std::clamp(settings.Resolution, 4, streamed ? 32 : 256);
            ImGui::Text(streamed ? "チャンクあたりの三角形: %d" : "三角形: %d", resolution * resolution * 2);
            if (ImGui::Button("新しい地形を生成"))
            {
                const EntityID created = ProceduralScene::GenerateTerrain(settings);
                if (created != g_kINVALID_ENTITY)
                {
                    EntitySnapshot before;
                    before.Entity = created;
                    PushUndoSnapshot(before);
                    m_SelectedEntity = created;
                    status = "地形を生成しました。";
                }
                else
                {
                    status = "地形の生成に失敗しました。";
                }
            }
            ImGui::SameLine();
            ImGui::BeginDisabled(!selectedTerrain);
            if (ImGui::Button("選択した地形を更新"))
            {
                const auto before = CaptureEntity(m_SelectedEntity);
                if (ProceduralScene::GenerateTerrain(settings, m_SelectedEntity) != g_kINVALID_ENTITY)
                {
                    PushUndoSnapshot(before);
                    terrainEdit.SetSettings(settings);
                    terrainEdit.MarkApplied(ImGui::GetTime());
                    status = "地形を更新しました。Ctrl+Z で戻せます。";
                }
            }
            if (ImGui::Button("選択した地形の設定を取得"))
            {
                settings =
                    ComponentManager::GetComponentUnchecked<ProceduralTerrainComponent>(m_SelectedEntity).Settings;
                changed = true;
            }
            ImGui::EndDisabled();
            ImGui::Separator();
            ImGui::InputText("プリセットファイル", presetPath, sizeof(presetPath));
            if (ImGui::Button("設定を保存"))
            {
                status = "設定を保存できませんでした。保存先を確認してください。";
                if (ProceduralScene::SavePreset(presetPath, settings))
                {
                    status = "生成設定を保存しました。";
                }
            }
            ImGui::SameLine();
            if (ImGui::Button("設定を読み込む"))
            {
                status = "設定ファイルを読み込めませんでした。";
                if (ProceduralScene::LoadPreset(presetPath, settings))
                {
                    status = "生成設定を読み込みました。";
                    changed = true;
                }
            }
            terrainEdit.SetSettings(settings);
            if (liveUpdate && selectedTerrain && terrainEdit.ShouldApply(ImGui::GetTime(), ImGui::IsAnyItemActive()))
            {
                const auto before = CaptureEntity(m_SelectedEntity);
                if (ProceduralScene::GenerateTerrain(settings, m_SelectedEntity) != g_kINVALID_ENTITY)
                {
                    BeginUndoCapture(m_SelectedEntity, before);
                    terrainEdit.MarkApplied(ImGui::GetTime());
                    status = "選択した地形に反映しました。Ctrl+Z で戻せます。";
                }
                else
                {
                    status = "地形を更新できませんでした。";
                }
            }
            ImGui::EndChild();
            ImGui::SameLine();
            ImGui::BeginChild("TerrainPreview", ImVec2(previewWidth, contentSize.y), ImGuiChildFlags_None,
                              ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
            ImGui::SeparatorText("ノイズプレビュー");
            DrawNoisePreview(settings, changed);
            ImGui::EndChild();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Field Studio"))
        {
            using PreviewMode = ProceduralScene::PlanetPreviewMode;
            struct PreviewOption { PreviewMode mode; const char* label; };
            constexpr PreviewOption choices[]{{PreviewMode::Off, "停止"},
                                               {PreviewMode::TerrainCap, "惑星地形（同一 LOD）"},
                                               {PreviewMode::AdaptiveAsteroid, "小惑星（カメラ追従 LOD）"},
                                               {PreviewMode::PlanetSurfaceWindow, "惑星の直下地形（有限・同一 LOD）"},
                                               {PreviewMode::DynamicEarth, "地球全体（カメラ追従 LOD）"}};
            const auto previewMode = ProceduralScene::GetPlanetPreviewMode();
            const char* liveLabel = choices[0].label;
            for (const auto& option : choices)
                if (previewMode == option.mode)
                    liveLabel = option.label;
            ImGui::BeginDisabled(ProjectManager::IsPlaying());
            if (ImGui::BeginCombo("追従プレビュー（試験）", liveLabel))
            {
                for (const auto& option : choices)
                    if (ImGui::Selectable(option.label, previewMode == option.mode))
                        ProceduralScene::SetPlanetPreviewMode(option.mode);
                ImGui::EndCombo();
            }
            ImGui::EndDisabled();
            if (previewMode == PreviewMode::DynamicEarth)
            {
                ImGui::TextWrapped("ディファード描画で GPU が地球規模（半径 6,371 km）の地形を 22 段階に連続細分化し、"
                                   "山脈・崖・地層・川・海・自然な群生岩・樹木・物理大気を生成します。");
                DrawGlobeGroundView();
            }
            else if (previewMode == PreviewMode::PlanetSurfaceWindow)
                ImGui::TextWrapped("透視カメラの直下だけを生成します。惑星全体は描画しません。"
                                   "離れた地点の例: カメラ位置 (0, -1555.42, 1557)。");
            else
                ImGui::TextWrapped("地形は原点周辺を追従し、小惑星はカメラに近い側を細分化します。");
            ImGui::TextWrapped("プレビューは保存されず、Play や Undo/Redo で停止します。");
            ImGui::TextUnformatted(ProceduralScene::PlanetPreviewStatus());
            ImGui::Separator();
            namespace BakeModes = UnifiedField::FieldStudioBake;
            using PlanetBake = BakeModes::Planet;
            static FieldRecipes::Recipe recipe;
            static PlanetBake planetPatch = PlanetBake::Off;
            static UnifiedField::PlanetNestedEarth::Focus nestedFocus{}, bakedNestedFocus{};
            static BakeModes::GlobeFocus globeFocus{}, bakedGlobeFocus{};
            static float placement[3]{};
            static std::future<FieldBake> job;
            static FieldSurface::Mesh baked;
            namespace GpuBake = UnifiedField::FieldMeshEditorBake;
            static std::uint64_t gpuRevision = 0;
            if (gpuRevision)
            {
                if (ProjectManager::IsPlaying())
                {
                    GpuBake::Cancel(gpuRevision);
                    gpuRevision = 0;
                    status = "Playの開始により試験ベイクを停止しました。";
                }
                else
                {
                    switch (GpuBake::Read(gpuRevision, baked))
                    {
                    case GpuBake::Outcome::Pending: break;
                    case GpuBake::Outcome::GpuReady:
                        gpuRevision = 0;
                        status = "GPUで表面を生成しました。位置を指定して配置できます。";
                        break;
                    case GpuBake::Outcome::CpuReady:
                        gpuRevision = 0;
                        status = "GPUを利用できなかったため、CPUで表面を生成しました。";
                        break;
                    case GpuBake::Outcome::Empty:
                        gpuRevision = 0;
                        status = "表面がありません。前の生成結果は変更していません。";
                        break;
                    case GpuBake::Outcome::Failed:
                        gpuRevision = 0;
                        status = "表面を生成できませんでした。前の結果を保持します。";
                        break;
                    }
                }
            }
            if (job.valid() && job.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
            {
                try
                {
                    auto result = job.get();
                    if (result.Status == FieldSurface::Status::Ok && !result.Mesh.indices.empty())
                    {
                        baked = std::move(result.Mesh);
                        bakedNestedFocus = result.NestedFocus;
                        bakedGlobeFocus = result.GlobeFocus;
                        status = "表面を生成しました。位置を指定してシーンに追加できます。";
                    }
                    else
                        status = FieldBakeError(result.Status);
                }
                catch (const std::exception&)
                {
                        status = planetPatch != PlanetBake::Off ? "固定地形の生成に失敗しました。"
                                                            : "表面の生成に失敗しました。解像度を下げて再試行してください。";
                }
            }

            namespace PatchPreview = UnifiedField::PlanetPatchPreview;
            namespace AdaptiveDemo = UnifiedField::PlanetAdaptiveDemo;
            ImGui::TextWrapped("フィールドの表面をメッシュ化してシーンに配置します。"
                               "シーンには形状を保存し、SDFを作り直すための設定は別のレシピに保存できます。");
            ImGui::BeginDisabled(job.valid());
            const auto wasPlanetPatch = planetPatch;
            auto draft = recipe;
            const char* presetName = BakeModes::Label(planetPatch, draft.Shape);
            if (ImGui::BeginCombo("プリセット", presetName))
            {
                for (int i = 0; i < static_cast<int>(FieldPresets::Preset::Count); ++i)
                {
                    const auto entry = static_cast<FieldPresets::Preset>(i);
                    const bool selected = planetPatch == PlanetBake::Off && draft.Shape == entry;
                    if (ImGui::Selectable(FieldPresets::Name(entry), selected) && !selected)
                    {
                        draft.Shape = entry;
                        planetPatch = PlanetBake::Off;
                    }
                }
                if (ImGui::Selectable(PatchPreview::Name, planetPatch == PlanetBake::Baked))
                    planetPatch = PlanetBake::Baked;
                if (ImGui::Selectable(PatchPreview::ThermalName, planetPatch == PlanetBake::Thermal))
                    planetPatch = PlanetBake::Thermal;
                if (ImGui::Selectable(PatchPreview::HydraulicName, planetPatch == PlanetBake::Hydraulic))
                    planetPatch = PlanetBake::Hydraulic;
                if (ImGui::Selectable(AdaptiveDemo::Name, planetPatch == PlanetBake::AdaptiveAsteroid))
                    planetPatch = PlanetBake::AdaptiveAsteroid;
                constexpr auto earth = PlanetBake::AdaptiveEarthWindow;
                if (ImGui::Selectable(BakeModes::Label(earth, draft.Shape), planetPatch == earth))
                    planetPatch = earth;
                constexpr auto globe = PlanetBake::ClosedEarthGlobe;
                if (ImGui::Selectable(BakeModes::Label(globe, draft.Shape), planetPatch == globe))
                    planetPatch = globe;
                constexpr auto nestedGlobe = PlanetBake::NestedEarthGlobe;
                if (ImGui::Selectable(BakeModes::Label(nestedGlobe, draft.Shape), planetPatch == nestedGlobe))
                    planetPatch = nestedGlobe;
                constexpr auto crossFace = PlanetBake::CrossFaceEarthGlobe;
                if (ImGui::Selectable(BakeModes::Label(crossFace, draft.Shape), planetPatch == crossFace))
                    planetPatch = crossFace;
                ImGui::EndCombo();
            }
            if (planetPatch == PlanetBake::AdaptiveAsteroid)
                ImGui::TextWrapped("洞窟とクレーターの周辺を細分化した固定サンプルです。"
                                   "異なる LOD が混在する一枚のメッシュを生成します。カメラに追従する LOD ではありません。");
            else if (planetPatch == PlanetBake::AdaptiveEarthWindow)
                ImGui::TextWrapped("地球地形の約41×25 kmを切り出し、2種類の細かさを一枚につなぎます。"
                                   "外周は開放されています。カメラ追従や地球全体の生成は行いません。");
            else if (planetPatch == PlanetBake::ClosedEarthGlobe)
                ImGui::TextWrapped("全球の起伏を生成し、一面だけ細かくした閉じたメッシュを作ります。"
                                   "配置位置を中心とする半径4の縮尺模型です。動的LODや惑星大気は付きません。");
            else if (planetPatch == PlanetBake::NestedEarthGlobe)
            {
                ImGui::TextWrapped("−Z 面のどこを細かくするか選べます。右は −X、上は +Y です。"
                                   "半径4の縮尺模型で、カメラには追従しません。");
                ImGui::BeginDisabled(ProjectManager::IsPlaying());
                if (DrawNestedEarthFocus(nestedFocus))
                    status = "詳細位置を変更しました。CPUで生成して形状に反映できます。";
                ImGui::EndDisabled();
            }
            else if (planetPatch == PlanetBake::CrossFaceEarthGlobe)
            {
                ImGui::TextWrapped("全球から詳しく見たい地点を選びます。詳細地形は面の境界を越えてつながります。"
                                   "経度0°は−Z、東経90°は+X、北極は+Yです。半径4の固定模型でカメラには追従しません。");
                ImGui::BeginDisabled(ProjectManager::IsPlaying());
                if (DrawCrossFaceEarthFocus(globeFocus))
                    status = "詳細位置を変更しました。CPUで生成して形状に反映できます。";
                ImGui::EndDisabled();
            }
            else if (planetPatch != PlanetBake::Off)
            {
                ImGui::TextWrapped("同じ解像度の地形2チャンクを縮小して配置します。惑星全体やLODの切り替えは含みません。");
                if (planetPatch == PlanetBake::Thermal)
                    ImGui::TextWrapped("土砂が急な斜面から低い場所へ移動する熱侵食の効果を強めた見本です。水による侵食は含みません。");
                if (planetPatch == PlanetBake::Hydraulic)
                    ImGui::TextWrapped("水滴による侵食と堆積を、隣接する2チャンクで一度だけ計算します。全球の川や流域は含みません。");
            }
            else
                DrawRecipeParameters(draft);

            if (!FieldRecipes::Validate(draft))
            {
                status = "設定値が範囲外のため元の値を保持しました。";
                draft = recipe;
            }
            if (wasPlanetPatch != planetPatch || draft != recipe)
            {
                if (gpuRevision)
                {
                    GpuBake::Cancel(gpuRevision);
                    gpuRevision = 0;
                }
                recipe = draft;
                baked = {};
                status = "設定を変更しました。表面を生成すると配置できます。";
            }

            if (ImGui::Button("SDFレシピを開く...") && LoadFieldRecipe(recipe, status))
            {
                if (gpuRevision)
                {
                    GpuBake::Cancel(gpuRevision);
                    gpuRevision = 0;
                }
                baked = {};
                planetPatch = PlanetBake::Off;
            }
            ImGui::SameLine();
            ImGui::BeginDisabled(planetPatch != PlanetBake::Off);
            if (ImGui::Button("SDFレシピを新規保存..."))
                SaveFieldRecipe(recipe, status);
            ImGui::SetItemTooltip("倍率・回転・等値面と解像度を保存します。既存ファイルは上書きしません。");
            ImGui::EndDisabled();

            const bool fixedEarth = BakeModes::IsFixedEarth(planetPatch);
            const bool earthWhilePlaying = fixedEarth && ProjectManager::IsPlaying();
            ImGui::BeginDisabled(gpuRevision != 0 || earthWhilePlaying);
            if (ImGui::Button("表面を生成 (CPU)"))
            {
                if (!fixedEarth)
                    baked = {};
                try
                {
                    job = std::async(std::launch::async, [params = recipe, mode = planetPatch, focus = nestedFocus, direction = globeFocus] {
                        FieldBake result;
                        result.NestedFocus = focus;
                        result.GlobeFocus = direction;
                        result.Status = BakeModes::Build(mode, params, result.Mesh, focus, direction);
                        return result;
                    });
                    status = "表面を生成中です。";
                }
                catch (const std::exception&)
                {
                    status = "生成処理を開始できませんでした。";
                }
            }
            ImGui::EndDisabled(); // Waiting for the GPU request.
            if (GpuBake::Enabled())
            {
                ImGui::SameLine();
                ImGui::BeginDisabled(ProjectManager::IsPlaying() || planetPatch != PlanetBake::Off ||
                                     recipe.Resolution > 32 || gpuRevision != 0);
                if (ImGui::Button("表面を生成 (GPU試験)"))
                {
                    if (GpuBake::Queue(recipe, gpuRevision))
                        status = "GPU試験ベイクを予約しました。使えない場合はCPUで続けます。";
                    else
                        status = "GPU試験ベイクを予約できません。CPU生成を使えます。";
                }
                ImGui::SetItemTooltip("SDFレシピと一辺32セル以下に対応。GPUを使えない場合はCPUで続けます。");
                ImGui::EndDisabled();
            }
            ImGui::EndDisabled(); // Waiting for the CPU job.
            if (gpuRevision)
            {
                ImGui::SameLine();
                if (ImGui::SmallButton("表面の生成を中止"))
                {
                    GpuBake::Cancel(gpuRevision);
                    gpuRevision = 0;
                    status = "生成を中止しました。";
                }
            }
            if (job.valid())
            {
                ImGui::SameLine();
                ImGui::TextDisabled("計算中…");
            }

            if (!baked.indices.empty())
            {
                ImGui::Text("生成済み: %zu 頂点 / %zu 三角形", baked.vertices.size(), baked.indices.size() / 3);
                ImGui::DragFloat3("配置位置 (XYZ)", placement, 0.1f);
                ImGui::TextDisabled("追加時に描画用メッシュをメインスレッドで転送します。");
                const bool validPosition = std::isfinite(placement[0]) && std::isfinite(placement[1]) &&
                                           std::isfinite(placement[2]);
                const bool earthBusy = fixedEarth && job.valid();
                const bool staleFocus = (planetPatch == PlanetBake::NestedEarthGlobe &&
                                         (nestedFocus.u != bakedNestedFocus.u || nestedFocus.v != bakedNestedFocus.v)) ||
                                        (planetPatch == PlanetBake::CrossFaceEarthGlobe &&
                                         !BakeModes::SameFocus(globeFocus, bakedGlobeFocus));
                if (staleFocus)
                    ImGui::TextWrapped("手元にあるのは変更前の形状です。新しい位置で生成してから配置してください。");
                ImGui::BeginDisabled(!validPosition || earthWhilePlaying || earthBusy || staleFocus);
                if (ImGui::Button("シーンにメッシュを追加") && validPosition && !staleFocus && !earthBusy && !earthWhilePlaying)
                {
                    status = PlaceFieldMesh(baked, BakeModes::Label(planetPatch, recipe.Shape), placement)
                                 ? "メッシュを追加しました。Ctrl+Z で取り消せます。"
                                 : "メッシュを追加できませんでした。シーンは変更していません。";
                }
                ImGui::EndDisabled();
                if (!validPosition)
                    ImGui::TextDisabled("配置するには有限の位置を指定してください。");
                ImGui::SameLine();
                if (ImGui::Button("生成結果を破棄"))
                {
                    baked = {};
                    status = "生成結果を破棄しました。シーンに配置済みのメッシュは変わりません。";
                }
            }
            if (planetPatch == PlanetBake::Off)
                DrawFieldSlice(recipe);
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Field Studio: ノード"))
        {
            const FieldGraphWindow::Files files{
                [](std::filesystem::path& path) {
                    return ProceduralIO::OpenFileDialog(L"Field graph (*.fieldgraph)\0*.fieldgraph\0", path);
                },
                [](std::filesystem::path& path) {
                    return ProceduralIO::SaveFileDialog(L"Field graph (*.fieldgraph)\0*.fieldgraph\0", L"fieldgraph",
                                                        L"field.fieldgraph", path);
                },
                PublishFieldRecipe,
                [](std::filesystem::path& path) {
                    return ProceduralIO::SaveFileDialog(L"HLSL source (*.hlsl)\0*.hlsl\0", L"hlsl",
                                                        L"field.hlsl", path);
                }
            };
            FieldGraphWindow::Draw(PlaceFieldMesh, !ProjectManager::IsPlaying(), files);
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Field Studio: ボリューム"))
        {
            namespace GpuPreview = UnifiedField::FieldVolumeEditorPreview;
            FieldVolumePreviewWindow::Draw({SaveFieldVolume, LoadFieldVolume}, {GpuPreview::Queue, GpuPreview::Read});
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("動き"))
        {
            const bool selected = Registry::IsAlive(m_SelectedEntity) &&
                                  ComponentManager::HasComponent<TransformComponent>(m_SelectedEntity);
            if (!selected)
            {
                ImGui::TextWrapped("動かしたいオブジェクトをヒエラルキーで選択してください。");
            }
            else if (!ComponentManager::HasComponent<ProceduralMotionComponent>(m_SelectedEntity))
            {
                if (ImGui::Button("プロシージャルな動きを追加"))
                {
                    const auto before = CaptureEntity(m_SelectedEntity);
                    ComponentManager::AddComponent(m_SelectedEntity, ComponentType::PROCEDURAL_MOTION);
                    auto& motion = ComponentManager::GetComponentUnchecked<ProceduralMotionComponent>(m_SelectedEntity);
                    motion.Origin =
                        ComponentManager::GetComponentUnchecked<TransformComponent>(m_SelectedEntity).Position;
                    PushUndoSnapshot(before);
                }
            }
            else
            {
                ImGui::Text("対象: %s", GetEntityDisplayName(m_SelectedEntity));
                auto& motion = ComponentManager::GetComponentUnchecked<ProceduralMotionComponent>(m_SelectedEntity);
                const auto before = CaptureEntity(m_SelectedEntity);
                const bool vertexSupported =
                    !ComponentManager::HasComponent<AnimationModelComponent>(m_SelectedEntity) &&
                    (ComponentManager::HasComponent<MeshComponent>(m_SelectedEntity) ||
                     ComponentManager::HasComponent<StaticModelComponent>(m_SelectedEntity));
                int target = static_cast<int>(motion.Target);
                bool targetChanged = false;
                if (ImGui::BeginCombo("動かす対象", target == 0 ? "オブジェクト全体" : "メッシュの頂点"))
                {
                    if (ImGui::Selectable("オブジェクト全体", target == 0))
                    {
                        target = 0;
                        targetChanged = true;
                    }
                    ImGui::BeginDisabled(!vertexSupported);
                    if (ImGui::Selectable("メッシュの頂点", target == 1))
                    {
                        target = 1;
                        targetChanged = true;
                    }
                    ImGui::EndDisabled();
                    ImGui::EndCombo();
                }
                if (targetChanged)
                {
                    motion.Target = static_cast<Procedural::MotionTarget>(target);
                    ProceduralScene::ResetMotion(m_SelectedEntity);
                }
                if (motion.Target == Procedural::MotionTarget::MeshVertices && !vertexSupported)
                {
                    ImGui::TextWrapped(
                        "頂点モードは生成地形・プリミティブ・静的モデルに対応しています。この対象はオブジェクト全体のモードを使用してください。");
                }
                int method = static_cast<int>(motion.Method);
                bool changed =
                    ImGui::Combo("動きの手法", &method, kMotionNames, IM_ARRAYSIZE(kMotionNames)) || targetChanged;
                motion.Method = static_cast<Procedural::MotionMethod>(method);
                changed |= ImGui::Checkbox("有効", &motion.Enabled);
                changed |= ImGui::Checkbox("編集画面でプレビュー", &motion.PreviewInEditor);
                changed |= ImGui::DragFloat3("振幅 X / Y / Z", &motion.Amplitude.x, 0.05f, -100.0f, 100.0f);
                changed |= ImGui::SliderFloat("速度 (周期/秒)", &motion.Speed, -2.0f, 2.0f);
                if (motion.Target == Procedural::MotionTarget::MeshVertices)
                {
                    changed |= ImGui::SliderFloat("頂点の空間周波数", &motion.SpatialFrequency, 0.001f, 4.0f, "%.3f");
                }
                changed |= ImGui::InputScalar("動きの Seed", ImGuiDataType_U32, &motion.Seed);
                changed |= ImGui::DragFloat3("原点", &motion.Origin.x, 0.1f);
                if (changed)
                {
                    BeginUndoCapture(m_SelectedEntity, before);
                }
                ImGui::Text("再生時間: %.2f 秒", motion.Time);
                if (ImGui::Button("停止して原点へ戻す"))
                {
                    PushUndoSnapshot(before);
                    motion.Enabled = false;
                    ProceduralScene::ResetMotion(m_SelectedEntity);
                }
                ImGui::SameLine();
                if (ImGui::Button("最初から再生"))
                {
                    PushUndoSnapshot(before);
                    ProceduralScene::ResetMotion(m_SelectedEntity);
                    motion.Enabled = true;
                    motion.PreviewInEditor = true;
                }
                ImGui::TextWrapped("Play で再生、Pause で一時停止、Stop で Play 前の状態へ戻ります。");
                ImGui::TextWrapped(
                    "物理を使う対象は Kinematic にしてください。Static / Dynamic は物理の位置を優先して動きを停止します。");
            }
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
    ImGui::BeginChild("ProceduralStatus", ImVec2(0.0f, statusHeight), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::TextWrapped("%s", status.c_str());
    ImGui::EndChild();
    ImGui::End();
}

void ImGuiManager::DrawRaytracingWindow()
{
    ImGui::SetNextWindowSize(ImVec2(440.0f, 370.0f), ImGuiCond_FirstUseEver);
    if (!EditorWindowRegistry::BeginEditorWindow("レイトレーシング", &m_ShowRaytracingWindow))
    {
        ImGui::End();
        return;
    }
    ImGui::TextWrapped("%s", Raytracing::GetStatus());
    ImGui::Text("加速構造のインスタンス: %u", Raytracing::GetInstanceCount());
    ImGui::BeginDisabled(!Raytracing::IsAvailable());
    auto& settings = Raytracing::GetSettings();
    ImGui::Checkbox("レイトレーシングを有効にする", &settings.Enabled);
    int mode = static_cast<int>(settings.RenderMode);
    const char* modes[] = {"反射のみ", "フルレイトレーシング"};
    if (ImGui::Combo("描画モード", &mode, modes, IM_ARRAYSIZE(modes)))
    {
        settings.RenderMode = static_cast<Raytracing::Mode>(mode);
    }
    ImGui::BeginDisabled(settings.RenderMode == Raytracing::Mode::ReflectionsOnly);
    ImGui::Checkbox("全ライトの影", &settings.Shadows);
    ImGui::Checkbox("環境遮蔽 (AO)", &settings.AmbientOcclusion);
    ImGui::EndDisabled();
    ImGui::Checkbox("シーンのレイトレーシング反射", &settings.Reflections);
    ImGui::BeginDisabled(!NrdDenoiser::IsCompiled());
    ImGui::Checkbox("NVIDIA NRD でノイズを除去", &settings.Denoise);
    ImGui::EndDisabled();
    ImGui::Text("NRD: %s / GPU パス: %u", NrdDenoiser::GetVersion(), Raytracing::GetDenoiserDispatchCount());
    ImGui::SliderInt("サンプル数", &settings.Samples, 1, 8);
    ImGui::SliderFloat("影の最大距離", &settings.ShadowDistance, 10.0f, 50000.0f, "%.0f m",
                       ImGuiSliderFlags_Logarithmic);
    ImGui::SliderFloat("AO の半径", &settings.AmbientRadius, 0.05f, 10.0f, "%.2f m");
    ImGui::SliderFloat("表面からのオフセット", &settings.NormalBias, 0.001f, 0.1f, "%.3f m");
    ImGui::SliderFloat("太陽の角半径", &settings.SunAngularRadius, 0.0f, 0.05f, "%.4f rad");
    ImGui::EndDisabled();
    ImGui::TextWrapped(
        "反射のみ: 影は環境設定の ShadowMap / Virtual ShadowMap を使用。フル: 反射・影・AO をレイトレーシングで描画します。透明面は対象外です。");
    ImGui::Separator();
    ImGui::TextWrapped("DLSS: %s", DlssUpscaler::GetStatus());
    ImGui::TextWrapped("アップスケーラーは環境設定から選択できます。");
    ImGui::End();
}
