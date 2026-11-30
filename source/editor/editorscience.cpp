#include "pch.h"
#include "cloud/cloudrenderer.h"
#include "editorworkspace.h"
#include "imguimanager.h"
#include "renderprofiler.h"
#include "science/core/scienceengine.h"
#include "science/meteorology/cloudprofiles.h"
#include "science/core/unitsystem.h"
#include "science/matter/substancedatabase.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace
{
    using namespace Science;

    constexpr ImGuiSliderFlags Clamp = ImGuiSliderFlags_AlwaysClamp;

    void DrawTimeSection()
    {
        auto& time = ScienceEngine::Time();
        if (ImGui::Button(time.Paused ? "再生###science_play" : "一時停止###science_play"))
        {
            time.Paused = !time.Paused;
        }
        ImGui::SameLine();
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12.0f);
        ImGui::SliderFloat("時間倍率", &time.TimeScale, 0.0f, 600.0f, "%.0f 倍", Clamp | ImGuiSliderFlags_Logarithmic);
        ImGui::SetItemTooltip("実時間 1 秒で進める物理時間。雲の発達は数十分かかるため、既定は 30 倍です。");

        const auto& scheduler = ScienceEngine::Scheduler();
        if (!scheduler.GraphError().empty())
        {
            ImGui::TextColored(ImVec4(1.0f, 0.5f, 0.4f, 1.0f), "%s", scheduler.GraphError().c_str());
        }
        if (ImGui::BeginTable("science_systems", 5, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_RowBg))
        {
            ImGui::TableSetupColumn("ソルバー");
            ImGui::TableSetupColumn("目標");
            ImGui::TableSetupColumn("実測");
            ImGui::TableSetupColumn("主スレッド");
            ImGui::TableSetupColumn("ワーカー");
            ImGui::TableHeadersRow();
            for (const auto& system : scheduler.Status())
            {
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(system.Name.c_str());
                ImGui::TableNextColumn();
                ImGui::Text("%.0f Hz", system.TargetRateHz);
                ImGui::TableNextColumn();
                ImGui::Text("%.1f Hz", system.MeasuredRateHz);
                ImGui::TableNextColumn();
                ImGui::Text("%.2f ms", system.LastCostMilliseconds);
                ImGui::TableNextColumn();
                ImGui::Text("%.2f ms", system.WorkerMilliseconds);
            }
            ImGui::EndTable();
        }
    }

    void RestartRenderedClouds(const AtmosphereSettings& atmosphere, CloudModelSettings& model)
    {
        model.Enabled = true;
        auto& cloud = CloudRenderer::GetSettings();
        cloud.Enabled = true;
        cloud.ShapeSource = CloudShapeSource::Simulation;
        const float domainWorldWidth = model.DomainWidthMeters / atmosphere.MetersPerWorldUnit;
        cloud.MaxTraceDistance = std::max(cloud.MaxTraceDistance, 2.0f * domainWorldWidth);
        cloud.Validate();
        ScienceEngine::Clouds().RequestReset();
    }

    void DrawCloudProfileSection(AtmosphereSettings& atmosphere)
    {
        auto& model = ScienceEngine::CloudModel();
        const std::vector<CloudProfile>& profiles = CloudProfiles();
        const int current = MatchingCloudProfile(atmosphere, model);
        static int selected = 0;
        selected = std::clamp(selected, 0, static_cast<int>(profiles.size()) - 1);

        ImGui::TextWrapped("雲の種類ごとの大気条件と計算領域のひな形です。適用すると、大気・風・地表・雲粒と"
                           "雲解像モデルの設定を置き換え、モデルを最初からやり直します。");
        ImGui::Text("現在の設定：%s", current >= 0 ? profiles[current].Name.c_str() : "カスタム（手動で調整）");
        // 見出し（CollapsingHeader「雲プロファイル」）と同じラベルにすると ID が衝突するので、別の名前にする。
        if (ImGui::BeginCombo("雲の種類", profiles[selected].Name.c_str()))
        {
            for (int index = 0; index < static_cast<int>(profiles.size()); ++index)
            {
                if (ImGui::Selectable(profiles[index].Name.c_str(), index == selected))
                {
                    selected = index;
                }
                if (ImGui::IsItemHovered())
                {
                    ImGui::SetTooltip("%s", profiles[index].Description.c_str());
                }
            }
            ImGui::EndCombo();
        }
        ImGui::TextDisabled("%s", profiles[selected].Description.c_str());
        ImGui::BeginDisabled(selected == current);
        if (ImGui::Button("このプロファイルを適用"))
        {
            ApplyCloudProfile(profiles[selected], atmosphere, model);
            RestartRenderedClouds(atmosphere, model);
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::TextDisabled("ワールドの尺度・風向き・シードはそのまま");
    }

    void DrawTokyoObservations(AtmosphereSettings& atmosphere)
    {
        static bool climatology = true;
        static int year = JmaTokyoLastYear;
        static int month = 7;
        ImGui::TextUnformatted("気象庁 東京（1926〜2025年）");
        ImGui::Checkbox("100年間の同月平均", &climatology);
        if (!climatology)
        {
            ImGui::SliderInt("観測年", &year, JmaTokyoFirstYear, JmaTokyoLastYear, "%d 年", Clamp);
        }
        ImGui::SliderInt("観測月", &month, 1, 12, "%d 月", Clamp);
        const JmaTokyoMonth observation = TokyoMonthlyObservation(month, climatology ? std::nullopt : std::optional{year});
        const auto drawValue = [](const char* label, std::optional<float> value, const char* unit) {
            if (value)
            {
                ImGui::Text("%s %.1f %s", label, *value, unit);
            }
            else
            {
                ImGui::TextDisabled("%s 有効値なし", label);
            }
        };
        drawValue("気温", observation.TemperatureCelsius, "°C");
        drawValue("現地気圧", observation.StationPressureHectopascals, "hPa");
        drawValue("相対湿度", observation.RelativeHumidityPercent, "%");
        drawValue("平均風速", observation.WindSpeedMetersPerSecond, "m/s");
        drawValue("観測雲量（参考）", observation.CloudCoverPercent, "%");
        ImGui::TextWrapped("利用できる地上4項目を適用して雲を再計算します。有効値がない項目には現在の設定を使います。");
        if (ImGui::Button("観測条件を適用"))
        {
            ApplyTokyoMonthlyObservation(observation, atmosphere);
            RestartRenderedClouds(atmosphere, ScienceEngine::CloudModel());
        }
    }

    void DrawWorldSection(AtmosphereSettings& atmosphere)
    {
        ImGui::DragFloat("1 ワールド単位の長さ", &atmosphere.MetersPerWorldUnit, 0.05f, 0.01f, 1000.0f, "%.2f m", Clamp);
        ImGui::DragFloat("地表のワールド高さ", &atmosphere.GroundWorldHeight, 0.5f, -100000.0f, 100000.0f, "Y = %.1f",
                         Clamp);
        ImGui::SetItemTooltip("高度 0 m（地表）に対応するワールドの Y 座標。");
    }

    void DrawAtmosphereSection(AtmosphereSettings& atmosphere)
    {
        ImGui::SeparatorText("地表付近の空気");
        ImGui::SliderFloat("気温", &atmosphere.SurfaceTemperatureCelsius, -30.0f, 45.0f, "%.1f °C", Clamp);
        ImGui::DragFloat("気圧", &atmosphere.SurfacePressureHectopascals, 0.5f, 500.0f, 1100.0f, "%.1f hPa", Clamp);
        ImGui::SliderFloat("相対湿度", &atmosphere.SurfaceRelativeHumidityPercent, 1.0f, 100.0f, "%.0f %%", Clamp);
        ImGui::SetItemTooltip("液体の水に対する相対湿度。");

        ImGui::SeparatorText("鉛直構造");
        ImGui::DragFloat("混合層の厚さ", &atmosphere.BoundaryLayerDepthMeters, 10.0f, 0.0f, 4000.0f, "%.0f m", Clamp);
        ImGui::SetItemTooltip("温位と比湿が高さによらず一定の層（日中の対流で混ざった層）。");
        ImGui::SliderFloat("自由大気の気温減率", &atmosphere.FreeLapseRateKelvinPerKilometer, 0.0f, 9.8f, "%.1f K/km",
                           Clamp);
        ImGui::SliderFloat("自由大気の相対湿度", &atmosphere.FreeRelativeHumidityPercent, 1.0f, 100.0f, "%.0f %%", Clamp);
        ImGui::DragFloat("逆転層の高さ", &atmosphere.InversionHeightMeters, 10.0f, 0.0f, 15000.0f, "%.0f m", Clamp);
        ImGui::SliderFloat("逆転層の強さ", &atmosphere.InversionStrengthKelvin, 0.0f, 20.0f, "%.1f K", Clamp);
        ImGui::SetItemTooltip("逆転層で気温が上がる量。積雲の雲頂を抑えます。0 で逆転層なし。");
        ImGui::BeginDisabled(atmosphere.InversionStrengthKelvin <= 0.0f);
        ImGui::SliderFloat("逆転層より上の気温減率", &atmosphere.AboveInversionLapseRateKelvinPerKilometer, 0.0f, 9.8f,
                           "%.1f K/km", Clamp);
        ImGui::SliderFloat("逆転層より上の相対湿度", &atmosphere.AboveInversionRelativeHumidityPercent, 1.0f, 100.0f,
                           "%.0f %%", Clamp);
        ImGui::EndDisabled();
        ImGui::DragFloat("対流圏界面の高さ", &atmosphere.TropopauseHeightMeters, 50.0f, 2000.0f, 18000.0f, "%.0f m",
                         Clamp);
    }

    void DrawParcelDiagnostics()
    {
        const ParcelAnalysis& parcel = ScienceEngine::SurfaceParcel();
        ImGui::SeparatorText("地表の空気塊を持ち上げたとき");
        if (!parcel.LiftingCondensationLevel)
        {
            ImGui::TextWrapped("液滴モデルの温度範囲内で飽和に達しません。");
            return;
        }
        ImGui::Text("持ち上げ凝結高度（雲底）  %.0f m", *parcel.LiftingCondensationLevel);
        if (parcel.LevelOfFreeConvection && parcel.EquilibriumLevel)
        {
            ImGui::Text("自由対流高度  %.0f m", *parcel.LevelOfFreeConvection);
            ImGui::Text("平衡高度（対流雲の雲頂）  %.0f m", *parcel.EquilibriumLevel);
            ImGui::Text("CAPE %.0f J/kg | CIN %.0f J/kg", parcel.ConvectiveAvailablePotentialEnergy,
                        parcel.ConvectiveInhibition);
        }
        else
        {
            ImGui::TextWrapped("自由対流に達しません（安定成層）。強制上昇がなければ対流雲はできません。");
        }

        if (ImGui::TreeNode("鉛直プロファイル"))
        {
            const AtmosphereProfile& profile = ScienceEngine::Profile();
            if (ImGui::BeginTable("science_profile", 4, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_RowBg))
            {
                ImGui::TableSetupColumn("高さ");
                ImGui::TableSetupColumn("気温");
                ImGui::TableSetupColumn("気圧");
                ImGui::TableSetupColumn("相対湿度");
                ImGui::TableHeadersRow();
                for (double height = 6000.0; height >= 0.0; height -= 500.0)
                {
                    const AtmosphereSample sample = profile.At(height);
                    const double saturation =
                        SubstanceDatabase::SaturationSpecificHumidity(sample.TemperatureKelvin, sample.PressurePascals);
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    ImGui::Text("%.0f m", height);
                    ImGui::TableNextColumn();
                    ImGui::Text("%.1f °C", Units::KelvinToCelsius(sample.TemperatureKelvin));
                    ImGui::TableNextColumn();
                    ImGui::Text("%.0f hPa", Units::PascalsToHectopascals(sample.PressurePascals));
                    ImGui::TableNextColumn();
                    ImGui::Text("%.0f %%", 100.0 * sample.SpecificHumidity / saturation);
                }
                ImGui::EndTable();
            }
            ImGui::TreePop();
        }
    }

    void DrawSurfaceSection(AtmosphereSettings& atmosphere)
    {
        ImGui::SliderFloat("風速", &atmosphere.WindSpeedMetersPerSecond, 0.0f, 60.0f, "%.1f m/s", Clamp);
        ImGui::SliderFloat("風が吹いていく向き", &atmosphere.WindDirectionDegrees, -180.0f, 180.0f, "%.0f°", Clamp);
        ImGui::SetItemTooltip("+X を 0°、+Z を 90° とする向き。");
        ImGui::SliderFloat("風の鉛直シア", &atmosphere.WindShearMetersPerSecond, 0.0f, 40.0f, "+%.1f m/s", Clamp);
        ImGui::SetItemTooltip("上空ほど風下へ向かう風が強まる分（地表との風速差）。\n"
                              "積乱雲の雲頂が風下へ流れてかなとこ雲になり、塔も風下へ傾きます。");
        ImGui::BeginDisabled(atmosphere.WindShearMetersPerSecond <= 0.0f);
        ImGui::DragFloat("シア層の上端", &atmosphere.ShearLayerTopMeters, 50.0f, 500.0f, 18000.0f, "%.0f m", Clamp);
        ImGui::SetItemTooltip("地表からこの高さまで風速差が直線的に増え、その上は一定です。");
        ImGui::EndDisabled();
        ImGui::SeparatorText("地表のエネルギー収支");
        ImGui::DragFloat("顕熱フラックス", &atmosphere.SensibleHeatFluxWattsPerSquareMeter, 1.0f, -100.0f, 800.0f,
                         "%.0f W/m²", Clamp);
        ImGui::DragFloat("潜熱フラックス（蒸発）", &atmosphere.LatentHeatFluxWattsPerSquareMeter, 1.0f, -100.0f, 1000.0f,
                         "%.0f W/m²", Clamp);
        ImGui::SliderFloat("放射冷却", &atmosphere.RadiativeCoolingKelvinPerDay, 0.0f, 20.0f, "%.1f K/日", Clamp);
        ImGui::SeparatorText("雲の微物理");
        ImGui::DragFloat("雲粒の数濃度", &atmosphere.CloudDropletNumberPerCubicCentimeter, 1.0f, 10.0f, 3000.0f,
                         "%.0f 個/cm³", Clamp | ImGuiSliderFlags_Logarithmic);
        ImGui::SetItemTooltip("同じ雲水量でも、粒が多い（大陸性）ほど小さく明るい雲、少ない（海洋性）ほど暗い雲になります。");
        if (ImGui::SmallButton("海洋性 100"))
        {
            atmosphere.CloudDropletNumberPerCubicCentimeter = 100.0f;
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("大陸性 500"))
        {
            atmosphere.CloudDropletNumberPerCubicCentimeter = 500.0f;
        }
    }

    void DrawCloudModelSection()
    {
        auto& model = ScienceEngine::CloudModel();
        ImGui::Checkbox("雲解像モデルを動かす", &model.Enabled);
        ImGui::SameLine();
        if (ImGui::Button("リセット"))
        {
            ScienceEngine::Clouds().RequestReset();
        }
        ImGui::DragFloat("計算領域の幅", &model.DomainWidthMeters, 10.0f, 640.0f, 25600.0f, "%.0f m", Clamp);
        // 選んだ瞬間にだけ作り直すよう、スライダーではなく候補から選ぶ。
        constexpr int CellChoices[] = {32, 48, 64, 96, 128};
        char preview[16];
        std::snprintf(preview, sizeof(preview), "%d", model.HorizontalCells);
        if (ImGui::BeginCombo("水平セル数", preview))
        {
            for (int cells : CellChoices)
            {
                char label[16];
                std::snprintf(label, sizeof(label), "%d", cells);
                if (ImGui::Selectable(label, cells == model.HorizontalCells))
                {
                    model.HorizontalCells = cells;
                }
            }
            ImGui::EndCombo();
        }
        ImGui::SetItemTooltip("格子を細かくすると雲の輪郭が滑らかになり、小さな積雲も解像できます。\n"
                              "計算量はセル数のおおむね 3 乗に比例します（64 を基準に 96 で約 3.5 倍、128 で約 8 倍）。\n"
                              "時間倍率 30 で計算が追いつくのは 64 セルまでが目安です。");
        ImGui::TextDisabled("%d × %d × %d セル | 格子 %.0f m | 高さ %.0f m", model.HorizontalCells,
                            model.VerticalCells(), model.HorizontalCells, model.CellMeters(),
                            model.DomainHeightMeters());
        ImGui::SliderFloat("地表の不均一さ", &model.SurfaceHeterogeneity, 0.0f, 1.0f, "%.2f", Clamp);
        ImGui::SetItemTooltip("地表フラックスの空間変動。大きいほど熱気泡の出る場所が偏ります（平均は変えません）。");
        ImGui::SliderFloat("スピンアップ", &model.SpinUpMinutes, 0.0f, 120.0f, "%.0f 分", Clamp);
        ImGui::InputScalar("シード", ImGuiDataType_U32, &model.Seed);
        ImGui::Checkbox("閉じた水循環（土壌の水と積雪）", &model.ClosedWaterCycle);
        ImGui::SetItemTooltip("オン：降水は地表のバケツ（Manabe 1969）と積雪に貯まり、蒸発はその水から出ます。\n"
                              "容量を超えた分は流出します。オフ：地表は無限の水源で、降水は領域の外へ出ます。");
        ImGui::BeginDisabled(!model.ClosedWaterCycle);
        ImGui::SliderFloat("初期の土壌水分", &model.InitialSoilWaterMillimeters, 0.0f, model.FieldCapacityMillimeters, "%.0f mm", Clamp);
        ImGui::SliderFloat("圃場容水量", &model.FieldCapacityMillimeters, 10.0f, 500.0f, "%.0f mm", Clamp);
        ImGui::EndDisabled();
        ImGui::TextDisabled("大気の鉛直構造・領域・セル数・シードを変えると、モデルを初期状態からやり直します。");

        const CloudDiagnostics diagnostics = ScienceEngine::Clouds().Diagnostics();
        ImGui::SeparatorText("診断");
        const int minutes = static_cast<int>(diagnostics.SimulatedSeconds / 60.0);
        ImGui::Text("物理時間 %d:%02d | 刻み %.1f s | 1 ステップ %.0f ms", minutes / 60, minutes % 60,
                    diagnostics.TimeStepSeconds, diagnostics.StepMilliseconds);
        if (diagnostics.PendingSeconds > 1.0)
        {
            ImGui::Text("未処理 %.0f s%s", diagnostics.PendingSeconds, diagnostics.SpinningUp ? "（スピンアップ中）" : "");
        }
        if (diagnostics.DroppedSeconds > 0.0)
        {
            ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f), "計算が追いつかず %.0f s を省略しました。時間倍率を下げてください。",
                               diagnostics.DroppedSeconds);
        }
        ImGui::Text("最大上昇流 %.1f m/s", diagnostics.MaxUpdraftMetersPerSecond);
        ImGui::Text("最大雲水量 %.2f g/kg | 最大雨水量 %.2f g/kg", diagnostics.MaxCloudWaterGramsPerKilogram,
                    diagnostics.MaxRainWaterGramsPerKilogram);
        ImGui::Text("雲量 %.0f %% | 雲水量の鉛直積分 %.1f g/m²", diagnostics.CloudCoverFraction * 100.0,
                    diagnostics.LiquidWaterPathGramsPerSquareMeter);
        ImGui::Text("最大雲氷量 %.2f g/kg | 雲氷量の鉛直積分 %.1f g/m²", diagnostics.MaxCloudIceGramsPerKilogram,
                    diagnostics.IceWaterPathGramsPerSquareMeter);
        if (diagnostics.CloudTopMeters > diagnostics.CloudBottomMeters)
        {
            ImGui::Text("雲底 %.0f m | 雲頂 %.0f m | 雲粒の有効直径 %.1f µm", diagnostics.CloudBottomMeters,
                        diagnostics.CloudTopMeters, diagnostics.EffectiveDiameterMicrometers);
        }
        ImGui::Text("積算降水量 %.3f mm（うち雪 %.3f mm） | 最大雪量 %.2f g/kg", diagnostics.AccumulatedPrecipitationMillimeters,
                    diagnostics.AccumulatedSnowfallMillimeters, diagnostics.MaxSnowGramsPerKilogram);
        if (std::isfinite(diagnostics.SurfaceVisibilityMeters))
        {
            ImGui::Text("地表の最小視程 %.0f m | 霧（視程 1 km 未満）の割合 %.0f %%", diagnostics.SurfaceVisibilityMeters,
                        diagnostics.FogFraction * 100.0);
        }
        else
        {
            ImGui::TextUnformatted("地表の最小視程 ∞（雲粒なし）");
        }
        if (model.ClosedWaterCycle)
        {
            ImGui::Text("土壌の水 %.1f mm | 積雪 %.2f mm（水換算）", diagnostics.SoilWaterMillimeters, diagnostics.SnowpackMillimeters);
        }

        ImGui::SeparatorText("保存則の検証");
        const auto& water = diagnostics.Water;
        ImGui::Text("全水量 %.4e kg（初期 %.4e）", water.Current(), water.Initial());
        ImGui::Text("蒸発で流入 %.3e kg | 降水で流出 %.3e kg", water.Inflow(), water.Outflow());
        ImGui::Text("収支のずれ %+.2e %%", water.RelativeResidual() * 100.0);
        ImGui::SetItemTooltip("初期量 + 流入 − 流出 と現在量の差。数値スキームの誤差を表します。");
        ImGui::Text("密度で重み付けした発散の残差 %.2e 1/s", diagnostics.DivergenceResidualPerSecond);
    }
}

