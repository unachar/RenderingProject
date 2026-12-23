// Geometry Node Editor のツールバー・値の入力欄・追加メニュー・サイドパネル・スプレッドシート
#include "geometrynodeeditorinternal.h"

using namespace GeometryNodeEditorDetail;

void GeometryNodeEditor::Draw()
{
    RebuildViews();
    DrawToolbar();
    const float font = ImGui::GetFontSize(), total = ImGui::GetContentRegionAvail().y - ImGui::GetFrameHeight();
    const bool sidebar = ShowSidebar && ImGui::GetContentRegionAvail().x > font * 45;
    const ImGuiTableFlags flags = ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_NoPadOuterX | ImGuiTableFlags_NoPadInnerX;
    ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, 0));
    const bool open = ImGui::BeginTable("##layout", sidebar ? 2 : 1, flags, ImVec2(0, (std::max)(total, font * 4)));
    if (open)
    {
        ImGui::TableSetupColumn("canvas", ImGuiTableColumnFlags_WidthStretch);
        if (sidebar)
            ImGui::TableSetupColumn("side", ImGuiTableColumnFlags_WidthFixed, font * 21);
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        const float sheet = ShowSpreadsheet ? (std::min)(font * 16, total * 0.45f) : 0;
        const ImVec2 spacing(ImGui::GetStyle().ItemSpacing.x, Design::Space(1.5f)), cell(Design::Space(1.5f), Design::Space(1));
        DrawCanvas(ImVec2(ImGui::GetContentRegionAvail().x, (std::max)(total - sheet, font * 4)));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, spacing); // 並べるパネルの間だけを詰め、中身は普段の余白に戻す
        ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, cell);
        if (ShowSpreadsheet)
            DrawSpreadsheet(sheet);
        if (sidebar)
        {
            ImGui::TableNextColumn();
            DrawSidebar(total);
        }
        ImGui::PopStyleVar(2);
        ImGui::EndTable();
    }
    ImGui::PopStyleVar(2);
    DrawStatus();
}

void GeometryNodeEditor::DrawToolbar()
{
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(2, 2));
    const auto divider = [] {
        ImGui::SameLine(0, Design::Space(2));
        const ImVec2 p = ImGui::GetCursorScreenPos();
        ImGui::GetWindowDrawList()->AddLine(ImVec2(p.x, p.y + 4), ImVec2(p.x, p.y + ImGui::GetFrameHeight() - 4), Design::Line());
        ImGui::Dummy(ImVec2(1, ImGui::GetFrameHeight()));
        ImGui::SameLine(0, Design::Space(2));
    };
    if (Design::Button("add", Icon::Add, "追加", "ノードを追加  (Shift+A)"))
        OpenAddMenu();
    divider();
    if (Design::Button("undo", Icon::Undo, nullptr, "元に戻す  (Ctrl+Z)", false, CanUndo()))
        Undo();
    ImGui::SameLine();
    if (Design::Button("redo", Icon::Redo, nullptr, "やり直す  (Ctrl+Y)", false, CanRedo()))
        Redo();
    divider();
    if (Design::Button("arrange", Icon::Arrange, nullptr, "自動整列  (L)。2 個以上選んでいれば、その範囲だけ"))
        AutoLayout();
    ImGui::SameLine();
    if (Design::Button("frame", Icon::Comment, nullptr, "選択をフレームで囲む  (Ctrl+J)", false, !m_Selection.empty()))
        FrameSelection();
    ImGui::SameLine();
    if (Design::Button("group", Icon::Graph, nullptr, "選択をグループにまとめる  (Ctrl+G)", false, !m_Selection.empty()))
        GroupSelected();
    ImGui::SameLine();
    if (Design::Button("viewer", Icon::Visible, nullptr, "選択ノードの結果を表示  (V)。何も選ばずに押すと解除", m_ViewerNode != 0))
        ViewSelected();
    divider();
    if (Design::Button("play", Playing ? Icon::Pause : Icon::Play, nullptr, Playing ? "時間を止める" : "時間を進める（Scene Time / Simulation があるグラフ）", Playing))
        Playing = !Playing;
    ImGui::SameLine();
    if (Design::Button("rewind", Icon::Rewind, nullptr, "時刻を 0 に戻す"))
        Time = 0, m_NeedsEvaluation = true, m_Evaluator.ResetSimulation();
    if (m_TimeDependent || Time > 0)
    {
        ImGui::SameLine(0, Design::Space(1));
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("%.2f s", Time);
    }
    divider();
    DrawBreadcrumb();
    if (m_Host.DrawToolbarExtra)
    {
        divider();
        m_Host.DrawToolbarExtra();
    }
    // 右端：表示の切り替え
    ImGui::SameLine();
    const float right = ImGui::GetFrameHeight() * 3 + 6;
    ImGui::SetCursorPosX((std::max)(ImGui::GetCursorPosX(), ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - right));
    if (Design::Button("timing", Icon::Clock, nullptr, "ノードごとの計算時間を表示", ShowTiming))
        ShowTiming = !ShowTiming;
    ImGui::SameLine();
    if (Design::Button("sheet", Icon::Browse, nullptr, "スプレッドシート（要素ごとの値）", ShowSpreadsheet))
        ShowSpreadsheet = !ShowSpreadsheet;
    ImGui::SameLine();
    if (Design::Button("side", Icon::Panel, nullptr, "サイドパネル  (N)", ShowSidebar))
        ShowSidebar = !ShowSidebar;
    ImGui::PopStyleVar();
}

void GeometryNodeEditor::DrawBreadcrumb()
{
    std::vector<std::string> names{m_Document.Root().Name.empty() ? "Geometry Graph" : m_Document.Root().Name};
    for (size_t i = 0; i < m_Trail.size(); ++i)
    {
        const GeoNodes::Graph* g = m_Document.FindGraph(i + 1 < m_Trail.size() ? m_Trail[i + 1].first : m_GraphId);
        names.push_back(g ? g->Name : "?");
    }
    size_t target = m_Trail.size();
    for (size_t i = 0; i < names.size(); ++i)
    {
        ImGui::PushID(static_cast<int>(i));
        if (i)
        {
            ImGui::SameLine(0, 2);
            ImGui::AlignTextToFramePadding();
            ImGui::TextDisabled("›");
            ImGui::SameLine(0, 2);
        }
        ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32_BLACK_TRANS);
        ImGui::PushStyleColor(ImGuiCol_Text, i + 1 == names.size() ? Design::Text() : Design::Muted());
        if (ImGui::Button((names[i] + "##crumb").c_str()))
            target = i;
        ImGui::PopStyleColor(2);
        ImGui::PopID();
    }
    while (m_Trail.size() > target)
        ExitGroup();
}

