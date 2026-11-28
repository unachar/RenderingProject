#include "pch.h"
#include "editorworkspace.h"
#include "imguimanager.h"
#include "renderprofiler.h"
#include "science/chemistry/corrosion.h"
#include "science/core/scienceengine.h"
#include "science/gpu/computesolver.h"
#include "science/gpu/simulationlod.h"
#include "science/gpu/transportreference.h"
#include "science/learning/autodiff.h"
#include "science/matter/scientificmaterial.h"
#include "science/optics/geometricoptics.h"
#include "science/optics/spectral.h"
#include "science/core/unitsystem.h"

#include <algorithm>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <future>
#include <optional>
#include <string>
#include <vector>

// ScienceStudio：Phase 1–6 の科学計算をまとめて操作・可視化・検証するウィンドウ。
//  - 場の可視化（FieldVisualizer）：FieldSlice を色で描く
//  - SimulationProfiler：スケジューラーの更新頻度・負荷・LOD の倍率、GPU 輸送ソルバーの比較
//  - 物質データベース（SubstanceEditor）：物性値と出典の一覧
//  - 検証：解析解・保存則・文献値との比較を一括で実行する
namespace
{
    using namespace Science;

    constexpr ImGuiSliderFlags Clamp = ImGuiSliderFlags_AlwaysClamp;
    const ImVec4 WarningColor(1.0f, 0.75f, 0.3f, 1.0f);
    const ImVec4 FailColor(1.0f, 0.45f, 0.4f, 1.0f);
    const ImVec4 PassColor(0.45f, 0.85f, 0.5f, 1.0f);

    // ---- 場の可視化 ----------------------------------------------------------------------

    // 値を 0..1 にしたものから色を作る。正負の量は青–白–赤、それ以外は暗い青 → 黄（viridis に似た単調な明るさ）。
    ImU32 ColorMap(float t, bool isSigned)
    {
        t = std::clamp(t, 0.0f, 1.0f);
        if (isSigned)
        {
            const float s = 2.0f * t - 1.0f;
            const float r = s > 0.0f ? 1.0f : 1.0f + s;
            const float b = s < 0.0f ? 1.0f : 1.0f - s;
            const float g = 1.0f - std::fabs(s);
            return ImGui::ColorConvertFloat4ToU32(ImVec4(r, g, b, 1.0f));
        }
        const float r = std::clamp(-0.1f + 1.4f * t * t, 0.0f, 1.0f);
        const float g = std::clamp(0.05f + 0.85f * t, 0.0f, 1.0f);
        const float b = std::clamp(0.35f + 0.5f * std::sin(3.14159f * t) - 0.3f * t, 0.0f, 1.0f);
        return ImGui::ColorConvertFloat4ToU32(ImVec4(r, g, b, 1.0f));
    }

    // FieldSlice を正方形の領域に描く。大きな格子は 96 × 96 の区画に間引く（各区画の平均）。
    void DrawFieldSlice(const char* id, const FieldSlice& slice, float size)
    {
        if (slice.Width <= 0 || slice.Height <= 0 || slice.Values.empty())
        {
            ImGui::TextDisabled("（まだ計算していません）");
            return;
        }
        const float aspect = static_cast<float>(slice.Height) / slice.Width;
        const ImVec2 extent(size, size * aspect);
        if (!ImGui::IsRectVisible(extent))
        {
            ImGui::Dummy(extent);
            ImGui::TextDisabled("%s", slice.Name.c_str());
            return;
        }
        float minimum = 0.0f, maximum = 0.0f;
        slice.Range(minimum, maximum);
        if (slice.Signed)
        {
            const float extent = std::max(std::fabs(minimum), std::fabs(maximum));
            minimum = -extent;
            maximum = extent;
        }
        const float span = maximum > minimum ? maximum - minimum : 1.0f;
        const int columns = std::min(slice.Width, 96);
        const int rows = std::min(slice.Height, 96);
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        ImDrawList* drawList = ImGui::GetWindowDrawList();
        for (int row = 0; row < rows; ++row)
        {
            const int y0 = row * slice.Height / rows;
            const int y1 = std::max(y0 + 1, (row + 1) * slice.Height / rows);
            for (int column = 0; column < columns; ++column)
            {
                const int x0 = column * slice.Width / columns;
                const int x1 = std::max(x0 + 1, (column + 1) * slice.Width / columns);
                double sum = 0.0;
                for (int y = y0; y < y1; ++y)
                {
                    for (int x = x0; x < x1; ++x)
                    {
                        sum += slice.At(x, y);
                    }
                }
                const float value = static_cast<float>(sum / ((y1 - y0) * (x1 - x0)));
                // 行 0 を下に描く（高さ方向が上向きの断面に合わせる）
                const ImVec2 a(origin.x + extent.x * column / columns, origin.y + extent.y * (rows - row - 1) / rows);
                const ImVec2 b(origin.x + extent.x * (column + 1) / columns, origin.y + extent.y * (rows - row) / rows);
                drawList->AddRectFilled(a, b, ColorMap((value - minimum) / span, slice.Signed));
            }
        }
        ImGui::InvisibleButton(id, extent);
        if (ImGui::IsItemHovered())
        {
            const ImVec2 mouse = ImGui::GetIO().MousePos;
            const int x = std::clamp(static_cast<int>((mouse.x - origin.x) / extent.x * slice.Width), 0, slice.Width - 1);
            const int y = std::clamp(static_cast<int>((1.0f - (mouse.y - origin.y) / extent.y) * slice.Height), 0, slice.Height - 1);
            ImGui::SetTooltip("(%d, %d) %.4g %s", x, y, slice.At(x, y), slice.Unit.c_str());
        }
        ImGui::TextDisabled("%s：%.4g – %.4g %s", slice.Name.c_str(), minimum, maximum, slice.Unit.c_str());
    }

