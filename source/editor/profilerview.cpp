#include "profilerview.h"
#include "editordesign.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>

namespace Design = EditorDesign;
using VectorIcons::Icon;

namespace
{
    constexpr size_t kFrames = 240;
    constexpr ImU32 kCpu = IM_COL32(88, 160, 230, 255), kGpu = IM_COL32(120, 200, 130, 255);

    ImU32 EventColor(const std::string& name) // 同じパスは、いつも同じ色になる
    {
        uint32_t h = 2166136261u;
        for (unsigned char c : name)
            h = (h ^ c) * 16777619u;
        float r, g, b;
        ImGui::ColorConvertHSVtoRGB(static_cast<float>(h % 360) / 360.0f, 0.42f, Design::DarkTheme() ? 0.62f : 0.80f, r, g, b);
        return ImGui::GetColorU32(ImVec4(r, g, b, 1));
    }
    std::string Megabytes(uint64_t bytes)
    {
        char text[32];
        std::snprintf(text, sizeof(text), bytes >= 1024ull * 1048576 ? "%.2f GB" : "%.0f MB", static_cast<double>(bytes) / (bytes >= 1024ull * 1048576 ? 1073741824.0 : 1048576.0));
        return text;
    }
}

void ProfilerView::Push(const ProfilerSnapshot& snapshot)
{
    if (Paused || (At(0) && At(0)->Serial == snapshot.Serial))
        return;
    if (m_History.size() < kFrames)
        m_History.push_back(snapshot), m_Next = m_History.size() % kFrames;
    else
        m_History[m_Next] = snapshot, m_Next = (m_Next + 1) % kFrames;
    if (m_Selected >= 0 && ++m_Selected >= static_cast<int>(m_History.size())) // 調べているフレームを追いかける
        m_Selected = -1;
}

const ProfilerSnapshot* ProfilerView::At(size_t age) const
{
    if (age >= m_History.size())
        return nullptr;
    const size_t size = m_History.size(), newest = (m_Next + size - 1) % size;
    return &m_History[(newest + size - age) % size];
}
const ProfilerSnapshot* ProfilerView::Current() const
{
    return At(m_Selected < 0 ? 0 : static_cast<size_t>(m_Selected));
}

void ProfilerView::Draw()
{
    const ProfilerSnapshot* f = Current();
    if (!f)
    {
        Design::EmptyState(Icon::Clock, "計測を待っています", "数フレーム描画すると、CPU と GPU の時間がここに表示されます");
        return;
    }
    const float font = ImGui::GetFontSize();
    // 1 行目：まず「予算に収まっているか」が分かるようにする
    const double worst = (std::max)(f->CpuMs, f->GpuValid ? f->GpuMs : 0.0);
    const bool over = worst > static_cast<double>(BudgetMs);
    const auto figure = [&](const char* label, double ms, ImU32 color, bool valid) {
        ImGui::BeginGroup();
        ImGui::TextDisabled("%s", label);
        ImGui::PushStyleColor(ImGuiCol_Text, color);
        ImGui::PushFont(nullptr, font * 1.5f);
        if (valid)
            ImGui::Text("%.2f ms", ms);
        else
            ImGui::TextUnformatted("—");
        ImGui::PopFont();
        ImGui::PopStyleColor();
        ImGui::EndGroup();
        ImGui::SameLine(0, font * 2);
    };
    figure("CPU 描画処理", f->CpuMs, f->CpuMs > static_cast<double>(BudgetMs) ? Design::kError : kCpu, true);
    figure("GPU 描画処理", f->GpuMs, f->GpuMs > static_cast<double>(BudgetMs) ? Design::kError : kGpu, f->GpuValid);
    figure("フレーム間隔", f->FrameMs, Design::Text(), f->FrameMs > 0);
    ImGui::BeginGroup();
    ImGui::TextDisabled("判定");
    char verdict[160];
    if (over)
        std::snprintf(verdict, sizeof(verdict), "%s が予算を %.2f ms 超えています", f->GpuValid && f->GpuMs >= f->CpuMs ? "GPU" : "CPU", worst - static_cast<double>(BudgetMs));
    else
        std::snprintf(verdict, sizeof(verdict), "予算内（余裕 %.2f ms）", static_cast<double>(BudgetMs) - worst);
    ImGui::PushStyleColor(ImGuiCol_Text, over ? Design::kError : Design::kSuccess);
    ImGui::TextUnformatted(verdict);
    ImGui::PopStyleColor();
    ImGui::EndGroup();

    if (Design::Button("pause", Paused ? Icon::Play : Icon::Pause, Paused ? "再開" : "止める", "記録を止めて、今のフレームを詳しく見る", Paused))
        Paused = !Paused;
    ImGui::SameLine();
    ImGui::SetNextItemWidth(font * 9);
    static const std::pair<const char*, float> budgets[] = {{"目標 30 fps", 1000.0f / 30}, {"目標 60 fps", 1000.0f / 60}, {"目標 120 fps", 1000.0f / 120}, {"目標 144 fps", 1000.0f / 144}};
    const char* shown = "目標";
    for (const auto& [name, ms] : budgets)
        if (std::fabs(ms - BudgetMs) < 0.01f)
            shown = name;
    if (ImGui::BeginCombo("##budget", shown))
    {
        for (const auto& [name, ms] : budgets)
            if (ImGui::Selectable(name, std::fabs(ms - BudgetMs) < 0.01f))
                BudgetMs = ms;
        ImGui::EndCombo();
    }
    if (m_Selected >= 0)
    {
        ImGui::SameLine();
        if (Design::Button("latest", Icon::Refresh, "最新のフレームに戻る"))
            m_Selected = -1;
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("%d フレーム前を表示中", m_Selected);
    }
    DrawHistory(font * 5.5f);
    static const char* const tabs[] = {"GPU タイムライン", "パス一覧", "メモリ", "回数"};
    Design::Segmented("tabs", m_Tab, tabs, 4);
    if (m_Tab == 0)
        DrawTimeline();
    else if (m_Tab == 1)
        DrawPasses();
    else if (m_Tab == 2)
        DrawMemory();
    else if (ImGui::BeginTable("##counters", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_ScrollY))
    {
        for (const auto& [name, value] : f->Counters)
        {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(name.c_str());
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(value.c_str());
        }
        ImGui::EndTable();
    }
}

