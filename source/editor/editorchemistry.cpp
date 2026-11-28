#include "pch.h"
#include "editorworkspace.h"
#include "imguimanager.h"
#include "science/chemistryengine.h"

#include <algorithm>

namespace
{
    using Science::ChemistryEngine;

    constexpr ImU32 LowConcentrationColor = IM_COL32(31, 43, 75, 255);
    constexpr ImU32 HighConcentrationColor = IM_COL32(249, 216, 105, 255);

    ImU32 ConcentrationColor(double concentration)
    {
        const float level = std::clamp(
            static_cast<float>(concentration / ChemistryEngine::InitialConcentrationMolesPerCubicMeter), 0.0f, 1.0f);
        const ImVec4 low = ImGui::ColorConvertU32ToFloat4(LowConcentrationColor);
        const ImVec4 high = ImGui::ColorConvertU32ToFloat4(HighConcentrationColor);
        return ImGui::ColorConvertFloat4ToU32(ImVec4(
            low.x + (high.x - low.x) * level, low.y + (high.y - low.y) * level, low.z + (high.z - low.z) * level, 1.0f));
    }

    void DrawConcentrationField(const ChemistryEngine::ConcentrationField& concentrations)
    {
        const float maxCellSize = ImGui::GetFontSize() * 0.30f;
        const float cellSize = std::clamp(
            ImGui::GetContentRegionAvail().x / ChemistryEngine::GridWidth, 0.0f, maxCellSize);
        if (cellSize < 0.5f)
        {
            return;
        }

        const ImVec2 origin = ImGui::GetCursorScreenPos();
        const ImVec2 size(ChemistryEngine::GridWidth * cellSize, ChemistryEngine::GridHeight * cellSize);
        ImGui::Dummy(size);
        ImDrawList* drawList = ImGui::GetWindowDrawList();
        if (ImGui::IsItemVisible())
        {
            for (int y = 0; y < ChemistryEngine::GridHeight; ++y)
            {
                for (int x = 0; x < ChemistryEngine::GridWidth; ++x)
                {
                    const ImVec2 topLeft(origin.x + x * cellSize, origin.y + y * cellSize);
                    const ImVec2 bottomRight(origin.x + (x + 1) * cellSize, origin.y + (y + 1) * cellSize);
                    drawList->AddRectFilled(topLeft, bottomRight,
                                            ConcentrationColor(concentrations[y * ChemistryEngine::GridWidth + x]));
                }
            }
        }

        if (ImGui::IsItemHovered())
        {
            const ImVec2 mouse = ImGui::GetIO().MousePos;
            const int x = std::clamp(static_cast<int>((mouse.x - origin.x) / cellSize), 0, ChemistryEngine::GridWidth - 1);
            const int y = std::clamp(static_cast<int>((mouse.y - origin.y) / cellSize), 0, ChemistryEngine::GridHeight - 1);
            ImGui::SetTooltip("NaCl %.4f mol/m³", concentrations[y * ChemistryEngine::GridWidth + x]);
        }

        const ImVec2 legend = ImGui::GetCursorScreenPos();
        const float legendHeight = ImGui::GetFontSize() * 0.4f;
        ImGui::Dummy(ImVec2(size.x, legendHeight));
        drawList->AddRectFilledMultiColor(legend, ImVec2(legend.x + size.x, legend.y + legendHeight),
                                          LowConcentrationColor, HighConcentrationColor,
                                          HighConcentrationColor, LowConcentrationColor);
        ImGui::Text("0 ～ %.1f mol/m³", ChemistryEngine::InitialConcentrationMolesPerCubicMeter);
    }
}

void ImGuiManager::DrawChemistryWindow()
{
    ImGui::SetNextWindowSize(ImVec2(460.0f, 480.0f), ImGuiCond_FirstUseEver);
    if (!EditorWindowRegistry::BeginEditorWindow("化学シミュレーション", &m_ShowChemistryWindow))
    {
        ImGui::End();
        return;
    }

    static ChemistryEngine engine;
    static bool playing = false;
    static float playbackRate = 120.0f;
    static double pendingSeconds = 0.0;
    static const double initialMoles = engine.MeasureConcentrations().TotalMoles;

    ImGui::TextUnformatted("希薄な食塩水の拡散");
    ImGui::TextWrapped("静止した水・無流束境界 | %.2f K | D = %.2e m²/s",
                       ChemistryEngine::TemperatureKelvin, ChemistryEngine::DiffusivitySquareMetersPerSecond);

    if (ImGui::Button(playing ? "一時停止###chemistry_play" : "再生###chemistry_play"))
    {
        playing = !playing;
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(playing);
    if (ImGui::Button("1ステップ"))
    {
        engine.Step();
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("リセット"))
    {
        engine.Reset();
        playing = false;
        pendingSeconds = 0.0;
    }
    ImGui::SliderFloat("再生倍率", &playbackRate, 1.0f, 600.0f, "%.0f 倍", ImGuiSliderFlags_Logarithmic);

    if (playing)
    {
        // Bound the catch-up work after an editor stall. The solver always advances by the same physical timestep.
        pendingSeconds += (std::min)(ImGui::GetIO().DeltaTime, 0.25f) * playbackRate;
        while (pendingSeconds >= ChemistryEngine::TimeStepSeconds)
        {
            engine.Step();
            pendingSeconds -= ChemistryEngine::TimeStepSeconds;
        }
    }

    ImGui::Separator();
    DrawConcentrationField(engine.GetConcentrations());

    const auto summary = engine.MeasureConcentrations();
    ImGui::Text("経過 %.0f s | 刻み %.0f s", engine.GetElapsedSeconds(), ChemistryEngine::TimeStepSeconds);
    ImGui::Text("濃度範囲 %.4f ～ %.4f mol/m³", summary.MinimumMolesPerCubicMeter, summary.MaximumMolesPerCubicMeter);
    ImGui::Text("物質量 %.6f µmol | 初期値との差 %+.2e %%", summary.TotalMoles * 1.0e6,
                (summary.TotalMoles - initialMoles) / initialMoles * 100.0);
    ImGui::End();
}