    // 線形 sRGB の色見本（表示は sRGB の伝達関数をかけた値）
    void ColorSwatch(const char* label, const Rgb& linear)
    {
        const auto encode = [](double value) {
            value = std::clamp(value, 0.0, 1.0);
            return static_cast<float>(value <= 0.0031308 ? 12.92 * value : 1.055 * std::pow(value, 1.0 / 2.4) - 0.055);
        };
        const ImVec4 color(encode(linear[0]), encode(linear[1]), encode(linear[2]), 1.0f);
        ImGui::ColorButton(label, color, ImGuiColorEditFlags_NoTooltip, ImVec2(ImGui::GetFontSize() * 3.0f, ImGui::GetFontSize() * 1.5f));
        ImGui::SameLine();
        ImGui::Text("%s  (%.3f, %.3f, %.3f)", label, linear[0], linear[1], linear[2]);
    }

    float FieldSize()
    {
        return std::min(ImGui::GetContentRegionAvail().x, ImGui::GetFontSize() * 22.0f);
    }

    // ---- 検証 ------------------------------------------------------------------------------

    struct ValidationGroup
    {
        const char* Phase;
        const char* Name;
        ValidationReport (*Run)();
        ValidationReport Result;
        double Seconds = 0.0;
        bool Ran = false;
    };

    std::vector<ValidationGroup>& ValidationGroups()
    {
        static std::vector<ValidationGroup> groups = {
            {"2", "熱伝導と相変化", RunHeatValidation},
            {"3", "移流・拡散（CPU 参照）", RunTransportValidation},
            {"3", "Simulation LOD・Sparse Grid", RunSimulationLodValidation},
            {"4", "燃焼（CH₄ 1 段反応）", RunCombustionValidation},
            {"4", "反応拡散（Gray–Scott）", RunReactionDiffusionValidation},
            {"4", "腐食・酸化", RunCorrosionValidation},
            {"4", "Science Material", RunScienceMaterialValidation},
            {"5", "分光・薄膜干渉", RunSpectralValidation},
            {"5", "コースティクス・蜃気楼", RunOpticsValidation},
            {"5", "地形侵食", RunErosionValidation},
            {"6", "電磁場（FDTD）", RunElectromagneticsValidation},
            {"6", "プラズマ（PIC）", RunPlasmaValidation},
            {"6", "天体（N 体）", RunGravityValidation},
            {"6", "生物の成長（Monod）", RunGrowthValidation},
            {"6", "自動微分・代理モデル", RunLearningValidation},
        };
        return groups;
    }

    void RunGroup(ValidationGroup& group)
    {
        const auto start = std::chrono::steady_clock::now();
        group.Result = group.Run();
        group.Seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        group.Ran = true;
    }