// ================================================================ 値の入力欄
bool GeometryNodeEditor::EditValue(const char* id, SocketType type, SocketValue& value, float lo, float hi, bool angle, const char* label)
{
    // ドラッグで変更、ダブルクリックで直接入力（ImGui の入力欄なので "*2" や "+=0.5" の式も使える）
    bool changed = false;
    float* v = &value.Number.x;
    const float factor = angle ? kDegrees : 1, range = (hi - lo) * factor;
    const float speed = angle ? 0.5f : (range > 0 && range <= 20 ? range * 0.002f : 0.02f * (std::max)(1.0f, std::fabs(v[0]) * 0.25f));
    char format[128];
    ImGui::PushID(id);
    switch (type)
    {
        case SocketType::Bool: {
            bool on = v[0] > 0;
            if (ImGui::Checkbox(label ? label : "##v", &on))
                v[0] = on ? 1.0f : 0.0f, changed = true;
            break;
        }
        case SocketType::Int: {
            int n = ToInt(v[0]);
            std::snprintf(format, sizeof(format), "%s%s%%d", label ? label : "", label ? "  " : "");
            if (ImGui::DragInt("##v", &n, hi - lo <= 100 ? 0.06f : 0.3f, ToInt(lo), ToInt(hi), format, ImGuiSliderFlags_AlwaysClamp))
                v[0] = static_cast<float>(n), changed = true;
            break;
        }
        case SocketType::Vector: {
            float shown[3] = {v[0] * factor, v[1] * factor, v[2] * factor};
            if (ImGui::DragFloat3("##v", shown, speed, lo * factor, hi * factor, angle ? "%.1f" : "%.3g"))
            {
                for (int k = 0; k < 3; ++k)
                    v[k] = shown[k] / factor;
                changed = true;
            }
            break;
        }
        case SocketType::Color:
            changed = ImGui::ColorEdit4(label ? label : "##v", v, ImGuiColorEditFlags_Float | ImGuiColorEditFlags_AlphaBar | (label ? ImGuiColorEditFlags_NoInputs : 0));
            break;
        case SocketType::String: changed = InputString("##v", label ? label : "", value.Text); break;
        case SocketType::Material:
        case SocketType::Object:
        case SocketType::Collection:
            if (ImGui::BeginCombo("##v", value.Text.empty() ? (label ? label : "なし") : value.Text.c_str(), ImGuiComboFlags_HeightLarge))
            {
                std::vector<std::string> options;
                const auto& source = type == SocketType::Material ? m_Host.Materials : (type == SocketType::Object ? m_Host.Objects : m_Host.Collections);
                if (source)
                    options = source();
                static char filter[96];
                if (ImGui::IsWindowAppearing())
                    filter[0] = '\0';
                Design::Search("filter", filter, sizeof(filter), "絞り込み", ImGui::GetFontSize() * 16, ImGui::IsWindowAppearing());
                if (ImGui::Selectable("なし", value.Text.empty()))
                    value.Text.clear(), changed = true;
                for (const auto& o : options)
                    if (Fuzzy(Lower(filter), Lower(o)) >= 0 && ImGui::Selectable(o.c_str(), o == value.Text))
                        value.Text = o, changed = true;
                if (options.empty())
                    ImGui::TextDisabled("選べる項目がありません");
                ImGui::EndCombo();
            }
            break;
        default: {
            float shown = v[0] * factor;
            std::snprintf(format, sizeof(format), "%s%s%s", label ? label : "", label ? "  " : "", angle ? "%.1f°" : (range > 0 && range <= 2 ? "%.3f" : "%.4g"));
            if (ImGui::DragFloat("##v", &shown, speed, lo * factor, hi * factor, format, ImGuiSliderFlags_AlwaysClamp))
                v[0] = shown / factor, changed = true;
        }
    }
    ImGui::PopID();
    return changed;
}

void GeometryNodeEditor::DrawSocketWidget(NodeData& node, const SocketDecl& decl, float width, bool compact)
{
    const auto it = node.Inputs.find(decl.Id);
    SocketValue value = it != node.Inputs.end() ? it->second : decl.Default;
    ImGui::SetNextItemWidth(width);
    const std::string label = "値の変更: " + decl.Name;
    const bool changed = EditValue(decl.Id.c_str(), decl.Type, value, decl.Min, decl.Max, decl.Angle, compact ? decl.Name.c_str() : nullptr);
    if (changed)
    {
        node.Inputs[decl.Id] = value;
        if (decl.Type == SocketType::Bool || decl.Type == SocketType::Material || decl.Type == SocketType::Object || decl.Type == SocketType::Collection)
            Commit(label.c_str());
        else
            Touch(), m_EditedDuringItem = true;
    }
    if (m_EditedDuringItem && ImGui::IsItemDeactivatedAfterEdit()) // ドラッグ 1 回を 1 つの履歴にまとめる
        m_EditedDuringItem = false, Commit(label.c_str());
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip) && !ImGui::IsItemActive())
    {
        char range[96] = "";
        const float factor = decl.Angle ? kDegrees : 1;
        if (IsNumeric(decl.Type) && decl.Max - decl.Min < 1e6f && decl.Type != SocketType::Bool && decl.Type != SocketType::Color)
            std::snprintf(range, sizeof(range), "\n範囲 %.4g 〜 %.4g", static_cast<double>(decl.Min * factor), static_cast<double>(decl.Max * factor));
        ImGui::SetTooltip("%s（%s%s）%s%s%s\nダブルクリックで直接入力 · 右クリックで既定値", decl.Name.c_str(), TypeName(decl.Type), decl.Use == SocketUse::Field ? "・Field 可" : "",
                          decl.Tip.empty() ? "" : "\n", decl.Tip.c_str(), range);
    }
    if (ImGui::IsItemClicked(ImGuiMouseButton_Right) && node.Inputs.count(decl.Id))
        node.Inputs.erase(decl.Id), Commit(("既定値に戻す: " + decl.Name).c_str());
}