void ProfilerView::DrawHistory(float height)
{
    const ImVec2 min = ImGui::GetCursorScreenPos(), size(ImGui::GetContentRegionAvail().x, height), max(min.x + size.x, min.y + size.y);
    ImGui::InvisibleButton("##history", size);
    const bool hovered = ImGui::IsItemHovered();
    ImDrawList* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(min, max, ImGui::GetColorU32(ImGuiCol_FrameBg), 4);
    // 縦軸は予算の 2 倍を基本にし、超えたときだけ広げる（毎フレーム伸び縮みすると読めない）
    float top = BudgetMs * 2;
    for (const auto& f : m_History)
        while (static_cast<float>((std::max)(f.CpuMs, f.GpuMs)) > top && top < 1000)
            top *= 2;
    const float step = size.x / static_cast<float>(kFrames), inner = size.y - 4;
    const auto y = [&](double ms) { return max.y - 2 - static_cast<float>(ms) / top * inner; };
    draw->PushClipRect(min, max, true);
    ImVec2 cpu[kFrames], gpu[kFrames];
    int cpuCount = 0, gpuCount = 0;
    for (size_t age = 0; age < m_History.size(); ++age)
    {
        const ProfilerSnapshot& f = *At(age);
        const float x = max.x - (static_cast<float>(age) + 0.5f) * step;
        cpu[cpuCount++] = ImVec2(x, y(f.CpuMs));
        if (f.GpuValid)
            gpu[gpuCount++] = ImVec2(x, y(f.GpuMs));
    }
    const float line = y(static_cast<double>(BudgetMs));
    draw->AddLine(ImVec2(min.x, line), ImVec2(max.x, line), Design::WithAlpha(Design::kWarning, 0.6f));
    char text[96];
    std::snprintf(text, sizeof(text), "予算 %.1f ms", static_cast<double>(BudgetMs));
    draw->AddText(ImVec2(min.x + 6, line - ImGui::GetFontSize() - 1), Design::WithAlpha(Design::kWarning, 0.9f), text);
    draw->AddPolyline(cpu, cpuCount, kCpu, 0, 1.5f);
    draw->AddPolyline(gpu, gpuCount, kGpu, 0, 1.5f);
    const auto marker = [&](int age, ImU32 color) {
        const float x = max.x - (static_cast<float>(age) + 0.5f) * step;
        draw->AddLine(ImVec2(x, min.y), ImVec2(x, max.y), color);
    };
    if (m_Selected >= 0)
        marker(m_Selected, Design::Accent());
    if (hovered)
    {
        const int age = static_cast<int>((max.x - ImGui::GetIO().MousePos.x) / step);
        if (const ProfilerSnapshot* f = age >= 0 ? At(static_cast<size_t>(age)) : nullptr)
        {
            marker(age, Design::Text(0.35f));
            ImGui::SetTooltip("CPU %.2f ms\nGPU %.2f ms\nクリックでこのフレームを調べる", f->CpuMs, f->GpuMs);
            if (ImGui::IsMouseClicked(ImGuiMouseButton_Left))
                m_Selected = age, Paused = true;
        }
    }
    draw->PopClipRect();
}