    void DrawValidationTab()
    {
        using Result = std::pair<size_t, ValidationGroup>;
        static std::future<std::vector<Result>> job;
        static std::string error;
        auto& groups = ValidationGroups();
        if (job.valid() && job.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
        {
            try
            {
                for (auto& [index, result] : job.get())
                {
                    groups[index] = std::move(result);
                }
            }
            catch (const std::exception& failure)
            {
                error = failure.what();
            }
        }
        const auto launch = [&](std::optional<size_t> selected) {
            std::vector<Result> pending;
            for (size_t index = 0; index < groups.size(); ++index)
            {
                if (!selected || *selected == index)
                {
                    const auto& group = groups[index];
                    pending.emplace_back(index, ValidationGroup{group.Phase, group.Name, group.Run});
                }
            }
            error.clear();
            job = std::async(std::launch::async, [pending = std::move(pending)]() mutable {
                for (auto& entry : pending)
                {
                    RunGroup(entry.second);
                }
                return pending;
            });
        };

        ImGui::TextWrapped("各ソルバーを解析解・保存則・文献値と比べます。");
        ImGui::BeginDisabled(job.valid());
        if (ImGui::Button("すべて実行"))
        {
            launch(std::nullopt);
        }
        ImGui::EndDisabled();
        if (job.valid())
        {
            ImGui::TextDisabled("検証を実行中");
        }
        if (!error.empty())
        {
            ImGui::TextColored(FailColor, "%s", error.c_str());
        }
        int passed = 0, failed = 0;
        for (const ValidationGroup& group : ValidationGroups())
        {
            for (const ValidationCheck& check : group.Result)
            {
                (check.Passed() ? passed : failed)++;
            }
        }
        ImGui::SameLine();
        ImGui::TextColored(failed ? FailColor : PassColor, "合格 %d | 不合格 %d", passed, failed);

        for (size_t index = 0; index < groups.size(); ++index)
        {
            const auto& group = groups[index];
            ImGui::PushID(group.Name);
            const bool ok = group.Ran && AllPassed(group.Result);
            char header[160];
            std::snprintf(header, sizeof(header), "Phase %s  %s%s###group", group.Phase, group.Name,
                          !group.Ran ? "" : (ok ? "  ✓" : "  ✗"));
            const bool open = ImGui::CollapsingHeader(header);
            ImGui::SameLine(ImGui::GetContentRegionAvail().x - ImGui::GetFontSize() * 3.0f);
            ImGui::BeginDisabled(job.valid());
            if (ImGui::SmallButton("実行"))
            {
                launch(index);
            }
            ImGui::EndDisabled();
            if (open && group.Ran)
            {
                ImGui::TextDisabled("%.2f s", group.Seconds);
                if (ImGui::BeginTable("checks", 4, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH))
                {
                    ImGui::TableSetupColumn("項目");
                    ImGui::TableSetupColumn("計算値");
                    ImGui::TableSetupColumn("期待値 ± 許容");
                    ImGui::TableSetupColumn("比較相手");
                    ImGui::TableHeadersRow();
                    for (const ValidationCheck& check : group.Result)
                    {
                        ImGui::TableNextRow();
                        ImGui::TableNextColumn();
                        ImGui::TextColored(check.Passed() ? PassColor : FailColor, "%s", check.Name.c_str());
                        ImGui::TableNextColumn();
                        ImGui::Text("%.6g %s", check.Measured, check.Unit.c_str());
                        ImGui::TableNextColumn();
                        ImGui::Text("%.6g ± %.2g", check.Expected, check.Tolerance);
                        ImGui::TableNextColumn();
                        ImGui::TextUnformatted(check.Reference.c_str());
                    }
                    ImGui::EndTable();
                }
            }
            ImGui::PopID();
        }
    }

    // ---- Phase 2：熱 ----------------------------------------------------------------------------

    const char* MaterialName(MaterialId id)
    {
        static std::string names[static_cast<int>(MaterialId::Count)];
        std::string& name = names[static_cast<int>(id)];
        if (name.empty())
        {
            name = std::string(MaterialDatabase::Get(id).Name);
        }
        return name.c_str();
    }

    void MaterialCombo(const char* label, MaterialId& id)
    {
        if (ImGui::BeginCombo(label, MaterialName(id)))
        {
            for (int index = 0; index < static_cast<int>(MaterialId::Air); ++index)
            {
                const MaterialId candidate = static_cast<MaterialId>(index);
                if (ImGui::Selectable(MaterialName(candidate), candidate == id))
                {
                    id = candidate;
                }
            }
            ImGui::EndCombo();
        }
    }

    void DrawHeatTab()
    {
        auto& scene = ScienceEngine::HeatScene();
        ImGui::Checkbox("熱伝導と相変化を動かす", &scene.Enabled);
        ImGui::SameLine();
        if (ImGui::Button("リセット###heat_reset"))
        {
            ScienceEngine::Heat().RequestReset();
        }
        ImGui::TextDisabled("板の上に塊を置き、板の下面中央を加熱します。周囲の気温と湿度は科学設定の地表の値です。");
        MaterialCombo("板の材料", scene.SlabMaterial);
        MaterialCombo("塊の材料", scene.BlockMaterial);
        ImGui::SliderFloat("塊の初期温度", &scene.BlockCelsius, -150.0f, 1000.0f, "%.1f °C", Clamp);
        ImGui::SliderInt("1 辺のセル数", &scene.CellsPerSide, 8, 48, "%d", Clamp);
        ImGui::SliderFloat("セル幅", &scene.CellMeters, 0.001f, 0.2f, "%.3f m", Clamp | ImGuiSliderFlags_Logarithmic);
        ImGui::SliderFloat("ヒーター", &scene.HeaterWatts, 0.0f, 5000.0f, "%.0f W", Clamp | ImGuiSliderFlags_Logarithmic);
        ImGui::SliderFloat("対流熱伝達率", &scene.ConvectionCoefficient, 0.0f, 200.0f, "%.1f W/(m²·K)", Clamp);
        ImGui::SliderFloat("日射", &scene.SolarIrradiance, 0.0f, 1400.0f, "%.0f W/m²", Clamp);
        ImGui::SliderFloat("追加の時間倍率", &scene.TimeScale, 0.0f, 1000.0f, "%.1f 倍", Clamp | ImGuiSliderFlags_Logarithmic);

        const auto& heat = ScienceEngine::Heat().Latest();
        if (!scene.Enabled || heat.Revision == 0)
        {
            return;
        }
        if (heat.DroppedSeconds > 0.0)
        {
            ImGui::TextColored(WarningColor, "安定条件の刻みが足りず %.0f s を省略しました。", heat.DroppedSeconds);
        }
        ImGui::Text("全エネルギー %.4e J | 全水量 %.4e kg", heat.Energy, heat.Water);
        DrawFieldSlice("heat_temperature", heat.Temperature, FieldSize());
        DrawFieldSlice("heat_liquid", heat.Liquid, FieldSize() * 0.5f);
    }

    // ---- Phase 4：化学・材料 ----------------------------------------------------------------

    void DrawChemistryTab()
    {
        auto& scene = ScienceEngine::ChemistryScene();
        ImGui::SeparatorText("反応拡散（Gray–Scott）");
        ImGui::Checkbox("反応拡散を動かす", &scene.ReactionDiffusionEnabled);
        ImGui::SameLine();
        if (ImGui::Button("リセット###chemistry_reset"))
        {
            ScienceEngine::Chemistry().RequestReset();
        }
        ImGui::SliderFloat("供給率 F", &scene.Feed, 0.0f, 0.1f, "%.4f", Clamp);
        ImGui::SliderFloat("除去率 k", &scene.Kill, 0.0f, 0.1f, "%.4f", Clamp);
        ImGui::SetItemTooltip("Pearson 1993 の相図：F 0.035 / k 0.060 で斑点の自己複製、F 0.04 / k 0.06 で縞、F 0.025 / k 0.05 で波。");
        ImGui::SliderFloat("1 秒あたりの無次元時間", &scene.PatternTimePerSecond, 0.0f, 2000.0f, "%.0f", Clamp);
        ImGui::SliderInt("格子", &scene.PatternCells, 64, 256, "%d", Clamp);
        if (scene.ReactionDiffusionEnabled)
        {
            DrawFieldSlice("gray_scott", ScienceEngine::Chemistry().PatternSlice(), FieldSize());
        }

        ImGui::SeparatorText("燃焼（CH₄ + 2 O₂ → CO₂ + 2 H₂O、Westbrook & Dryer 1981）");
        ImGui::Checkbox("燃焼反応器を動かす", &scene.CombustionEnabled);
        ImGui::SliderFloat("当量比 φ", &scene.EquivalenceRatio, 0.3f, 3.0f, "%.2f", Clamp);
        ImGui::SliderFloat("初期温度", &scene.InitialKelvin, 300.0f, 2000.0f, "%.0f K", Clamp);
        ImGui::SliderFloat("燃焼の時間倍率", &scene.CombustionTimeScale, 1.0e-6f, 1.0f, "%.1e 倍", Clamp | ImGuiSliderFlags_Logarithmic);
        ImGui::SetItemTooltip("実時間 1 秒で進める物理時間。燃焼は ms で進むので、既定は 1/1000 倍です。");
        if (scene.CombustionEnabled)
        {
            const CombustionReactor& reactor = ScienceEngine::Chemistry().Reactor();
            const auto& state = reactor.Current();
            ImGui::Text("物理時間 %.3f ms | 温度 %.0f K | 進行度 %.1f %%", state.TimeSeconds * 1.0e3, state.TemperatureKelvin,
                        reactor.MaxProgress() > 0.0 ? 100.0 * state.Progress / reactor.MaxProgress() : 0.0);
            if (reactor.IgnitionDelaySeconds() >= 0.0)
            {
                ImGui::Text("着火遅れ（+400 K）%.3f ms", reactor.IgnitionDelaySeconds() * 1.0e3);
            }
            ImGui::Text("モル分率 CH₄ %.3f | O₂ %.3f | CO₂ %.3f | H₂O %.3f", reactor.MoleFraction(GasSpecies::Methane),
                        reactor.MoleFraction(GasSpecies::Oxygen), reactor.MoleFraction(GasSpecies::CarbonDioxide),
                        reactor.MoleFraction(GasSpecies::Water));
            ImGui::TextDisabled("1 段総括反応は火炎温度・発熱の総量を表しますが、解離や中間生成物は扱いません。");
        }

        ImGui::SeparatorText("腐食・酸化（Science Material）");
        ImGui::Checkbox("腐食と酸化を動かす", &scene.CorrosionEnabled);
        ImGui::SameLine();
        if (ImGui::Button("リセット###corrosion_reset"))
        {
            ScienceEngine::Corrosion().RequestReset();
        }
        ImGui::SliderFloat("SO₂ 沈着量", &scene.SulfurDioxideDeposition, 0.0f, 200.0f, "%.1f mg/(m²·日)", Clamp);
        ImGui::SliderFloat("塩化物の沈着量", &scene.ChlorideDeposition, 0.0f, 1500.0f, "%.1f mg/(m²·日)", Clamp | ImGuiSliderFlags_Logarithmic);
        ImGui::SetItemTooltip("海岸近くでは 60–300、都市部の SO₂ は 10–35 が目安です（ISO 9223）。");
        ImGui::SliderFloat("1 秒あたりの日数", &scene.CorrosionDaysPerSecond, 0.0f, 3650.0f, "%.0f 日", Clamp | ImGuiSliderFlags_Logarithmic);
        ImGui::SliderFloat("炉の温度（シリコン）", &scene.FurnaceCelsius, 20.0f, 1200.0f, "%.0f °C", Clamp);
        ImGui::SliderFloat("1 秒あたりの炉の時間", &scene.OxidationMinutesPerSecond, 0.0f, 600.0f, "%.1f 分", Clamp | ImGuiSliderFlags_Logarithmic);

        const CorrosionSimulation& corrosion = ScienceEngine::Corrosion();
        const CorrosionEnvironment environment = corrosion.Environment();
        ImGui::Text("ISO 9223 の 1 年目の腐食速度 %.1f µm/年（気温 %.1f °C、湿度 %.0f %%）",
                    AtmosphericCorrosion::FirstYearRateMicrometers(environment), environment.TemperatureCelsius,
                    environment.RelativeHumidityPercent);
        ImGui::Text("経過 %.0f 日 | 鋼の侵食深さ %.2f µm", corrosion.ExposedDays(), corrosion.Steel().RustDepthMicrometers());
        const ScienceMaterialAppearance steel = corrosion.Steel().Appearance();
        ColorSwatch("炭素鋼", steel.BaseColor);
        ImGui::TextDisabled("錆の被覆 %.0f %% | 粗さ %.2f | 金属度 %.2f（被覆率・粗さは表示用の仮定）", steel.RustCoverage * 100.0,
                            steel.Roughness, steel.Metallic);
        ImGui::Text("炉の中 %.1f 分 | シリコンの酸化膜 %.1f nm", corrosion.FurnaceMinutes(), corrosion.Silicon().OxideNanometers());
        ColorSwatch("シリコン", corrosion.Silicon().Appearance().BaseColor);
        ImGui::TextDisabled("色は SiO₂ 膜の薄膜干渉（Airy の式）を等色関数で積分した値です。");
    }

    // ---- Phase 5：光学・地質 -----------------------------------------------------------------

    void DrawOpticsTab()
    {
        ImGui::SeparatorText("分光（黒体・薄膜干渉）");
        static float temperature = 5800.0f;
        ImGui::SliderFloat("黒体の温度", &temperature, 1000.0f, 20000.0f, "%.0f K", Clamp | ImGuiSliderFlags_Logarithmic);
        const auto xy = Spectral::BlackbodyChromaticity(temperature);
        Rgb color = Spectral::BlackbodyColor(temperature);
        const double peak = std::max({color[0], color[1], color[2]});
        for (double& value : color)
        {
            value = std::max(value, 0.0) / peak;
        }
        ColorSwatch("黒体の色", color);
        ImGui::TextDisabled("色度 (x, y) = (%.4f, %.4f)", xy[0], xy[1]);

        static float filmNanometers = 300.0f;
        static float filmIndex = 1.33f;
        ImGui::SliderFloat("膜の厚さ", &filmNanometers, 0.0f, 1500.0f, "%.0f nm", Clamp);
        ImGui::SliderFloat("膜の屈折率", &filmIndex, 1.0f, 2.5f, "%.2f", Clamp);
        const Rgb film = Spectral::ReflectanceColor([&](double wavelength) {
            return Spectral::ThinFilmReflectance(wavelength, 1.0, filmIndex, filmNanometers, {1.0, 0.0});
        });
        ColorSwatch("空気中の膜（シャボン玉）", film);
        ImGui::TextDisabled("BK7 の屈折率 n_d = %.5f（Sellmeier）", Spectral::Bk7RefractiveIndex(587.56));

        ImGui::SeparatorText("コースティクス（水面 → 水底の光子追跡）");
        static float amplitude = 4.0f;
        static float depth = 0.5f;
        static FieldSlice caustic;
        ImGui::SliderFloat("波の振幅", &amplitude, 0.0f, 20.0f, "%.1f mm", Clamp);
        ImGui::SliderFloat("水深", &depth, 0.05f, 3.0f, "%.2f m", Clamp);
        if (ImGui::Button("追跡する"))
        {
            CausticSettings settings;
            settings.DepthMeters = depth;
            const double size = settings.SurfaceCells * settings.CellMeters;
            const double a = amplitude * 1.0e-3;
            caustic = CausticTracer::Trace(settings, [&](double x, double z) {
                constexpr double TwoPi = 6.283185307179586;
                return a * (0.6 * std::cos(TwoPi * 3.0 * x / size) + 0.5 * std::sin(TwoPi * 2.0 * z / size + 0.7) +
                            0.3 * std::cos(TwoPi * (4.0 * x + 3.0 * z) / size));
            });
        }
        DrawFieldSlice("caustics", caustic, FieldSize());

        ImGui::SeparatorText("蜃気楼（温度の層を通る光線）");
        static AtmosphereLayer air;
        float excess = static_cast<float>(air.GroundExcessKelvin);
        float scale = static_cast<float>(air.ScaleHeightMeters);
        static float eyeHeight = 1.6f;
        ImGui::SliderFloat("地面と空気の温度差", &excess, -15.0f, 30.0f, "%+.1f K", Clamp);
        ImGui::SliderFloat("温度差の厚さ", &scale, 0.05f, 20.0f, "%.2f m", Clamp | ImGuiSliderFlags_Logarithmic);
        ImGui::SliderFloat("目の高さ", &eyeHeight, 0.2f, 10.0f, "%.1f m", Clamp);
        air.GroundExcessKelvin = excess;
        air.ScaleHeightMeters = scale;
        air.AirKelvin = Units::CelsiusToKelvin(ScienceEngine::Atmosphere().SurfaceTemperatureCelsius);
        // 仰角 −6..+2 mrad の光線の 1.5 km 先の高さ（下位蜃気楼では下向きの光線が曲がり上がる）
        float heights[33];
        for (int index = 0; index < 33; ++index)
        {
            const double elevation = (-6.0 + 8.0 * index / 32.0) * 1.0e-3;
            heights[index] = static_cast<float>(MirageTracer::Trace(air, eyeHeight, elevation, 1500.0, 2.0).back().Z);
        }
        ImGui::PlotLines("1.5 km 先の高さ", heights, 33, 0, "仰角 −6 → +2 mrad", 0.0f, FLT_MAX,
                         ImVec2(0.0f, ImGui::GetFontSize() * 6.0f));
        ImGui::TextDisabled("高さが 0 の光線は地面に当たります。0 から立ち上がる部分が逃げ水（下位蜃気楼）です。");
    }

    void DrawGeologyTab()
    {
        auto& lab = ScienceEngine::Laboratory();
        ImGui::Checkbox("地形侵食を動かす", &lab.ErosionEnabled);
        ImGui::SameLine();
        if (ImGui::Button("リセット###erosion_reset"))
        {
            ScienceEngine::Erosion().RequestReset();
        }
        ImGui::SliderFloat("1 秒あたりの回数", &lab.ErosionStepsPerSecond, 0.0f, 200.0f, "%.0f 回", Clamp);
        ImGui::SliderFloat("安息角", &lab.TalusAngleDegrees, 5.0f, 80.0f, "%.0f°", Clamp);
        ImGui::SliderFloat("1 回の雨量", &lab.RainMillimetersPerStep, 0.0f, 50.0f, "%.1f mm", Clamp);
        ImGui::SliderFloat("土砂の運搬能力", &lab.SedimentCapacity, 0.0f, 1.0f, "%.3f", Clamp);
        ImGui::SliderInt("格子", &lab.ErosionCells, 64, 256, "%d", Clamp);
        const auto& terrain = ScienceEngine::Erosion().Latest();
        if (!lab.ErosionEnabled || terrain.Height.Width == 0)
        {
            return;
        }
        ImGui::Text("%lld 回 | 体積の相対変化 %+.2e | 最大斜面 %.1f°", terrain.Steps,
                    terrain.RelativeVolumeChange, terrain.MaxSlopeDegrees);
        DrawFieldSlice("terrain", terrain.Height, FieldSize());
        DrawFieldSlice("water", terrain.Water, FieldSize() * 0.5f);
    }

    // ---- Phase 6 ---------------------------------------------------------------------------------

    void DrawFieldsTab()
    {
        auto& lab = ScienceEngine::Laboratory();
        ImGui::SeparatorText("電磁場（2 次元 FDTD、TMz、完全導体の箱）");
        ImGui::Checkbox("電磁場を動かす", &lab.ElectromagneticEnabled);
        ImGui::SameLine();
        if (ImGui::Button("リセット###field_reset"))
        {
            ScienceEngine::Fields().RequestReset();
        }
        ImGui::SliderInt("1 秒あたりの刻み", &lab.FieldStepsPerSecond, 0, 6000, "%d", Clamp);
        ImGui::SliderFloat("波源の周波数", &lab.SourceFrequencyGigahertz, 1.0f, 60.0f, "%.1f GHz", Clamp);
        const auto& fields = ScienceEngine::Fields().Latest();
        if (lab.ElectromagneticEnabled && fields.Electric)
        {
            ImGui::Text("%s | 物理時間 %.3f ns | エネルギー %.3e J/m",
                        fields.ElectricOnGpu ? "GPU FDTD" : "CPU FDTD",
                        fields.ElectricSeconds * 1.0e9, fields.ElectricEnergy);
            DrawFieldSlice("ez", *fields.Electric, FieldSize());
        }

        ImGui::SeparatorText("プラズマ（1 次元静電 PIC、冷たいプラズマ振動）");
        ImGui::Checkbox("プラズマを動かす", &lab.PlasmaEnabled);
        ImGui::SliderFloat("1 秒あたりの ω_p t", &lab.PlasmaTimePerSecond, 0.0f, 100.0f, "%.1f", Clamp);
        ImGui::SliderFloat("初期の変位", &lab.PlasmaPerturbation, 0.0f, 0.2f, "%.3f", Clamp);
        if (lab.PlasmaEnabled && !fields.PlasmaField.empty())
        {
            ImGui::Text("ω_p t = %.1f | 電場 %.3e | 運動 %.3e | 合計 %.4e", fields.PlasmaTime, fields.PlasmaFieldEnergy,
                        fields.PlasmaKineticEnergy, fields.PlasmaFieldEnergy + fields.PlasmaKineticEnergy);
            ImGui::PlotLines("電場 E(x)", fields.PlasmaField.data(), static_cast<int>(fields.PlasmaField.size()),
                             0, nullptr, -0.02f, 0.02f,
                             ImVec2(0.0f, ImGui::GetFontSize() * 5.0f));
        }
    }

    void DrawAstroBioTab()
    {
        auto& lab = ScienceEngine::Laboratory();
        const auto& simulation = ScienceEngine::AstroBio().Latest();
        ImGui::SeparatorText("天体（内側の太陽系、N 体・速度 Verlet）");
        ImGui::Checkbox("天体を動かす", &lab.GravityEnabled);
        ImGui::SameLine();
        if (ImGui::Button("リセット###astro_reset"))
        {
            ScienceEngine::AstroBio().RequestReset();
        }
        ImGui::SliderFloat("1 秒あたりの日数", &lab.GravityDaysPerSecond, 0.0f, 3650.0f, "%.1f 日", Clamp | ImGuiSliderFlags_Logarithmic);
        if (lab.GravityEnabled && !simulation.Bodies.empty())
        {
            ImGui::Text("経過 %.1f 年 | 全エネルギーの相対変化 %+.2e", simulation.ElapsedDays / 365.25,
                        simulation.RelativeEnergyChange);
            // 上から見た軌道（火星までが見える縮尺、木星は枠の外なら端に描く）
            const float size = FieldSize();
            const ImVec2 origin = ImGui::GetCursorScreenPos();
            const ImVec2 center(origin.x + size * 0.5f, origin.y + size * 0.5f);
            ImDrawList* drawList = ImGui::GetWindowDrawList();
            drawList->AddRectFilled(origin, ImVec2(origin.x + size, origin.y + size), IM_COL32(10, 12, 20, 255));
            const double scale = size * 0.5 / (1.7 * GravitySystem::AstronomicalUnit);
            for (const Body& body : simulation.Bodies)
            {
                const float x = std::clamp(static_cast<float>(center.x + body.Position[0] * scale), origin.x, origin.x + size);
                const float y = std::clamp(static_cast<float>(center.y - body.Position[1] * scale), origin.y, origin.y + size);
                const bool sun = body.Mass > 1.0e29;
                drawList->AddCircleFilled(ImVec2(x, y), sun ? 5.0f : 3.0f, sun ? IM_COL32(255, 210, 80, 255) : IM_COL32(150, 200, 255, 255));
                if (!sun)
                {
                    drawList->AddText(ImVec2(x + 4.0f, y - 6.0f), IM_COL32(200, 200, 200, 255), body.Name.c_str());
                }
            }
            ImGui::Dummy(ImVec2(size, size));
        }

        ImGui::SeparatorText("生物の成長（コロニー、Monod 式と基質の拡散）");
        ImGui::Checkbox("コロニーを育てる", &lab.GrowthEnabled);
        ImGui::SliderFloat("1 秒あたりの時間", &lab.GrowthHoursPerSecond, 0.0f, 24.0f, "%.2f 時間", Clamp | ImGuiSliderFlags_Logarithmic);
        if (lab.GrowthEnabled)
        {
            ImGui::Text("経過 %.1f 時間 | 生物量の合計 %.3f | 基質の合計 %.3f（格子 1.28 cm 四方）",
                        simulation.ElapsedHours, simulation.TotalBiomass, simulation.TotalSubstrate);
            DrawFieldSlice("colony", simulation.Biomass, FieldSize());
        }
    }

    void DrawLearningTab()
    {
        ImGui::TextWrapped("逆モードの自動微分で、熱伝導ソルバーの出力をパラメーターで微分できます（微分可能シミュレーション）。");
        static InverseHeatResult inverse;
        static float trueDiffusivity = 2.0e-5f;
        static float guess = 6.0e-5f;
        ImGui::SliderFloat("真の熱拡散率", &trueDiffusivity, 1.0e-6f, 1.0e-4f, "%.2e m²/s", Clamp | ImGuiSliderFlags_Logarithmic);
        ImGui::SliderFloat("初期推定", &guess, 1.0e-6f, 1.5e-4f, "%.2e m²/s", Clamp | ImGuiSliderFlags_Logarithmic);
        if (ImGui::Button("観測から拡散率を推定"))
        {
            inverse = SolveInverseHeatProblem(trueDiffusivity, guess);
        }
        if (inverse.Iterations > 0)
        {
            ImGui::Text("推定 %.4e m²/s（真値の %.4f 倍）| 反復 %d 回 | 残差 %.2e", inverse.EstimatedDiffusivity,
                        inverse.EstimatedDiffusivity / inverse.TrueDiffusivity, inverse.Iterations, inverse.FinalLoss);
        }
        ImGui::TextDisabled("代理モデル（Neural Surrogate）の精度は「検証」タブの Phase 6 で確認できます。");
    }

    // ---- SimulationProfiler・物質 ----------------------------------------------------------------

    void DrawProfilerTab()
    {
        auto& time = ScienceEngine::Time();
        ImGui::SliderFloat("負荷の予算", &time.BudgetMillisecondsPerSecond, 0.0f, 500.0f, "%.0f ms/s", Clamp);
        ImGui::SetItemTooltip("計測したソルバーの計算負荷の目安。超えると重要度の低い系から更新頻度を下げます（Simulation LOD）。0 で無制限。");
        const auto& scheduler = ScienceEngine::Scheduler();
        if (!scheduler.GraphError().empty())
        {
            ImGui::TextColored(FailColor, "%s", scheduler.GraphError().c_str());
        }
        double load = 0.0;
        if (ImGui::BeginTable("profiler", 6, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_RowBg))
        {
            ImGui::TableSetupColumn("ソルバー（依存順）");
            ImGui::TableSetupColumn("目標");
            ImGui::TableSetupColumn("実測");
            ImGui::TableSetupColumn("LOD");
            ImGui::TableSetupColumn("主スレッド");
            ImGui::TableSetupColumn("ワーカー");
            ImGui::TableHeadersRow();
            for (const auto& system : scheduler.Status())
            {
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(system.Name.c_str());
                ImGui::TableNextColumn();
                ImGui::Text("%.1f Hz", system.TargetRateHz);
                ImGui::TableNextColumn();
                ImGui::Text("%.1f Hz", system.MeasuredRateHz);
                ImGui::TableNextColumn();
                ImGui::TextColored(system.RateScale < 0.999 ? WarningColor : ImGui::GetStyleColorVec4(ImGuiCol_Text), "×%.2f",
                                   system.RateScale);
                ImGui::TableNextColumn();
                ImGui::Text("%.2f ms", system.LastCostMilliseconds);
                ImGui::TableNextColumn();
                ImGui::Text("%.2f ms", system.WorkerMilliseconds);
                load += (system.LastCostMilliseconds + system.WorkerMilliseconds) * system.MeasuredRateHz;
            }
            ImGui::EndTable();
        }
        ImGui::Text("推定負荷 %.1f ms/s", load);

        ImGui::SeparatorText("GPU 輸送ソルバー（Async Compute）と CPU 参照の比較");
        static GpuTransportComparison comparison;
        ComputeSolver::PollTransportComparison(comparison);
        const TransportProblem problem;
        ImGui::TextDisabled("%d × %d × %d セル、%d 刻みの移流と拡散", problem.Grid.SizeX, problem.Grid.SizeY, problem.Grid.SizeZ, problem.Steps);
        const bool comparisonPending = ComputeSolver::TransportComparisonPending();
        ImGui::BeginDisabled(comparisonPending);
        if (ImGui::Button("GPU で実行して比べる"))
        {
            ComputeSolver::RequestTransportComparison();
        }
        ImGui::EndDisabled();
        if (comparisonPending)
        {
            ImGui::TextDisabled("比較を実行中");
        }
        if (comparison.Ran)
        {
            if (!comparison.Error.empty())
            {
                ImGui::TextColored(FailColor, "%s", comparison.Error.c_str());
            }
            else
            {
                const double relative = comparison.MaxValue > 0.0 ? comparison.MaxAbsoluteDifference / comparison.MaxValue : 0.0;
                ImGui::TextColored(relative < 1.0e-4 ? PassColor : FailColor, "最大差 %.2e（場の最大値の %.2e 倍）",
                                   comparison.MaxAbsoluteDifference, relative);
                ImGui::Text("GPU %.2f ms | CPU %.1f ms | 総量 GPU %.6e / CPU %.6e", comparison.GpuMilliseconds,
                            comparison.CpuMilliseconds, comparison.GpuTotal, comparison.CpuTotal);
                ImGui::TextDisabled("GPU は float、CPU 参照も float で同じ順序の計算です。差は丸め誤差の目安です。");
            }
        }
    }

    void DrawSubstanceTab()
    {
        ImGui::TextWrapped("熱・相変化・光学のソルバーが使う物性値です（室温付近の代表値）。出典の測定条件を確認してから使ってください。");
        if (ImGui::BeginTable("substances", 8,
                              ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollX | ImGuiTableFlags_BordersInnerV))
        {
            ImGui::TableSetupColumn("物質");
            ImGui::TableSetupColumn("密度 kg/m³");
            ImGui::TableSetupColumn("比熱 J/(kg·K)");
            ImGui::TableSetupColumn("熱伝導率 W/(m·K)");
            ImGui::TableSetupColumn("融点 K");
            ImGui::TableSetupColumn("融解熱 kJ/kg");
            ImGui::TableSetupColumn("放射率 / 屈折率");
            ImGui::TableSetupColumn("出典");
            ImGui::TableHeadersRow();
            for (const ScientificMaterial& material : MaterialDatabase::All())
            {
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::Text("%.*s", static_cast<int>(material.Name.size()), material.Name.data());
                ImGui::TableNextColumn();
                ImGui::Text("%.4g", material.DensityKilogramsPerCubicMeter);
                ImGui::TableNextColumn();
                ImGui::Text("%.4g", material.SolidSpecificHeat);
                ImGui::TableNextColumn();
                ImGui::Text("%.4g", material.SolidConductivity);
                ImGui::TableNextColumn();
                if (material.HasMelting())
                {
                    ImGui::Text("%.2f", material.MeltingPointKelvin);
                }
                else
                {
                    ImGui::TextDisabled("—");
                }
                ImGui::TableNextColumn();
                if (material.HasMelting())
                {
                    ImGui::Text("%.1f", material.LatentHeatOfFusion / 1000.0);
                }
                else
                {
                    ImGui::TextDisabled("—");
                }
                ImGui::TableNextColumn();
                if (material.RefractiveIndex > 0.0)
                {
                    ImGui::Text("%.2f / %.3f", material.Emissivity, material.RefractiveIndex);
                }
                else
                {
                    ImGui::Text("%.2f / 不透明", material.Emissivity);
                }
                ImGui::TableNextColumn();
                ImGui::Text("%.*s", static_cast<int>(material.Source.size()), material.Source.data());
            }
            ImGui::EndTable();
        }
    }
}

void ImGuiManager::DrawScienceStudioWindow()
{
    RenderProfiler::ScopedEvent profile("Science Studio UI", nullptr);
    ImGui::SetNextWindowSize(ImVec2(560.0f, 720.0f), ImGuiCond_FirstUseEver);
    if (!EditorWindowRegistry::BeginEditorWindow("ScienceStudio", &m_ShowScienceStudioWindow))
    {
        ImGui::End();
        return;
    }
    if (ImGui::BeginTabBar("science_studio_tabs", ImGuiTabBarFlags_FittingPolicyScroll))
    {
        const struct
        {
            const char* Label;
            void (*Draw)();
        } tabs[] = {
            {"検証", DrawValidationTab},       {"熱", DrawHeatTab},           {"化学・材料", DrawChemistryTab},
            {"光学", DrawOpticsTab},           {"地質", DrawGeologyTab},       {"電磁場・プラズマ", DrawFieldsTab},
            {"天体・生物", DrawAstroBioTab},   {"自動微分", DrawLearningTab},  {"プロファイラ", DrawProfilerTab},
            {"物質", DrawSubstanceTab},
        };
        for (const auto& tab : tabs)
        {
            if (ImGui::BeginTabItem(tab.Label))
            {
                tab.Draw();
                ImGui::EndTabItem();
            }
        }
        ImGui::EndTabBar();
    }
    ImGui::End();
}