bool GeometryNodeEditor::DrawPropertyWidget(NodeData& node, const PropertyDecl& decl, float width, bool compact)
{
    Property& p = node.Properties[decl.Id];
    bool committed = false, changed = false, rebuild = false;
    const auto finish = [&] { committed |= (m_EditedDuringItem || changed) && ImGui::IsItemDeactivatedAfterEdit(); };
    ImGui::PushID(decl.Id.c_str());
    ImGui::SetNextItemWidth(width);
    switch (decl.What)
    {
        case PropertyDecl::Kind::Enum: {
            const int count = static_cast<int>(decl.Options.size()), current = std::clamp(static_cast<int>(p.Number), 0, count - 1);
            if (ImGui::BeginCombo("##p", decl.Options[current], ImGuiComboFlags_HeightLarge))
            {
                for (int i = 0; i < count; ++i)
                    if (ImGui::Selectable(decl.Options[i], i == current) && i != current)
                        p.Number = i, committed = rebuild = true;
                ImGui::EndCombo();
            }
            break;
        }
        case PropertyDecl::Kind::Bool: {
            bool on = p.Number != 0;
            if (ImGui::Checkbox(compact ? decl.Name.c_str() : "##p", &on))
                p.Number = on, committed = true;
            break;
        }
        case PropertyDecl::Kind::Text: changed = InputString("##p", decl.Name.c_str(), p.Text), finish(); break;
        case PropertyDecl::Kind::Int: {
            int v = static_cast<int>(p.Number);
            changed = ImGui::DragInt("##p", &v, 0.1f, static_cast<int>(decl.Min), static_cast<int>(decl.Max));
            p.Number = v, finish();
            break;
        }
        case PropertyDecl::Kind::Float: {
            float v = static_cast<float>(p.Number);
            if (ImGui::DragFloat("##p", &v, 0.01f, decl.Min, decl.Max))
                p.Number = v, changed = true;
            finish();
            break;
        }
        case PropertyDecl::Kind::Curve: {
            const float w = width > 0 ? width : ImGui::GetContentRegionAvail().x, h = compact ? kCurveHeight * m_Zoom : w * 0.62f;
            const ImVec2 min = ImGui::GetCursorScreenPos(), max(min.x + w, min.y + h), m = ImGui::GetIO().MousePos;
            ImGui::InvisibleButton("##p", ImVec2(w, h));
            DrawCurvePreview(ImGui::GetWindowDrawList(), min, max, p.Points, true);
            ImGui::SetItemTooltip("クリックで点を追加 · ドラッグで移動 · 右クリックで削除");
            static int s_Point = -1;
            const float x = std::clamp((m.x - min.x) / w, 0.0f, 1.0f), y = std::clamp((max.y - m.y) / h, 0.0f, 1.0f);
            const auto nearest = [&] {
                int best = -1;
                float distance = 100;
                for (size_t i = 0; i + 1 < p.Points.size(); i += 2)
                    if (const float d = ImLengthSqr(ImVec2((p.Points[i] - x) * w, (p.Points[i + 1] - y) * h)); d < distance)
                        distance = d, best = static_cast<int>(i);
                return best;
            };
            if (ImGui::IsItemActivated() && (s_Point = nearest()) < 0)
                p.Points.insert(p.Points.end(), {x, y}), s_Point = static_cast<int>(p.Points.size()) - 2, changed = true;
            if (ImGui::IsItemActive() && s_Point >= 0 && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 1))
                p.Points[s_Point] = x, p.Points[s_Point + 1] = y, changed = true;
            if (ImGui::IsItemClicked(ImGuiMouseButton_Right) && p.Points.size() > 4)
                if (const int i = nearest(); i >= 0)
                    p.Points.erase(p.Points.begin() + i, p.Points.begin() + i + 2), committed = true;
            if (ImGui::IsItemDeactivated() && s_Point >= 0)
                s_Point = -1, committed = true;
            break;
        }
        case PropertyDecl::Kind::Ramp: {
            const float w = width > 0 ? width : ImGui::GetContentRegionAvail().x, h = compact ? (kWidget - 2) * m_Zoom : ImGui::GetFrameHeight();
            const ImVec2 min = ImGui::GetCursorScreenPos(), max(min.x + w, min.y + h);
            if (ImGui::InvisibleButton("##p", ImVec2(w, h)) && !compact)
                p.Points.insert(p.Points.end(), {std::clamp((ImGui::GetIO().MousePos.x - min.x) / w, 0.0f, 1.0f), 0.5f, 0.5f, 0.5f, 1}), committed = true;
            DrawRampPreview(ImGui::GetWindowDrawList(), min, max, p.Points, static_cast<int>(node.Number("mode")));
            ImGui::SetItemTooltip("%s", compact ? "色の編集はサイドパネルで行います" : "クリックで色を追加");
            for (size_t i = 0; !compact && i + 4 < p.Points.size(); i += 5)
            {
                ImGui::PushID(static_cast<int>(i));
                ImGui::SetNextItemWidth(ImGui::GetFontSize() * 5);
                changed |= ImGui::DragFloat("##t", &p.Points[i], 0.004f, 0, 1, "%.3f"), finish();
                ImGui::SameLine();
                ImGui::SetNextItemWidth(-ImGui::GetFrameHeight() - 6);
                changed |= ImGui::ColorEdit3("##c", &p.Points[i + 1], ImGuiColorEditFlags_Float), finish();
                ImGui::SameLine();
                if (Design::Button("x", Icon::Remove, nullptr, "この色を外す", false, p.Points.size() > 10))
                    p.Points.erase(p.Points.begin() + static_cast<std::ptrdiff_t>(i), p.Points.begin() + static_cast<std::ptrdiff_t>(i) + 5), committed = true;
                ImGui::PopID();
            }
            break;
        }
    }
    ImGui::PopID();
    if (rebuild) // 型が変わって合わなくなった線は外す
        for (const auto& message : m_Document.Sanitize())
            Notify(message, true);
    if (committed)
        m_EditedDuringItem = false, Commit(("設定の変更: " + decl.Name).c_str());
    else if (changed)
        Touch(), m_EditedDuringItem = true;
    return committed;
}