void ProfilerView::DrawTimeline()
{
    const ProfilerSnapshot& f = *Current();
    if (f.Events.empty())
    {
        Design::EmptyState(Icon::Clock, "GPU の区間がありません", "計測が無効か、まだ結果が届いていません");
        return;
    }
    double end = 0;
    uint32_t depth = 0;
    for (const auto& e : f.Events)
        end = (std::max)(end, e.StartMs + e.Ms), depth = (std::max)(depth, e.Depth);
    const float font = ImGui::GetFontSize(), row = font * 1.45f;
    ImGui::BeginChild("##timeline", ImVec2(0, 0), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollWithMouse);
    const ImVec2 min = ImGui::GetCursorScreenPos();
    const float width = (std::max)(ImGui::GetContentRegionAvail().x, 50.0f), height = (std::max)(row * static_cast<float>(depth + 2), ImGui::GetContentRegionAvail().y);
    ImGui::InvisibleButton("##area", ImVec2(width, height), ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonMiddle);
    const bool hovered = ImGui::IsItemHovered(), active = ImGui::IsItemActive();
    const float full = static_cast<float>(end) * 1.02f + 0.001f;
    float span = m_ZoomMs > 0 ? (std::min)(m_ZoomMs, full) : full;
    const float mouse = ImGui::GetIO().MousePos.x - min.x;
    if (hovered && ImGui::GetIO().MouseWheel != 0) // カーソルの下の時刻を動かさずに拡大する
    {
        const float at = m_OffsetMs + mouse / width * span;
        span = std::clamp(span * std::pow(0.8f, ImGui::GetIO().MouseWheel), 0.02f, full);
        m_OffsetMs = at - mouse / width * span, m_ZoomMs = span;
    }
    if (active && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 2))
        m_OffsetMs -= ImGui::GetIO().MouseDelta.x / width * span;
    if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
        m_ZoomMs = 0, m_OffsetMs = 0, span = full;
    m_OffsetMs = std::clamp(m_OffsetMs, 0.0f, (std::max)(full - span, 0.0f));
    ImDrawList* draw = ImGui::GetWindowDrawList();
    // 目盛り
    static constexpr float kTicks[] = {0.01f, 0.02f, 0.05f, 0.1f, 0.2f, 0.5f, 1, 2, 5, 10, 20, 50, 100, 200};
    float tick = kTicks[0];
    for (const float candidate : kTicks)
        if (tick = candidate; tick / span * width >= font * 4)
            break;
    for (float t = std::ceil(m_OffsetMs / tick) * tick; t <= m_OffsetMs + span; t += tick)
    {
        const float x = min.x + (t - m_OffsetMs) / span * width;
        draw->AddLine(ImVec2(x, min.y), ImVec2(x, min.y + height), Design::WithAlpha(Design::Text(), 0.08f));
        char text[24];
        std::snprintf(text, sizeof(text), "%.3g ms", static_cast<double>(t));
        draw->AddText(ImVec2(x + 3, min.y), Design::Muted(), text);
    }
    const ProfilerSnapshot::Event* hot = nullptr;
    for (const auto& e : f.Events)
    {
        const float x0 = min.x + (static_cast<float>(e.StartMs) - m_OffsetMs) / span * width, x1 = x0 + static_cast<float>(e.Ms) / span * width;
        if (x1 < min.x || x0 > min.x + width)
            continue;
        const float y0 = min.y + row * static_cast<float>(e.Depth + 1);
        const ImVec2 a((std::max)(x0, min.x), y0 + 1), b((std::min)((std::max)(x1, x0 + 1.5f), min.x + width), y0 + row - 1);
        const bool over = hovered && ImGui::IsMouseHoveringRect(a, b);
        const bool dim = !m_Highlight.empty() && m_Highlight != e.Name;
        draw->AddRectFilled(a, b, Design::WithAlpha(EventColor(e.Name), dim ? 0.3f : 1.0f), 2);
        if (over)
            hot = &e, draw->AddRect(a, b, Design::Text(), 2);
        if (b.x - a.x > font * 2)
        {
            const ImVec4 clip(a.x, a.y, b.x - 3, b.y);
            char text[128];
            std::snprintf(text, sizeof(text), "%s  %.2f", e.Name.c_str(), e.Ms);
            draw->AddText(ImGui::GetFont(), font * 0.92f, ImVec2(a.x + 4, a.y + (row - 2 - font * 0.92f) * 0.5f), IM_COL32(255, 255, 255, dim ? 110 : 240), text, nullptr, 0, &clip);
        }
    }
    if (hot)
    {
        ImGui::SetTooltip("%s\n%.3f ms（GPU 全体の %.1f%%）\n\nホイールで拡大 · ドラッグで移動 · ダブルクリックで全体", hot->Name.c_str(), hot->Ms, f.GpuMs > 0 ? hot->Ms / f.GpuMs * 100 : 0.0);
        if (ImGui::IsMouseReleased(ImGuiMouseButton_Left) && ImGui::GetMouseDragDelta(ImGuiMouseButton_Left).x == 0)
            m_Highlight = m_Highlight == hot->Name ? "" : hot->Name;
    }
    if (f.DroppedEvents)
        draw->AddText(ImVec2(min.x + 4, min.y + height - font * 1.3f), Design::kWarning, (std::to_string(f.DroppedEvents) + " 件の区間は、記録の上限を超えたため表示していません").c_str());
    ImGui::EndChild();
}

