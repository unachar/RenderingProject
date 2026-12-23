// Render Graph の表。行 = リソース、列 = パス。寿命を帯で、読み書きを記号で示す
#include "rendergraphview.h"
#include "editordesign.h"
#include <algorithm>
#include <cstdio>

namespace Design = EditorDesign;
using VectorIcons::Icon;

namespace
{
    std::string Bytes(uint64_t bytes)
    {
        char text[32];
        if (bytes >= 1048576)
            std::snprintf(text, sizeof(text), "%.1f MB", static_cast<double>(bytes) / 1048576);
        else if (bytes)
            std::snprintf(text, sizeof(text), "%.1f KB", static_cast<double>(bytes) / 1024);
        else
            return "—";
        return text;
    }
    constexpr ImU32 kRead = IM_COL32(88, 160, 230, 255), kWrite = IM_COL32(236, 146, 74, 255);
}

void RenderGraphView::Draw(const std::vector<RenderGraphSnapshot>& graphs)
{
    if (graphs.empty())
    {
        Design::EmptyState(Icon::Graph, "まだ記録がありません", "シーンを描画すると、直前のフレームで実行した Render Graph がここに並びます");
        return;
    }
    static int s_Graph = 0;
    static char s_Filter[64] = "";
    s_Graph = std::clamp(s_Graph, 0, static_cast<int>(graphs.size()) - 1);
    const float font = ImGui::GetFontSize();
    ImGui::SetNextItemWidth(font * 18);
    if (ImGui::BeginCombo("##graph", graphs[s_Graph].Name.c_str()))
    {
        for (int i = 0; i < static_cast<int>(graphs.size()); ++i)
        {
            ImGui::PushID(i);
            if (ImGui::Selectable(graphs[i].Name.c_str(), i == s_Graph))
                s_Graph = i;
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    const RenderGraphSnapshot& g = graphs[s_Graph];
    ImGui::SameLine();
    Design::Search("filter", s_Filter, sizeof(s_Filter), "リソース名で絞り込み", font * 16);
    const auto culled = std::count_if(g.Passes.begin(), g.Passes.end(), [](const auto& p) { return p.Culled; });
    ImGui::Text("パス %zu", g.Passes.size() - static_cast<size_t>(culled));
    if (culled)
    {
        ImGui::SameLine();
        ImGui::TextDisabled("（不要で除いたもの %d）", static_cast<int>(culled));
    }
    ImGui::SameLine(0, font * 1.5f);
    ImGui::Text("バリア %u", g.Barriers());
    ImGui::SameLine(0, font * 1.5f);
    ImGui::Text("一時メモリ %s", Bytes(g.TransientBytes).c_str());
    if (g.SavedBytes)
    {
        ImGui::SameLine();
        ImGui::TextDisabled("（共有で %s 節約）", Bytes(g.SavedBytes).c_str());
    }
    ImGui::SameLine(0, font * 1.5f);
    const ImVec2 legend = ImGui::GetCursorScreenPos();
    ImDrawList* window = ImGui::GetWindowDrawList();
    window->AddCircleFilled(ImVec2(legend.x + font * 0.4f, legend.y + font * 0.55f), font * 0.26f, kRead);
    window->AddText(ImVec2(legend.x + font, legend.y), Design::Muted(), "読む");
    window->AddRectFilled(ImVec2(legend.x + font * 3.2f, legend.y + font * 0.28f), ImVec2(legend.x + font * 3.75f, legend.y + font * 0.83f), kWrite, 2);
    window->AddText(ImVec2(legend.x + font * 4.1f, legend.y), Design::Muted(), "書く");
    ImGui::Dummy(ImVec2(font * 6, font));

    std::vector<int> rows;
    for (int i = 0; i < static_cast<int>(g.Resources.size()); ++i)
        if (!s_Filter[0] || ImStristr(g.Resources[i].Name.c_str(), nullptr, s_Filter, nullptr))
            rows.push_back(i);
    const int passes = static_cast<int>(g.Passes.size());
    const ImGuiTableFlags flags = ImGuiTableFlags_ScrollX | ImGuiTableFlags_ScrollY | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit;
    if (passes == 0 || passes > 500 || !ImGui::BeginTable("##matrix", passes + 2, flags, ImVec2(0, 0)))
        return;
    ImGui::TableSetupScrollFreeze(2, 2);
    ImGui::TableSetupColumn("リソース", ImGuiTableColumnFlags_WidthFixed, font * 15);
    ImGui::TableSetupColumn("大きさ", ImGuiTableColumnFlags_WidthFixed, font * 4.5f);
    for (const auto& p : g.Passes)
        ImGui::TableSetupColumn(p.Name.c_str(), ImGuiTableColumnFlags_WidthFixed, font * 6.5f);
    ImGui::TableNextRow(ImGuiTableRowFlags_Headers);
    ImGui::TableNextColumn();
    ImGui::TextUnformatted("リソース");
    ImGui::TableNextColumn();
    ImGui::TextUnformatted("大きさ");
    for (const auto& p : g.Passes)
    {
        ImGui::TableNextColumn();
        ImGui::PushStyleColor(ImGuiCol_Text, p.Culled ? Design::Muted() : Design::Text());
        ImGui::TextUnformatted(p.Name.c_str());
        ImGui::PopStyleColor();
        ImGui::SetItemTooltip("%s%s%s", p.Name.c_str(), p.Compute ? "\nCompute キュー" : "", p.Culled ? "\n結果を誰も使わないため、実行していません" : "");
    }
    ImGui::TableNextRow(ImGuiTableRowFlags_Headers);
    ImGui::TableNextColumn();
    ImGui::TextDisabled("直前に入るバリア");
    ImGui::TableNextColumn();
    for (const auto& p : g.Passes)
    {
        ImGui::TableNextColumn();
        if (p.Culled)
            ImGui::TextDisabled("除去");
        else if (p.Barriers)
            ImGui::Text("%u", p.Barriers);
        else
            ImGui::TextDisabled("0");
    }
    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(rows.size()));
    while (clipper.Step())
        for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row)
        {
            const uint32_t index = static_cast<uint32_t>(rows[row]);
            const auto& r = g.Resources[index];
            const bool used = r.First <= r.Last;
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::PushStyleColor(ImGuiCol_Text, used ? Design::Text() : Design::Muted());
            ImGui::TextUnformatted(r.Name.c_str());
            ImGui::PopStyleColor();
            ImGui::SetItemTooltip("%s\n%s", r.Name.c_str(), r.Transient ? "一時リソース：帯の外ではメモリをほかと共有できます" : "グラフの外で管理しているリソース");
            ImGui::TableNextColumn();
            ImGui::TextDisabled("%s", Bytes(r.Bytes).c_str());
            for (int p = 0; p < passes; ++p)
            {
                if (!ImGui::TableNextColumn())
                    continue;
                const ImVec2 min = ImGui::GetCursorScreenPos();
                const float width = ImGui::GetContentRegionAvail().x, pad = ImGui::GetStyle().CellPadding.x, y = min.y + font * 0.55f;
                ImDrawList* draw = ImGui::GetWindowDrawList();
                if (used && p >= static_cast<int>(r.First) && p <= static_cast<int>(r.Last))
                {
                    const float x0 = p == static_cast<int>(r.First) ? min.x + width * 0.5f - font * 0.4f : min.x - pad;
                    const float x1 = p == static_cast<int>(r.Last) ? min.x + width * 0.5f + font * 0.4f : min.x + width + pad;
                    draw->AddRectFilled(ImVec2(x0, y - font * 0.38f), ImVec2(x1, y + font * 0.38f), Design::WithAlpha(r.Transient ? Design::Accent() : Design::Text(), r.Transient ? 0.24f : 0.10f), 2);
                }
                const auto& uses = g.Passes[p].Uses;
                const auto use = std::find_if(uses.begin(), uses.end(), [&](const auto& u) { return u.Resource == index; });
                if (use != uses.end())
                {
                    const float alpha = g.Passes[p].Culled ? 0.3f : 1.0f, x = min.x + width * 0.5f, shift = use->Reads && use->Writes ? font * 0.36f : 0;
                    if (use->Reads)
                        draw->AddCircleFilled(ImVec2(x - shift, y), font * 0.26f, Design::WithAlpha(kRead, alpha));
                    if (use->Writes)
                        draw->AddRectFilled(ImVec2(x + shift - font * 0.26f, y - font * 0.26f), ImVec2(x + shift + font * 0.26f, y + font * 0.26f), Design::WithAlpha(kWrite, alpha), 2);
                    ImGui::PushID(p);
                    ImGui::Dummy(ImVec2(width, font));
                    ImGui::SetItemTooltip("%s\n%s：%s\n状態：%s", g.Passes[p].Name.c_str(), r.Name.c_str(), use->Reads && use->Writes ? "読み書き" : (use->Writes ? "書き込み" : "読み取り"), use->State.c_str());
                    ImGui::PopID();
                }
            }
        }
    ImGui::EndTable();
}