// ================================================================ ノードの追加
void GeometryNodeEditor::DrawAddPopup()
{
    if (m_OpenAdd)
    {
        m_OpenAdd = false, m_AddSearch[0] = '\0', m_AddIndex = 0;
        ImGui::OpenPopup("##add");
        ImGui::SetNextWindowPos(ImVec2(m_AddPosition.x + 4, m_AddPosition.y - 10));
    }
    const float font = ImGui::GetFontSize();
    ImGui::SetNextWindowSize(ImVec2(font * 27, font * 27));
    if (!ImGui::BeginPopup("##add"))
        return;
    const auto& library = NodeLibrary::Get();
    SocketType linkType = SocketType::Any;
    if (m_AddLink)
    {
        if (const auto view = m_Views.find(m_AddLink.Node); view != m_Views.end())
            for (const auto& s : m_AddLink.Output ? view->second.Outputs : view->second.Inputs)
                if (s.Decl.Id == m_AddLink.Socket)
                    linkType = s.Decl.Type;
        ImGui::TextDisabled("%s", m_AddLink.Output ? "この出力を受け取れるノード" : "この入力へつなげるノード");
        ImGui::SameLine();
        Design::Badge(TypeName(linkType), SocketColor(linkType));
    }
    if (Design::Search("search", m_AddSearch, sizeof(m_AddSearch), "名前・機能で検索（例: 岩、scatter、削る）", -FLT_MIN, ImGui::IsWindowAppearing()))
        m_AddIndex = 0;

    struct Entry
    {
        std::string Type, Name, Category;
        const NodeDesc* Desc;
        int Score;
    };
    std::vector<Entry> entries;
    // 線から開いたときは、つなげるノードだけを、型がぴったり合うものから並べる
    const auto fit = [&](const NodeDesc& d) {
        if (!m_AddLink)
            return 0;
        int best = d.Type == "reroute" || ((d.Type == "repeat_output" || d.Type == "simulation_output") && IsGeometry(linkType)) ? 5 : -1;
        for (const auto& s : m_AddLink.Output ? d.Sockets.Inputs : d.Sockets.Outputs)
        {
            const LinkStatus status = m_AddLink.Output ? CompareTypes(linkType, s.Type) : CompareTypes(s.Type, linkType);
            if (IsAllowed(status))
                best = (std::max)(best, status == LinkStatus::Converts ? 0 : (s.Type == linkType ? 80 : 40));
        }
        return best;
    };
    const std::string query = Lower(m_AddSearch);
    for (const auto& d : library.All())
    {
        const bool io = d.Type == "group_input" || d.Type == "group_output";
        if (d.Type == "group" || d.Type == "repeat_input" || d.Type == "simulation_input" || (io && m_AddLink))
            continue;
        const int f = fit(d), s = NodeScore(query, d);
        if (f < 0 || s < 0)
            continue;
        const std::string name = d.Type == "repeat_output" ? "Repeat Zone" : (d.Type == "simulation_output" ? "Simulation Zone" : d.Name);
        entries.push_back({d.Type, name, d.Category, &d, s * 4 + f + (Favorites.count(d.Type) ? 60 : 0)});
    }
    for (const auto& g : m_Document.Graphs)
        if (&g != &m_Document.Root() && !m_AddLink && !m_Document.GroupContains(g.Id, m_GraphId) && Fuzzy(query, Lower(g.Name + " group グループ")) >= 0)
            entries.push_back({"group:" + g.Id, g.Name, "Group", library.Find("group"), 10});

    std::string chosen;
    const NodeDesc* described = nullptr;
    std::vector<const Entry*> visible;
    const bool down = ImGui::IsKeyPressed(ImGuiKey_DownArrow), up = ImGui::IsKeyPressed(ImGuiKey_UpArrow);
    const auto item = [&](const Entry& e) {
        const int row = static_cast<int>(visible.size());
        visible.push_back(&e);
        ImGui::PushID(row);
        const bool current = row == m_AddIndex;
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const float h = ImGui::GetFrameHeight() * 0.92f;
        const bool pressed = ImGui::Selectable("##item", current, 0, ImVec2(0, h));
        const bool hovered = ImGui::IsItemHovered();
        const ImGuiIO& io = ImGui::GetIO();
        if (hovered && (io.MouseDelta.x != 0 || io.MouseDelta.y != 0))
            m_AddIndex = row;
        if (current)
        {
            described = e.Desc;
            if (down || up)
                ImGui::SetScrollHereY();
        }
        ImDrawList* draw = ImGui::GetWindowDrawList();
        const float right = ImGui::GetItemRectMax().x, y = p.y + (h - font) * 0.5f;
        draw->AddRectFilled(ImVec2(p.x, p.y + 3), ImVec2(p.x + 3, p.y + h - 3), Design::Mix(CategoryColor(e.Category), IM_COL32_WHITE, 0.2f), 1);
        draw->AddText(ImVec2(p.x + 10, y), Design::Text(), e.Name.c_str());
        draw->AddText(ImVec2(right - ImGui::CalcTextSize(e.Category.c_str()).x - font * 1.8f, y), Design::Muted(), e.Category.c_str());
        // 星でお気に入り
        const bool favorite = Favorites.count(e.Type) != 0;
        const ImVec2 star(right - font * 1.3f, y);
        const bool overStar = hovered && io.MousePos.x >= star.x - 3;
        if (favorite || hovered || current)
            VectorIcons::Draw(draw, star, font, Icon::Star, favorite ? Design::kWarning : Design::WithAlpha(Design::Muted(), overStar ? 1.0f : 0.5f));
        if (pressed && overStar)
        {
            if (!Favorites.erase(e.Type))
                Favorites.insert(e.Type);
        }
        else if (pressed)
            chosen = e.Type;
        ImGui::PopID();
    };
    ImGui::BeginChild("##list", ImVec2(0, -ImGui::GetTextLineHeightWithSpacing() * 3.2f));
    if (!query.empty() || m_AddLink)
    {
        std::stable_sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) { return a.Score > b.Score; });
        for (const auto& e : entries)
            item(e);
        if (entries.empty())
            Design::EmptyState(Icon::Search, "見つかりません", m_AddLink ? "このソケットにつなげるノードの中から探しています" : "別の言葉で試してください。日本語・英語のどちらでも探せます");
    }
    else
    {
        const auto section = [&](const char* title, const auto& types) {
            bool any = false;
            for (const auto& type : types)
                for (const auto& e : entries)
                    if (e.Type == type)
                    {
                        if (!any)
                            ImGui::TextDisabled("%s", title);
                        any = true;
                        item(e);
                    }
        };
        section("お気に入り", std::set<std::string>(Favorites)); // 一覧の途中で星を外せるよう、写しを使う
        section("最近使ったノード", Recent);
        for (const auto& category : library.Categories())
        {
            std::vector<const Entry*> members;
            for (const auto& e : entries)
                if (e.Category == category)
                    members.push_back(&e);
            if (members.empty())
                continue;
            ImGui::PushStyleColor(ImGuiCol_Text, Design::Muted());
            const bool open = ImGui::TreeNodeEx(category.c_str(), ImGuiTreeNodeFlags_SpanAvailWidth | ImGuiTreeNodeFlags_NoTreePushOnOpen);
            ImGui::PopStyleColor();
            if (open)
                for (const Entry* e : members)
                    item(*e);
        }
    }
    ImGui::EndChild();
    ImGui::Separator();
    if (described)
    {
        ImGui::PushTextWrapPos(0);
        ImGui::TextUnformatted(described->Description.c_str());
        ImGui::PopTextWrapPos();
    }
    else
        ImGui::TextDisabled("↑ ↓ で選び、Enter で追加");
    if (!visible.empty())
    {
        const int rows = static_cast<int>(visible.size());
        m_AddIndex = (m_AddIndex + (down ? 1 : 0) + (up ? rows - 1 : 0)) % rows;
        if (chosen.empty() && ImGui::IsKeyPressed(ImGuiKey_Enter))
            chosen = visible[m_AddIndex]->Type;
    }
    if (!chosen.empty())
    {
        ImGui::CloseCurrentPopup();
        if (const int id = AddNode(chosen, ImVec2(m_AddPosition.x, m_AddPosition.y - (m_AddLink ? 30 * m_Zoom : 0))))
        {
            ConnectNew(id);
            Commit("ノードの追加");
        }
        m_AddLink = {};
    }
    ImGui::EndPopup();
}