void ProfilerView::DrawPasses()
{
    const ProfilerSnapshot& f = *Current();
    Design::Search("filter", m_Filter, sizeof(m_Filter), "パス名で絞り込み", ImGui::GetFontSize() * 18);
    // 直近のフレームの平均も出す。1 フレームだけの値は揺れが大きい
    struct Average
    {
        double Cpu = 0, Gpu = 0;
        int Count = 0;
    };
    std::map<std::string, Average> averages;
    const size_t window = (std::min)(m_History.size(), size_t{60});
    for (size_t age = 0; age < window; ++age)
        for (const auto& p : At(age)->Passes)
        {
            auto& a = averages[p.Name];
            a.Cpu += p.CpuMs, a.Gpu += p.GpuSelfMs, ++a.Count;
        }
    std::vector<const ProfilerSnapshot::Pass*> rows;
    for (const auto& p : f.Passes)
        if (!m_Filter[0] || ImStristr(p.Name.c_str(), nullptr, m_Filter, nullptr))
            rows.push_back(&p);
    const ImGuiTableFlags flags = ImGuiTableFlags_Sortable | ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_Resizable;
    if (!ImGui::BeginTable("##passes", 6, flags))
        return;
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("パス", ImGuiTableColumnFlags_WidthStretch, 2.2f);
    ImGui::TableSetupColumn("GPU（自身）", ImGuiTableColumnFlags_WidthStretch | ImGuiTableColumnFlags_DefaultSort | ImGuiTableColumnFlags_PreferSortDescending, 1.6f);
    ImGui::TableSetupColumn("GPU（子を含む）", ImGuiTableColumnFlags_WidthStretch | ImGuiTableColumnFlags_PreferSortDescending);
    ImGui::TableSetupColumn("CPU", ImGuiTableColumnFlags_WidthStretch | ImGuiTableColumnFlags_PreferSortDescending);
    ImGui::TableSetupColumn("平均 GPU", ImGuiTableColumnFlags_WidthStretch | ImGuiTableColumnFlags_PreferSortDescending);
    ImGui::TableSetupColumn("描画", ImGuiTableColumnFlags_WidthStretch | ImGuiTableColumnFlags_PreferSortDescending, 0.7f);
    ImGui::TableHeadersRow();
    const auto average = [&](const ProfilerSnapshot::Pass& p) {
        const auto& a = averages[p.Name];
        return a.Count ? a.Gpu / a.Count : 0.0;
    };
    if (const auto* sort = ImGui::TableGetSortSpecs(); sort && sort->SpecsCount)
    {
        const auto key = [&](const ProfilerSnapshot::Pass& p) {
            switch (sort->Specs[0].ColumnIndex)
            {
                case 1: return p.GpuSelfMs;
                case 2: return p.GpuMs;
                case 3: return p.CpuMs;
                case 4: return average(p);
                default: return static_cast<double>(p.Draws);
            }
        };
        const bool ascending = sort->Specs[0].SortDirection == ImGuiSortDirection_Ascending, byName = sort->Specs[0].ColumnIndex == 0;
        std::stable_sort(rows.begin(), rows.end(), [&](const auto* a, const auto* b) {
            const bool less = byName ? a->Name < b->Name : key(*a) < key(*b), greater = byName ? b->Name < a->Name : key(*b) < key(*a);
            return ascending ? less : greater;
        });
    }
    double most = 0.001;
    for (const auto* p : rows)
        most = (std::max)(most, p->GpuSelfMs);
    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(rows.size()));
    while (clipper.Step())
        for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i)
        {
            const auto& p = *rows[i];
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::PushID(i);
            if (ImGui::Selectable(p.Name.c_str(), m_Highlight == p.Name, ImGuiSelectableFlags_SpanAllColumns))
                m_Highlight = m_Highlight == p.Name ? "" : p.Name;
            ImGui::PopID();
            ImGui::TableNextColumn();
            const ImVec2 at = ImGui::GetCursorScreenPos();
            const float bar = ImGui::GetContentRegionAvail().x * static_cast<float>(p.GpuSelfMs / most);
            ImGui::GetWindowDrawList()->AddRectFilled(at, ImVec2(at.x + bar, at.y + ImGui::GetTextLineHeight()), Design::WithAlpha(kGpu, 0.28f), 2);
            ImGui::Text("%.3f ms", p.GpuSelfMs);
            ImGui::TableNextColumn();
            ImGui::Text("%.3f", p.GpuMs);
            ImGui::TableNextColumn();
            ImGui::Text("%.3f", p.CpuMs);
            ImGui::TableNextColumn();
            ImGui::TextDisabled("%.3f", average(p));
            ImGui::TableNextColumn();
            ImGui::Text("%llu", static_cast<unsigned long long>(p.Draws));
        }
    ImGui::EndTable();
}