void ImGuiManager::DrawScienceSettingsWindow()
{
    RenderProfiler::ScopedEvent profile("Science Settings UI", nullptr);
    ImGui::SetNextWindowSize(ImVec2(440.0f, 640.0f), ImGuiCond_FirstUseEver);
    if (!EditorWindowRegistry::BeginEditorWindow("科学設定", &m_ShowScienceSettingsWindow))
    {
        ImGui::End();
        return;
    }
    auto& atmosphere = ScienceEngine::Atmosphere();
    const bool sceneControlled = ScienceEngine::HasSceneSettings();
    if (sceneControlled)
    {
        ImGui::TextDisabled("このシーンの設定は NaturalScience の Inspector で変更できます。");
    }
    ImGui::BeginDisabled(sceneControlled);
    ImGui::TextWrapped("ワールド全体で共有する物理条件です。雲・霧などの現象はここの値を参照します。");
    if (ImGui::CollapsingHeader("時間とソルバー", ImGuiTreeNodeFlags_DefaultOpen))
    {
        DrawTimeSection();
    }
    if (ImGui::CollapsingHeader("雲プロファイル", ImGuiTreeNodeFlags_DefaultOpen))
    {
        DrawCloudProfileSection(atmosphere);
    }
    if (ImGui::CollapsingHeader("気象庁の月別観測"))
    {
        DrawTokyoObservations(atmosphere);
    }
    if (ImGui::CollapsingHeader("ワールドの尺度"))
    {
        DrawWorldSection(atmosphere);
    }
    if (ImGui::CollapsingHeader("大気", ImGuiTreeNodeFlags_DefaultOpen))
    {
        DrawAtmosphereSection(atmosphere);
        DrawParcelDiagnostics();
    }
    if (ImGui::CollapsingHeader("風・地表・雲粒"))
    {
        DrawSurfaceSection(atmosphere);
    }
    if (ImGui::CollapsingHeader("雲解像モデル", ImGuiTreeNodeFlags_DefaultOpen))
    {
        DrawCloudModelSection();
    }
    atmosphere.Validate();
    ImGui::EndDisabled();
    ImGui::End();
}