void GeometryNodeEditor::DrawContextMenu()
{
    if (!ImGui::BeginPopup("##context"))
        return;
    const auto item = [](Icon icon, const char* label, const char* shortcut, bool enabled = true) {
        const float size = ImGui::GetFontSize();
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const bool pressed = ImGui::MenuItem((std::string("      ") + label).c_str(), shortcut, false, enabled);
        VectorIcons::Draw(ImGui::GetWindowDrawList(), p, size, icon, enabled ? Design::Text(0.85f) : Design::Muted());
        return pressed;
    };
    const NodeData* n = Graph().Find(m_ContextNode);
    if (m_ContextNode && n)
    {
        const bool group = n->Type == "group", muted = n->Muted, collapsed = n->Collapsed, framed = n->Parent != 0;
        if (group && item(Icon::Open, "グループの中を編集", "Tab")) EnterGroup();
        if (group && item(Icon::Unlink, "グループを解除", "Ctrl+Shift+G")) UngroupSelected();
        if (item(Icon::Visible, "結果を表示（Viewer）", "V")) ViewSelected();
        ImGui::Separator();
        if (item(Icon::Hidden, muted ? "ミュートを解除" : "ミュート（素通し）", "M")) ToggleMute();
        if (item(Icon::Panel, collapsed ? "展開" : "折りたたむ", "H")) ToggleCollapse();
        ImGui::Separator();
        if (item(Icon::Copy, "コピー", "Ctrl+C")) CopySelected();
        if (item(Icon::Duplicate, "複製", "Shift+D")) Duplicate();
        if (item(Icon::Comment, "フレームで囲む", "Ctrl+J")) FrameSelection();
        if (framed && item(Icon::Unlink, "フレームから外す", nullptr))
        {
            for (int id : m_Selection)
                if (NodeData* m = Graph().Find(id))
                    m->Parent = 0;
            Commit("フレームから外す", false);
        }
        if (item(Icon::Graph, "グループにまとめる", "Ctrl+G")) GroupSelected();
        ImGui::Separator();
        if (item(Icon::Remove, "つないだまま削除", "Ctrl+Delete")) DeleteSelected(true);
        if (item(Icon::Delete, "削除", "Delete")) DeleteSelected(false);
    }
    else if (m_ContextLink)
    {
        if (item(Icon::Reroute, "中継点を追加", nullptr))
        {
            const int id = m_Document.AddNode(Graph().Id, "reroute", ToCanvas(m_AddPosition));
            InsertOnLink(id, m_ContextLink);
            Select(id);
            Commit("中継点の追加");
        }
        if (item(Icon::Unlink, "線を切る", nullptr))
        {
            m_Document.RemoveLink(Graph().Id, m_ContextLink);
            Commit("線の切断");
        }
    }
    else
    {
        if (item(Icon::Add, "ノードを追加", "Shift+A")) m_OpenAdd = true, m_AddLink = {};
        if (item(Icon::Paste, "貼り付け", "Ctrl+V", !m_Clipboard.Nodes.empty())) PasteClipboard();
        ImGui::Separator();
        if (item(Icon::Search, "全体を表示", "Home")) Focus(false);
        if (item(Icon::Arrange, "自動整列", "L")) AutoLayout();
        ImGui::MenuItem("      格子に合わせて動かす", nullptr, &SnapToGrid);
        ImGui::MenuItem("      ミニマップ", nullptr, &ShowMinimap);
        if (!m_Trail.empty() && item(Icon::ArrowUp, "グループから出る", "Tab")) ExitGroup();
    }
    ImGui::EndPopup();
}

// ================================================================ サイドパネル
void GeometryNodeEditor::DrawSidebar(float height)
{
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(Design::Space(2), Design::Space(2)));
    ImGui::BeginChild("##sidebar", ImVec2(0, height), ImGuiChildFlags_AlwaysUseWindowPadding);
    ImGui::PopStyleVar();
    static const char* const tabs[] = {"ノード", "グラフ", "履歴"};
    Design::Segmented("tabs", m_SidebarTab, tabs, 3);
    ImGui::Dummy(ImVec2(0, 2));
    if (m_SidebarTab == 0)
    {
        NodeData* n = Graph().Find(m_Active);
        if (n && m_Views.count(n->Id))
            DrawNodePanel(*n);
        else
            Design::EmptyState(Icon::Node, "ノードが選ばれていません", "ノードをクリックすると、設定と計算結果をここで確認できます");
    }
    else if (m_SidebarTab == 1)
        DrawGraphPanel();
    else
        for (size_t i = m_Snapshots.size(); i-- > 0;)
        {
            ImGui::PushID(static_cast<int>(i));
            ImGui::PushStyleColor(ImGuiCol_Text, i > m_History ? Design::Muted() : Design::Text());
            if (ImGui::Selectable(m_Snapshots[i].Label.c_str(), i == m_History) && i != m_History)
            {
                m_History = i, m_Document = *m_Snapshots[i].Doc, m_Revision = m_Snapshots[i].Revision;
                m_NeedsEvaluation = true, m_ViewRevision = 0;
            }
            ImGui::PopStyleColor();
            ImGui::PopID();
        }
    ImGui::EndChild();
}