void ProfilerView::DrawMemory()
{
    const ProfilerSnapshot& f = *Current();
    if (!f.MemoryBudget)
    {
        Design::EmptyState(Icon::Panel, "メモリの情報がありません", "この環境では、GPU メモリの使用量を取得できません");
        return;
    }
    const float font = ImGui::GetFontSize(), ratio = static_cast<float>(static_cast<double>(f.MemoryUsed) / static_cast<double>(f.MemoryBudget));
    ImGui::Text("使用 %s / 予算 %s（%.0f%%）", Megabytes(f.MemoryUsed).c_str(), Megabytes(f.MemoryBudget).c_str(), static_cast<double>(ratio) * 100);
    const ImVec2 min = ImGui::GetCursorScreenPos(), size(ImGui::GetContentRegionAvail().x, font * 1.4f);
    ImGui::Dummy(size);
    ImDrawList* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(min, ImVec2(min.x + size.x, min.y + size.y), ImGui::GetColorU32(ImGuiCol_FrameBg), 3);
    float x = min.x;
    uint64_t known = 0;
    for (const auto& part : f.MemoryParts)
    {
        const float w = size.x * static_cast<float>(static_cast<double>(part.Bytes) / static_cast<double>((std::max)(f.MemoryBudget, f.MemoryUsed)));
        draw->AddRectFilled(ImVec2(x, min.y), ImVec2(x + w, min.y + size.y), EventColor(part.Name), 2);
        x += w, known += part.Bytes;
    }
    const float used = min.x + size.x * static_cast<float>(static_cast<double>(f.MemoryUsed) / static_cast<double>((std::max)(f.MemoryBudget, f.MemoryUsed)));
    if (used > x)
        draw->AddRectFilled(ImVec2(x, min.y), ImVec2(used, min.y + size.y), Design::WithAlpha(Design::Text(), 0.22f), 2);
    if (ratio > 0.9f)
    {
        ImGui::PushStyleColor(ImGuiCol_Text, ratio > 1 ? Design::kError : Design::kWarning);
        ImGui::TextWrapped("%s", ratio > 1 ? "予算を超えています。OS がメモリを退避し、大きなカクつきが出ることがあります" : "予算の 90% を超えています");
        ImGui::PopStyleColor();
    }
    if (ImGui::BeginTable("##parts", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp))
    {
        const auto row = [&](const char* name, uint64_t bytes, ImU32 color) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            const ImVec2 p = ImGui::GetCursorScreenPos();
            draw = ImGui::GetWindowDrawList();
            draw->AddRectFilled(ImVec2(p.x, p.y + 3), ImVec2(p.x + font * 0.7f, p.y + font - 1), color, 2);
            ImGui::Indent(font * 1.2f);
            ImGui::TextUnformatted(name);
            ImGui::Unindent(font * 1.2f);
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(Megabytes(bytes).c_str());
        };
        for (const auto& part : f.MemoryParts)
            row(part.Name.c_str(), part.Bytes, EventColor(part.Name));
        if (f.MemoryUsed > known)
            row("その他（内訳を記録していないもの）", f.MemoryUsed - known, Design::WithAlpha(Design::Text(), 0.35f));
        ImGui::EndTable();
    }
}