void GeometryNodeEditor::DrawNodePanel(NodeData& n)
{
    RebuildViews();
    const NodeView view = m_Views[n.Id];
    const NodeReport* report = m_Result ? m_Result->Report(Path64(), n.Id) : nullptr;
    const uint64_t revision = m_Revision; // 途中で文書が変わったら、残りは次のフレームで描く
    ImGui::PushID(n.Id);
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (InputString("##label", view.Desc->Name.c_str(), n.Label))
        Touch(false), m_EditedDuringItem = true;
    if (m_EditedDuringItem && ImGui::IsItemDeactivatedAfterEdit())
        m_EditedDuringItem = false, Commit("名前の変更", false);
    Design::Badge(view.Desc->Category.c_str(), Design::Mix(view.Color, IM_COL32_WHITE, 0.35f));
    if (view.Desc->GpuCapable)
    {
        ImGui::SameLine();
        Design::Badge("GPU 対応", Design::kSuccess);
    }
    ImGui::PushTextWrapPos(0);
    ImGui::TextDisabled("%s", view.Desc->Description.c_str());
    if (report)
        for (const auto& m : report->Messages)
        {
            ImGui::PushStyleColor(ImGuiCol_Text, m.What == Message::Level::Error ? Design::kError : (m.What == Message::Level::Warning ? Design::kWarning : Design::kInfo));
            ImGui::TextUnformatted(m.Text.c_str());
            ImGui::PopStyleColor();
        }
    ImGui::PopTextWrapPos();

    if (!view.Desc->Properties.empty() && Design::Section("設定"))
        for (const auto& p : view.Desc->Properties)
        {
            if (p.What == PropertyDecl::Kind::Curve || p.What == PropertyDecl::Kind::Ramp)
                ImGui::TextUnformatted(p.Name.c_str());
            else
                Design::PropertyLabel(p.Name.c_str());
            if (DrawPropertyWidget(n, p, -FLT_MIN, false))
                break;
        }
    const bool hasValues = std::any_of(view.Inputs.begin(), view.Inputs.end(), [](const SocketView& s) { return !IsGeometry(s.Decl.Type); });
    if (hasValues && revision == m_Revision && Design::Section("入力"))
        for (const auto& s : view.Inputs)
        {
            if (IsGeometry(s.Decl.Type) || revision != m_Revision)
                continue;
            const bool changed = !s.Linked && n.Inputs.count(s.Decl.Id) != 0;
            Design::PropertyLabel((s.Decl.Name + (changed ? " •" : "")).c_str(), s.Decl.Tip.empty() ? nullptr : s.Decl.Tip.c_str()); // 既定値から変えた項目に印
            if (!s.Linked && !s.Decl.Implicit)
            {
                DrawSocketWidget(n, s.Decl, -FLT_MIN, false);
                continue;
            }
            ImGui::AlignTextToFramePadding();
            const LinkData* l = Graph().InputLink(n.Id, s.Decl.Id);
            const NodeData* from = l ? Graph().Find(l->FromNode) : nullptr;
            const NodeDesc* source = from ? NodeLibrary::Get().Find(from->Type) : nullptr;
            ImGui::PushID(s.Decl.Id.c_str());
            if (!source)
                ImGui::TextDisabled("%s", s.Decl.Implicit ? s.Decl.Implicit : "");
            else if (ImGui::Selectable(("← " + (from->Label.empty() ? source->Name : from->Label)).c_str())) // つなぎ元へ移動
                Select(from->Id), Focus(true);
            ImGui::PopID();
        }
    if (revision == m_Revision && n.Pair && n.Type.ends_with("_output") && Design::Section("ゾーンの状態"))
        DrawInterfaceList("items", n.Items, false);
    if (report && report->HasGeometry && Design::Section("結果"))
    {
        const auto line = [](const char* label, const std::string& value) {
            Design::PropertyLabel(label);
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(value.c_str());
        };
        const auto& s = report->Stats;
        if (s.Vertices)
            line("頂点", FormatCount(s.Vertices)), line("面 / 三角形", FormatCount(s.Faces) + " / " + FormatCount(s.Triangles));
        if (s.Points)
            line("点", FormatCount(s.Points));
        if (s.Splines)
            line("線 / 点", FormatCount(s.Splines) + " / " + FormatCount(s.CurvePoints));
        if (s.Instances)
            line("インスタンス", FormatCount(s.Instances)), line("展開後の三角形", FormatCount(s.RealizedTriangles));
        if (s.Voxels)
            line("ボクセル", FormatCount(s.Voxels));
        if (s.HasSdf)
            line("SDF", "あり");
        line("メモリ", FormatBytes(report->Bytes));
        line("計算", report->Cached ? "キャッシュを再利用" : FormatTime(report->Milliseconds));
    }
    ImGui::PopID();
}

void GeometryNodeEditor::DrawInterfaceList(const char* id, std::vector<InterfaceSocket>& list, bool values)
{
    static const SocketType types[] = {SocketType::Geometry, SocketType::Float, SocketType::Int, SocketType::Bool, SocketType::Vector, SocketType::Color,
                                       SocketType::Material, SocketType::Instances, SocketType::Curve, SocketType::Sdf, SocketType::Volume};
    int remove = -1, up = -1;
    bool commit = false;
    ImGui::PushID(id);
    for (size_t i = 0; i < list.size(); ++i)
    {
        InterfaceSocket& s = list[i];
        const float h = ImGui::GetFrameHeight();
        const ImVec2 p = ImGui::GetCursorScreenPos();
        SocketView dot;
        dot.Decl.Type = s.Type, dot.Output = true;
        ImGui::PushID(static_cast<int>(i));
        ImGui::Dummy(ImVec2(h * 0.6f, h));
        DrawSocketShape(ImGui::GetWindowDrawList(), ImVec2(p.x + h * 0.3f, p.y + h * 0.5f), h * 0.2f, dot, false);
        ImGui::SameLine(0, 2);
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - h * 2 - ImGui::GetFontSize() * 6 - 12);
        if (InputString("##name", "名前", s.Name))
            Touch(false), m_EditedDuringItem = true;
        commit |= m_EditedDuringItem && ImGui::IsItemDeactivatedAfterEdit();
        ImGui::SameLine(0, 4);
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 6);
        if (ImGui::BeginCombo("##type", TypeName(s.Type)))
        {
            for (const SocketType t : types)
                if (ImGui::Selectable(TypeName(t), t == s.Type) && t != s.Type)
                    s.Type = t, commit = true;
            ImGui::EndCombo();
        }
        ImGui::SameLine(0, 2);
        if (Design::Button("up", Icon::ArrowUp, nullptr, "上へ", false, i > 0))
            up = static_cast<int>(i);
        ImGui::SameLine(0, 0);
        if (Design::Button("remove", Icon::Remove, nullptr, "この項目を外す"))
            remove = static_cast<int>(i);
        if (values && IsNumeric(s.Type))
        {
            ImGui::Indent(h * 0.7f);
            ImGui::SetNextItemWidth(-FLT_MIN);
            const bool ranged = s.Min < s.Max;
            if (EditValue("default", s.Type, s.Default, ranged ? s.Min : -1e6f, ranged ? s.Max : 1e6f, false, nullptr))
                Touch(), m_EditedDuringItem = true, commit |= s.Type == SocketType::Bool;
            commit |= m_EditedDuringItem && ImGui::IsItemDeactivatedAfterEdit();
            ImGui::Unindent(h * 0.7f);
        }
        ImGui::PopID();
    }
    if (up > 0)
        std::swap(list[up], list[up - 1]), commit = true;
    if (remove >= 0)
        list.erase(list.begin() + remove), commit = true;
    if (Design::Button("add", Icon::Add, "項目を追加"))
    {
        int serial = 1;
        const auto taken = [&](const std::string& name) { return std::any_of(list.begin(), list.end(), [&](const InterfaceSocket& s) { return s.Id == name; }); };
        while (taken("value" + std::to_string(serial)))
            ++serial;
        list.push_back({"value" + std::to_string(serial), "Value", SocketType::Float, {{1, 1, 1, 1}, ""}, 0, 10});
        commit = true;
    }
    ImGui::PopID();
    if (commit)
    {
        m_EditedDuringItem = false;
        for (const auto& message : m_Document.Sanitize())
            Notify(message, true);
        Commit("入出力の変更");
    }
}

void GeometryNodeEditor::DrawGraphPanel()
{
    auto& g = Graph();
    const uint64_t revision = m_Revision;
    Design::PropertyLabel("名前");
    if (InputString("##graphname", "Geometry Graph", g.Name))
        Touch(false), m_EditedDuringItem = true;
    if (m_EditedDuringItem && ImGui::IsItemDeactivatedAfterEdit())
        m_EditedDuringItem = false, Commit("グラフ名の変更", false);
    if (Design::Section(m_Trail.empty() ? "公開パラメーター" : "グループの入力"))
    {
        if (m_Trail.empty())
        {
            ImGui::PushTextWrapPos(0);
            ImGui::TextDisabled("オブジェクトごとに変えられる値です。Group Input ノードから使います");
            ImGui::PopTextWrapPos();
        }
        DrawInterfaceList("inputs", g.Inputs, true);
    }
    if (revision == m_Revision && Design::Section("出力", false))
        DrawInterfaceList("outputs", g.Outputs, false);
    if (m_Host.BakeToScene && m_Result && Design::Section("書き出し"))
    {
        ImGui::PushTextWrapPos(0);
        ImGui::TextDisabled("現在の結果を、グラフとは独立した通常のオブジェクトとしてシーンに置きます");
        ImGui::PopTextWrapPos();
        if (Design::Button("bake", Icon::Mesh, "シーンにベイク", nullptr, false, !m_Result->HasError))
            m_Host.BakeToScene(Graph().Name);
    }
}

// ================================================================ スプレッドシート
void GeometryNodeEditor::DrawSpreadsheet(float height)
{
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(Design::Space(1.5f), Design::Space(1.5f)));
    ImGui::BeginChild("##sheet", ImVec2(0, height), ImGuiChildFlags_AlwaysUseWindowPadding);
    ImGui::PopStyleVar();
    static const char* const sources[] = {"選択ノード", "Viewer", "最終結果"};
    Design::Segmented("source", m_SheetSource, sources, 3);
    const GeometrySet* geometry = nullptr;
    if (m_Result && m_SheetSource == 0)
    {
        if (const NodeReport* r = m_Result->Report(Path64(), m_Active))
            for (const auto& [name, v] : r->Outputs)
                if (v.Geometry && IsGeometry(v.Type) && !geometry)
                    geometry = v.Geometry.get();
    }
    else if (m_Result && (m_SheetSource == 2 || m_Result->HasViewer))
        geometry = m_SheetSource == 1 ? &m_Result->Viewer : &m_Result->Geometry;
    if (!geometry || geometry->Empty())
    {
        Design::EmptyState(Icon::Browse, "表示する値がありません",
                           m_SheetSource == 0 ? "形状を出力するノードを選んでください" : (m_SheetSource == 1 ? "ノードを選んで V を押すと、その結果を Viewer に送ります" : "グラフの結果が空です"));
        ImGui::EndChild();
        return;
    }
    struct Table
    {
        const char* Name;
        FieldContext Context;
        const AttributeSet* Attributes;
    };
    std::vector<Table> tables;
    if (geometry->MeshData)
    {
        const Mesh& m = *geometry->MeshData;
        tables.push_back({"頂点", FieldContext::On(m, Domain::Point), &m.Attributes});
        tables.push_back({"辺", FieldContext::On(m, Domain::Edge), &m.Attributes});
        tables.push_back({"面", FieldContext::On(m, Domain::Face), &m.Attributes});
        tables.push_back({"面の角", FieldContext::On(m, Domain::Corner), &m.Attributes});
    }
    if (geometry->Points)
        tables.push_back({"点", FieldContext::On(*geometry->Points), &geometry->Points->Attributes});
    if (geometry->CurveData)
    {
        tables.push_back({"線の点", FieldContext::On(*geometry->CurveData, Domain::Point), &geometry->CurveData->Attributes});
        tables.push_back({"線", FieldContext::On(*geometry->CurveData, Domain::Spline), &geometry->CurveData->Attributes});
    }
    if (geometry->InstanceData)
        tables.push_back({"インスタンス", FieldContext::On(*geometry->InstanceData), &geometry->InstanceData->Attributes});
    if (tables.empty())
    {
        if (geometry->VolumeData)
            ImGui::TextDisabled("ボリューム %d × %d × %d", geometry->VolumeData->Nx, geometry->VolumeData->Ny, geometry->VolumeData->Nz);
        else
            ImGui::TextDisabled("SDF は式なので、要素の一覧はありません");
        ImGui::EndChild();
        return;
    }
    std::vector<std::string> labels;
    std::vector<const char*> names;
    for (const auto& t : tables)
        labels.push_back(std::string(t.Name) + "  " + FormatCount(t.Context.Size()));
    for (const auto& l : labels)
        names.push_back(l.c_str());
    m_SheetTable = std::clamp(m_SheetTable, 0, static_cast<int>(tables.size()) - 1);
    ImGui::SameLine(0, Design::Space(3));
    Design::Segmented("table", m_SheetTable, names.data(), static_cast<int>(names.size()));

    const Table& table = tables[m_SheetTable];
    std::vector<const Attribute*> columns;
    for (const auto& a : table.Attributes->All())
        if (a.On == table.Context.On() && a.Name[0] != '.')
            columns.push_back(&a);
    // 頂点以外の位置は平均の計算が要る。表示のたびに計算しないよう、対象が変わるまで取っておく
    static const void* s_For = nullptr;
    static int s_Table = -1;
    static std::shared_ptr<const EvalResult> s_Keep;
    static std::vector<Float3> s_Positions;
    const bool direct = table.Context.On() == Domain::Point;
    if (!direct && (s_For != geometry || s_Table != m_SheetTable || s_Keep != m_Result))
        s_For = geometry, s_Table = m_SheetTable, s_Keep = m_Result, s_Positions = table.Context.Positions();
    const std::vector<Float3>& positions = direct ? table.Context.Positions() : s_Positions;
    const ImGuiTableFlags flags = ImGuiTableFlags_ScrollX | ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_Resizable | ImGuiTableFlags_SizingFixedFit;
    if (ImGui::BeginTable("##values", static_cast<int>(columns.size()) + 2, flags))
    {
        ImGui::TableSetupScrollFreeze(1, 1);
        ImGui::TableSetupColumn("#");
        ImGui::TableSetupColumn("position");
        for (const auto* a : columns)
            ImGui::TableSetupColumn(a->Name.c_str());
        ImGui::TableHeadersRow();
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>((std::min)(table.Context.Size(), size_t{0x7ffffff0})));
        while (clipper.Step())
            for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i)
            {
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::TextDisabled("%d", i);
                ImGui::TableNextColumn();
                const auto d = [](float v) { return static_cast<double>(v); };
                if (static_cast<size_t>(i) < positions.size())
                    ImGui::Text("%8.3f %8.3f %8.3f", d(positions[i].x), d(positions[i].y), d(positions[i].z));
                for (const auto* a : columns)
                {
                    ImGui::TableNextColumn();
                    std::visit(
                        [&](const auto& v) {
                            using T = std::decay_t<decltype(v[0])>;
                            if constexpr (std::is_same_v<T, Float3>)
                                ImGui::Text("%7.3f %7.3f %7.3f", d(v[i].x), d(v[i].y), d(v[i].z));
                            else if constexpr (std::is_same_v<T, Float4>)
                            {
                                const float side = ImGui::GetTextLineHeight();
                                ImGui::ColorButton("##c", ImVec4(v[i].x, v[i].y, v[i].z, 1), ImGuiColorEditFlags_NoTooltip, ImVec2(side, side));
                                ImGui::SameLine();
                                ImGui::Text("%.2f %.2f %.2f %.2f", d(v[i].x), d(v[i].y), d(v[i].z), d(v[i].w));
                            }
                            else if constexpr (std::is_same_v<T, uint8_t>)
                                ImGui::TextUnformatted(v[i] ? "true" : "false");
                            else if constexpr (std::is_same_v<T, int32_t>)
                                ImGui::Text("%d", v[i]);
                            else
                                ImGui::Text("%.4f", d(v[i]));
                        },
                        *a->Data);
                }
            }
        ImGui::EndTable();
    }
    ImGui::EndChild();
}

void GeometryNodeEditor::DrawStatus()
{
    const float h = ImGui::GetFrameHeight(), width = ImGui::GetContentRegionAvail().x;
    const ImVec2 min = ImGui::GetCursorScreenPos(), max(min.x + width, min.y + h);
    ImDrawList* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(min, max, Design::Surface(1));
    draw->PushClipRect(min, max, true);
    const float y = min.y + (h - ImGui::GetFontSize()) * 0.5f;
    float x = min.x + Design::Space(2);
    const auto text = [&](const std::string& s, ImU32 color) {
        draw->AddText(ImVec2(x, y), color, s.c_str());
        x += ImGui::CalcTextSize(s.c_str()).x + Design::Space(4);
    };
    if (ImGui::GetTime() < m_NoticeUntil)
        text(m_Notice, m_NoticeError ? Design::kError : Design::Text());
    else if (const double busy = m_Evaluator.BusySeconds(); busy > 0.15)
    {
        const float t = static_cast<float>(ImGui::GetTime()) * 6, r = ImGui::GetFontSize() * 0.36f;
        draw->PathArcTo(ImVec2(x + r, min.y + h * 0.5f), r, t, t + 4.2f);
        draw->PathStroke(Design::Accent(), 0, 2);
        x += r * 2 + Design::Space(2);
        text("計算中  " + FormatTime(busy * 1000), Design::Text());
    }
    else if (m_Result)
    {
        int errors = 0, warnings = 0;
        for (const auto& [key, r] : m_Result->Reports)
            for (const auto& m : r.Messages)
                errors += m.What == Message::Level::Error, warnings += m.What == Message::Level::Warning;
        if (errors)
            text("エラー " + std::to_string(errors), Design::kError);
        if (warnings)
            text("警告 " + std::to_string(warnings), Design::kWarning);
        const auto stats = m_Result->Geometry.ComputeStats();
        text("評価 " + FormatTime(m_Result->Milliseconds) + "（計算 " + std::to_string(m_Result->Executed) + " · 再利用 " + std::to_string(m_Result->CacheHits) + "）", Design::Text(0.85f));
        text("三角形 " + FormatCount(stats.Triangles) + (stats.Instances ? " · 展開後 " + FormatCount(stats.RealizedTriangles) + " · インスタンス " + FormatCount(stats.Instances) : ""), Design::Muted());
    }
    const std::string right = "ノード " + std::to_string(Graph().Nodes.size()) + " · 線 " + std::to_string(Graph().Links.size()) + (Dirty() ? "   ● 未保存" : "");
    const float left = max.x - ImGui::CalcTextSize(right.c_str()).x - Design::Space(2);
    if (left > x)
        draw->AddText(ImVec2(left, y), Dirty() ? Design::Text(0.85f) : Design::Muted(), right.c_str());
    draw->PopClipRect();
    ImGui::Dummy(ImVec2(width, h));
}
