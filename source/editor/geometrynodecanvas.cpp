// Geometry Node Editor のキャンバス：ノード・線・フレームの描画と、マウス・キーボードの操作
#include "geometrynodeeditorinternal.h"

using namespace GeometryNodeEditorDetail;

namespace
{
    constexpr float kMinZoom = 0.12f, kMaxZoom = 2.5f;

    ImVec4 EmptyRect() { return ImVec4(FLT_MAX, FLT_MAX, -FLT_MAX, -FLT_MAX); }
    ImVec4 Union(const ImVec4& a, const ImVec4& b)
    {
        return ImVec4((std::min)(a.x, b.x), (std::min)(a.y, b.y), (std::max)(a.z, b.z), (std::max)(a.w, b.w));
    }
    bool HasWidget(const SocketDecl& d, bool linked)
    {
        return !linked && !IsGeometry(d.Type) && !d.Implicit && d.Type != SocketType::Any;
    }
}

// ================================================================ 表示用の下ごしらえ（文書が変わったときだけ）
void GeometryNodeEditor::RebuildViews()
{
    if (m_ViewRevision == m_Revision)
        return;
    m_ViewRevision = m_Revision;
    m_Views.clear();
    const auto& g = Graph();
    const auto& library = NodeLibrary::Get();
    const FieldAnalysis fields(m_Document, g);
    std::set<std::pair<int, std::string>> linkedIn, linkedOut, fieldIn;
    for (const auto& l : g.Links)
    {
        linkedIn.insert({l.ToNode, l.ToSocket}), linkedOut.insert({l.FromNode, l.FromSocket});
        if (fields.IsField(l.FromNode, l.FromSocket))
            fieldIn.insert({l.ToNode, l.ToSocket});
    }
    for (const auto& n : g.Nodes)
    {
        NodeView v;
        v.Desc = library.Find(n.Type);
        if (!v.Desc)
            continue;
        v.Color = CategoryColor(v.Desc->Category);
        v.Width = n.Type == "reroute" ? 12 : (n.Width > 0 ? n.Width : kNodeWidth);
        const auto sockets = library.Sockets(m_Document, g, n);
        const bool small = n.Collapsed || n.Type == "reroute";
        float y = kHeader + 3;
        for (const auto& o : sockets.Outputs)
        {
            SocketView s;
            s.Decl = o, s.Output = true, s.Linked = linkedOut.count({n.Id, o.Id}) != 0;
            s.Field = IsNumeric(o.Type) && fields.IsField(n.Id, o.Id), s.Y = y + kRow * 0.5f;
            v.Outputs.push_back(s);
            y += kRow;
        }
        v.PropertyY = y;
        if (!small)
            for (const auto& p : v.Desc->Properties)
                y += p.What == PropertyDecl::Kind::Curve ? kCurveHeight + 6 : kWidget + 2;
        for (const auto& i : sockets.Inputs)
        {
            SocketView s;
            s.Decl = i, s.Linked = linkedIn.count({n.Id, i.Id}) != 0;
            s.Field = fieldIn.count({n.Id, i.Id}) != 0 || (!s.Linked && i.Implicit), s.Y = y + kRow * 0.5f;
            const bool widget = HasWidget(i, s.Linked);
            y += widget ? kWidget + 1 : kRow;
            if (widget && i.Type == SocketType::Vector) // 名前の下に XYZ の 3 欄
                y += kWidget;
            v.Inputs.push_back(s);
        }
        v.Height = y + 5;
        if (small)
        {
            v.Height = n.Type == "reroute" ? 12 : kHeader + 2;
            for (auto* list : {&v.Inputs, &v.Outputs})
                for (size_t i = 0; i < list->size(); ++i)
                    (*list)[i].Y = v.Height * static_cast<float>(i + 1) / static_cast<float>(list->size() + 1);
        }
        m_Views[n.Id] = std::move(v);
    }
    for (auto it = m_Selection.begin(); it != m_Selection.end();)
        it = g.Find(*it) ? std::next(it) : m_Selection.erase(it);
    if (!g.Find(m_Active))
        m_Active = 0;
}

ImVec4 GeometryNodeEditor::NodeRect(const NodeData& n, int depth) const
{
    if (n.Type == "frame" && depth < 8)
    {
        // フレームは中のノードに合わせて伸び縮みする
        ImVec4 r = EmptyRect();
        for (const auto& c : Graph().Nodes)
            if (c.Parent == n.Id)
                r = Union(r, NodeRect(c, depth + 1));
        if (r.x < r.z)
            return ImVec4(r.x - 16, r.y - 34, r.z + 16, r.w + 16);
        return ImVec4(n.Position.x, n.Position.y, n.Position.x + (std::max)(n.Width, 80.0f), n.Position.y + (std::max)(n.Height, 60.0f));
    }
    const auto it = m_Views.find(n.Id);
    const float w = it != m_Views.end() ? it->second.Width : kNodeWidth, h = it != m_Views.end() ? it->second.Height : 60;
    return ImVec4(n.Position.x, n.Position.y, n.Position.x + w, n.Position.y + h);
}

ImVec4 GeometryNodeEditor::NodesRect(const std::function<bool(const NodeData&)>& filter) const
{
    ImVec4 r = EmptyRect();
    for (const auto& n : Graph().Nodes)
        if (filter(n))
            r = Union(r, NodeRect(n));
    return r;
}

void GeometryNodeEditor::MoveWithChildren(int node, std::map<int, Float2>& start) const
{
    const NodeData* n = Graph().Find(node);
    if (!n || !start.try_emplace(node, n->Position).second)
        return;
    if (n->Type == "frame")
        for (const auto& c : Graph().Nodes)
            if (c.Parent == node)
                MoveWithChildren(c.Id, start);
}

ImVec2 GeometryNodeEditor::SocketPosition(int node, const std::string& socket, bool output) const
{
    const NodeData* n = Graph().Find(node);
    const auto it = m_Views.find(node);
    if (!n || it == m_Views.end())
        return ImVec2(0, 0);
    if (n->Type == "reroute")
        return ToScreen({n->Position.x + 6, n->Position.y + 6});
    for (const auto& s : output ? it->second.Outputs : it->second.Inputs)
        if (s.Decl.Id == socket)
            return ToScreen({n->Position.x + (output ? it->second.Width : 0), n->Position.y + s.Y});
    return ToScreen(n->Position);
}
ImVec2 GeometryNodeEditor::NodeScreenPosition(int node) const
{
    const NodeData* n = Graph().Find(node);
    return n ? ToScreen({n->Position.x + 40, n->Position.y + kHeader * 0.5f}) : ImVec2(0, 0);
}
ImVec2 GeometryNodeEditor::SocketScreenPosition(int node, const std::string& socket, bool output) const
{
    return SocketPosition(node, socket, output);
}

GeometryNodeEditor::SocketRef GeometryNodeEditor::SocketAt(ImVec2 p, bool snap) const
{
    SocketRef best;
    const float reach = snap ? 24.0f : (std::max)(9.0f * m_Zoom, 7.0f);
    float distance = reach * reach;
    const auto& nodes = Graph().Nodes;
    for (auto n = nodes.rbegin(); n != nodes.rend(); ++n)
    {
        const auto it = m_Views.find(n->Id);
        if (it == m_Views.end())
            continue;
        const ImVec2 lo = ToScreen(n->Position), hi = ToScreen({n->Position.x + it->second.Width, n->Position.y + it->second.Height});
        if (p.x < lo.x - 30 || p.x > hi.x + 30 || p.y < lo.y - 30 || p.y > hi.y + 30)
            continue;
        for (const auto* list : {&it->second.Inputs, &it->second.Outputs})
            for (const auto& s : *list)
            {
                if (snap && (s.Output == m_LinkFrom.Output || n->Id == m_LinkFrom.Node))
                    continue;
                const ImVec2 q = SocketPosition(n->Id, s.Decl.Id, s.Output);
                // 線を引いている間は、入力の名前の上でも受け付ける（小さな点を狙わなくてよい）
                const bool overRow = snap && !s.Output && p.x > q.x && p.x < hi.x;
                const float dx = overRow ? 0 : q.x - p.x, dy = (q.y - p.y) * (overRow ? 2.0f : 1.0f), d = dx * dx + dy * dy;
                if (d < distance)
                    distance = d, best.Node = n->Id, best.Socket = s.Decl.Id, best.Output = s.Output;
            }
    }
    return best;
}

int GeometryNodeEditor::NodeAt(ImVec2 screen) const
{
    const Float2 p = ToCanvas(screen);
    const auto& nodes = Graph().Nodes;
    const auto inside = [&](const ImVec4& r) { return p.x >= r.x && p.x <= r.z && p.y >= r.y && p.y <= r.w; };
    for (auto n = nodes.rbegin(); n != nodes.rend(); ++n)
        if (n->Type != "frame" && inside(NodeRect(*n)))
            return n->Id;
    // フレームは見出しと縁だけをつかめる（中は範囲選択に使う）
    for (auto n = nodes.rbegin(); n != nodes.rend(); ++n)
        if (n->Type == "frame")
        {
            const ImVec4 r = NodeRect(*n);
            if (inside(r) && (p.y < r.y + 26 || p.x < r.x + 6 || p.x > r.z - 6 || p.y > r.w - 6))
                return n->Id;
        }
    return 0;
}

int GeometryNodeEditor::LinkAt(ImVec2 p) const
{
    for (const auto& l : Graph().Links)
    {
        const ImVec2 a = SocketPosition(l.FromNode, l.FromSocket, true), b = SocketPosition(l.ToNode, l.ToSocket, false);
        const float margin = LinkReach(a, b) + 8;
        if (p.x < (std::min)(a.x, b.x) - margin || p.x > (std::max)(a.x, b.x) + margin || p.y < (std::min)(a.y, b.y) - 8 || p.y > (std::max)(a.y, b.y) + 8)
            continue;
        ImVec2 previous = a;
        for (int i = 1; i <= 24; ++i)
        {
            const ImVec2 q = LinkPoint(a, b, static_cast<float>(i) / 24), c = ImLineClosestPoint(previous, q, p);
            if (ImLengthSqr(ImVec2(c.x - p.x, c.y - p.y)) < 36)
                return l.Id;
            previous = q;
        }
    }
    return 0;
}

// ================================================================ 描画
void GeometryNodeEditor::DrawSocketShape(ImDrawList* draw, ImVec2 p, float r, const SocketView& s, bool highlight) const
{
    // 形状 = 角丸の四角、単一値 = 円、Field = ひし形
    const ImU32 color = SocketColor(s.Decl.Type), edge = IM_COL32(12, 12, 14, 255);
    if (highlight)
        draw->AddCircleFilled(p, r * 2.1f, Design::WithAlpha(color, 0.3f));
    const auto shape = [&](float size, ImU32 c) {
        if (IsGeometry(s.Decl.Type))
        {
            const float h = s.Decl.Multi ? size * 1.9f : size * 0.92f; // 複数の線を受ける入力は縦長
            draw->AddRectFilled(ImVec2(p.x - size * 0.92f, p.y - h), ImVec2(p.x + size * 0.92f, p.y + h), c, size * 0.35f);
        }
        else if (s.Field || s.Decl.Use == SocketUse::Source || (!s.Output && s.Decl.Use == SocketUse::Field))
            draw->AddQuadFilled(ImVec2(p.x, p.y - size * 1.25f), ImVec2(p.x + size * 1.25f, p.y), ImVec2(p.x, p.y + size * 1.25f), ImVec2(p.x - size * 1.25f, p.y), c);
        else
            draw->AddCircleFilled(p, size, c);
    };
    shape(r + (std::max)(1.0f, m_Zoom), edge);
    shape(r, color);
    // Field を受け取れるが、いま流れているのは単一値：中央に点
    if (!s.Output && IsNumeric(s.Decl.Type) && s.Decl.Use == SocketUse::Field && !s.Field && r > 3)
        draw->AddCircleFilled(p, r * 0.42f, edge);
}

void GeometryNodeEditor::DrawCurve(ImDrawList* draw, ImVec2 a, ImVec2 b, ImU32 color, float thickness, bool dashed) const
{
    if (!dashed)
    {
        const float reach = LinkReach(a, b);
        draw->AddBezierCubic(a, ImVec2(a.x + reach, a.y), ImVec2(b.x - reach, b.y), b, color, thickness, m_Zoom < 0.4f ? 10 : 0);
        return;
    }
    const float length = std::hypot(b.x - a.x, b.y - a.y) * 1.15f;
    const int steps = std::clamp(static_cast<int>(length / (5.5f * (std::max)(m_Zoom, 0.5f))), 6, 160);
    for (int i = 0; i < steps; i += 2)
        draw->AddLine(LinkPoint(a, b, static_cast<float>(i) / static_cast<float>(steps)),
                      LinkPoint(a, b, (std::min)((static_cast<float>(i) + 1.25f) / static_cast<float>(steps), 1.0f)), color, thickness);
}

void GeometryNodeEditor::DrawLinks(ImDrawList* draw)
{
    const auto& g = Graph();
    for (const auto& l : g.Links)
    {
        const ImVec2 a = SocketPosition(l.FromNode, l.FromSocket, true), b = SocketPosition(l.ToNode, l.ToSocket, false);
        if ((std::max)(a.x, b.x) < m_CanvasMin.x - 80 || (std::min)(a.x, b.x) > m_CanvasMax.x + 80 || (std::max)(a.y, b.y) < m_CanvasMin.y || (std::min)(a.y, b.y) > m_CanvasMax.y)
            continue; // 画面の外
        const auto from = m_Views.find(l.FromNode);
        SocketType type = SocketType::Any;
        bool field = false;
        if (from != m_Views.end())
            for (const auto& s : from->second.Outputs)
                if (s.Decl.Id == l.FromSocket)
                    type = s.Decl.Type, field = s.Field;
        const NodeData *source = g.Find(l.FromNode), *target = g.Find(l.ToNode);
        const bool selected = m_Selection.count(l.FromNode) || m_Selection.count(l.ToNode);
        const bool muted = (source && source->Muted) || (target && target->Muted), insert = l.Id == m_InsertLink;
        const float thickness = (std::max)((selected || insert ? 2.6f : 1.7f) * m_Zoom, 1.0f);
        const ImU32 color = insert ? Design::Accent() : Design::WithAlpha(SocketColor(type), muted ? 0.35f : (selected ? 1.0f : 0.78f));
        if (m_Zoom > 0.35f)
            DrawCurve(draw, a, b, IM_COL32(10, 10, 12, 150), thickness + 2, false);
        DrawCurve(draw, a, b, color, thickness, field && m_Zoom > 0.35f);
    }
}

void GeometryNodeEditor::DrawFrameNode(ImDrawList* draw, const NodeData& n)
{
    const ImVec4 r = NodeRect(n);
    const ImVec2 min = ToScreen({r.x, r.y}), max = ToScreen({r.z, r.w});
    if (max.x < m_CanvasMin.x || min.x > m_CanvasMax.x || max.y < m_CanvasMin.y || min.y > m_CanvasMax.y)
        return;
    const bool selected = m_Selection.count(n.Id) != 0;
    draw->AddRectFilled(min, max, Design::DarkTheme() ? IM_COL32(120, 126, 138, 26) : IM_COL32(60, 66, 78, 26), 6 * m_Zoom);
    draw->AddRect(min, max, selected ? Design::Accent() : Design::WithAlpha(Design::Text(), 0.16f), 6 * m_Zoom, 0, selected ? 2.0f : 1.0f);
    // 遠くからでも読めるよう、見出しはある程度より小さくしない。中のノードと重なる大きさなら枠の上に出す
    const float size = (std::max)(kFont * 1.15f * m_Zoom, 11.0f);
    const bool above = size + 9 * m_Zoom > 34 * m_Zoom;
    const ImVec4 clip(min.x, m_CanvasMin.y, max.x, m_CanvasMax.y);
    draw->AddText(ImGui::GetFont(), size, ImVec2(min.x + (above ? 2 : 10 * m_Zoom), above ? min.y - size - 2 : min.y + 7 * m_Zoom), Design::Text(0.85f), n.Label.empty() ? "Frame" : n.Label.c_str(), nullptr, 0, &clip);
}

void GeometryNodeEditor::DrawZone(ImDrawList* draw, const NodeData& input)
{
    // ゾーン入力から出力までの間にあるノードを囲む
    const auto& g = Graph();
    std::set<int> body;
    std::vector<int> stack{input.Id};
    while (!stack.empty())
    {
        const int id = stack.back();
        stack.pop_back();
        if (!body.insert(id).second || id == input.Pair)
            continue;
        for (const auto& l : g.Links)
            if (l.FromNode == id)
                stack.push_back(l.ToNode);
    }
    body.insert(input.Pair);
    const ImVec4 r = NodesRect([&](const NodeData& n) { return body.count(n.Id) != 0; });
    const ImU32 color = input.Type[0] == 's' ? IM_COL32(196, 116, 156, 255) : IM_COL32(214, 142, 66, 255);
    const ImVec2 a = ToScreen({r.x - 12, r.y - 18}), b = ToScreen({r.z + 12, r.w + 12});
    draw->AddRectFilled(a, b, Design::WithAlpha(color, 0.07f), 8 * m_Zoom);
    draw->AddRect(a, b, Design::WithAlpha(color, 0.5f), 8 * m_Zoom);
}

// 編集していないノードの値は、ウィジェットを作らずに同じ見た目だけを描く（大きなグラフでも軽い）
void GeometryNodeEditor::DrawStaticWidget(ImDrawList* draw, ImVec2 min, ImVec2 max, const NodeData& node, const SocketDecl& decl) const
{
    const auto it = node.Inputs.find(decl.Id);
    const SocketValue& v = it != node.Inputs.end() ? it->second : decl.Default;
    const ImU32 bg = ImGui::GetColorU32(ImGuiCol_FrameBg);
    const float size = kFont * m_Zoom, y = (min.y + max.y - size) * 0.5f, pad = 5 * m_Zoom, round = 3 * m_Zoom, factor = decl.Angle ? kDegrees : 1;
    ImFont* font = ImGui::GetFont();
    const ImVec4 clip(min.x, min.y, max.x, max.y);
    const ImVec2 top(min.x, min.y + 1), bottom(max.x, max.y - 1);
    char text[96];
    switch (decl.Type)
    {
        case SocketType::Bool: {
            const float side = (max.y - min.y) * 0.72f, at = (min.y + max.y - side) * 0.5f;
            draw->AddRectFilled(ImVec2(min.x, at), ImVec2(min.x + side, at + side), bg, round);
            if (v.Number.x > 0)
                ImGui::RenderCheckMark(draw, ImVec2(min.x + side * 0.2f, at + side * 0.2f), Design::Accent(), side * 0.6f);
            draw->AddText(font, size, ImVec2(min.x + side + pad, y), Design::Text(), decl.Name.c_str(), nullptr, 0, &clip);
            return;
        }
        case SocketType::Color:
            draw->AddText(font, size, ImVec2(min.x, y), Design::Text(0.9f), decl.Name.c_str(), nullptr, 0, &clip);
            draw->AddRectFilled(ImVec2(max.x - (max.x - min.x) * 0.45f, top.y), bottom, ImGui::ColorConvertFloat4ToU32(ImVec4(v.Number.x, v.Number.y, v.Number.z, 1)), round);
            return;
        case SocketType::Vector: {
            const float w = (max.x - min.x + 2 * m_Zoom) / 3;
            for (int k = 0; k < 3; ++k)
            {
                const ImVec2 a(min.x + w * static_cast<float>(k), top.y), b(a.x + w - 2 * m_Zoom, bottom.y);
                draw->AddRectFilled(a, b, bg, round);
                std::snprintf(text, sizeof(text), "%.3g", static_cast<double>((&v.Number.x)[k] * factor));
                draw->AddText(font, size, ImVec2((a.x + b.x - font->CalcTextSizeA(size, FLT_MAX, 0, text).x) * 0.5f, y), Design::Text(), text);
            }
            return;
        }
        case SocketType::String:
        case SocketType::Material:
        case SocketType::Object:
        case SocketType::Collection:
            draw->AddRectFilled(top, bottom, bg, round);
            draw->AddText(font, size, ImVec2(min.x + pad, y), v.Text.empty() ? Design::Muted() : Design::Text(), v.Text.empty() ? decl.Name.c_str() : v.Text.c_str(), nullptr, 0, &clip);
            return;
        default: {
            draw->AddRectFilled(top, bottom, bg, round);
            draw->AddText(font, size, ImVec2(min.x + pad, y), Design::Text(0.85f), decl.Name.c_str(), nullptr, 0, &clip);
            std::snprintf(text, sizeof(text), decl.Type == SocketType::Int ? "%.0f" : (decl.Angle ? "%.1f°" : "%.3f"), static_cast<double>(v.Number.x * factor));
            draw->AddText(font, size, ImVec2(max.x - pad - font->CalcTextSizeA(size, FLT_MAX, 0, text).x, y), Design::Text(), text);
        }
    }
}

void GeometryNodeEditor::DrawNode(ImDrawList* draw, NodeData& n)
{
    const auto found = m_Views.find(n.Id);
    if (found == m_Views.end())
        return;
    const NodeView& v = found->second;
    const float z = m_Zoom, size = kFont * z, round = 4 * z, radius = kSocket * z;
    const ImVec2 min = ToScreen(n.Position), max(min.x + v.Width * z, min.y + v.Height * z);
    if (max.x < m_CanvasMin.x - 20 || min.x > m_CanvasMax.x + 20 || max.y < m_CanvasMin.y - 20 || min.y > m_CanvasMax.y + 20)
        return;
    const bool selected = m_Selection.count(n.Id) != 0;
    ImFont* font = ImGui::GetFont();
    const auto hovered = [&](const SocketView& s) { return m_HoverSocket.Node == n.Id && m_HoverSocket.Socket == s.Decl.Id && m_HoverSocket.Output == s.Output; };
    if (n.Type == "reroute")
    {
        const ImVec2 c = ToScreen({n.Position.x + 6, n.Position.y + 6});
        if (selected)
            draw->AddCircleFilled(c, radius * 1.9f, Design::Accent());
        if (!v.Outputs.empty())
            DrawSocketShape(draw, c, radius, v.Outputs[0], hovered(v.Outputs[0]));
        return;
    }

    const NodeReport* report = m_Result ? m_Result->Report(Path64(), n.Id) : nullptr;
    const float alpha = n.Muted ? 0.45f : 1.0f, header = (n.Collapsed ? v.Height : kHeader) * z;
    if (z > 0.3f)
        draw->AddRectFilled(ImVec2(min.x + 2 * z, min.y + 3 * z), ImVec2(max.x + 2 * z, max.y + 4 * z), IM_COL32(0, 0, 0, 60), round);
    draw->AddRectFilled(min, max, Design::WithAlpha(Design::Surface(2), n.Muted ? 0.6f : 0.97f), round);
    // 見出し：分類の色は、左端の帯と薄い地色だけに使う
    draw->AddRectFilled(min, ImVec2(max.x, min.y + header), Design::WithAlpha(Design::Mix(Design::Surface(3), v.Color, 0.5f), alpha), round, n.Collapsed ? 0 : ImDrawFlags_RoundCornersTop);
    draw->AddRectFilled(min, ImVec2(min.x + 3 * z, min.y + header), Design::WithAlpha(Design::Mix(v.Color, IM_COL32_WHITE, 0.25f), alpha), round, n.Collapsed ? ImDrawFlags_RoundCornersLeft : ImDrawFlags_RoundCornersTopLeft);

    bool error = false, warning = false;
    if (report)
        for (const auto& m : report->Messages)
            error |= m.What == Message::Level::Error, warning |= m.What == Message::Level::Warning;
    const ImU32 outline = n.Id == m_Active ? Design::Mix(Design::Accent(), IM_COL32_WHITE, 0.35f) : Design::Accent();
    draw->AddRect(min, max, error ? Design::kError : (selected ? outline : IM_COL32(0, 0, 0, 170)), round, 0, selected || error ? (std::max)(2.0f * z, 1.5f) : 1.0f);

    std::string title = !n.Label.empty() ? n.Label : v.Desc->Name;
    if (n.Type == "group" && n.Label.empty())
        if (const GeoNodes::Graph* g = m_Document.FindGraph(n.Group))
            title = g->Name;
    // 演算ノードは、何をするかが見出しで分かるようにする
    if (n.Label.empty() && (n.Type == "math" || n.Type == "vector_math" || n.Type == "boolean_math" || n.Type == "compare"))
        for (const auto& p : v.Desc->Properties)
            if (p.Id == "operation")
                title = p.Options[std::clamp(static_cast<int>(n.Number("operation")), 0, static_cast<int>(p.Options.size()) - 1)];
    const float titleSize = (std::max)(size, 8.5f), icon = 13 * z, iconY = min.y + (header - icon) * 0.5f;
    const ImVec4 titleClip(min.x, min.y, max.x - (error || warning ? 20 * z : 4 * z), max.y);
    if (z > 0.2f)
        draw->AddText(font, titleSize, ImVec2(min.x + kPad * z, min.y + (header - titleSize) * 0.5f), Design::Text(alpha), title.c_str(), nullptr, 0, &titleClip);
    if (error || warning)
        VectorIcons::Draw(draw, ImVec2(max.x - 19 * z, iconY), icon, Icon::Warning, error ? Design::kError : Design::kWarning);
    if (m_ViewerNode == n.Id && m_ViewerPath == Path64())
        VectorIcons::Draw(draw, ImVec2(max.x - 36 * z, iconY), icon, Icon::Visible, Design::Accent());

    // 計算時間。重いノードほど目立つ色にする
    if (ShowTiming && report && z > 0.45f && (report->Milliseconds > 0.05 || report->HasGeometry))
    {
        std::string text = report->Milliseconds > 0.05 ? FormatTime(report->Milliseconds) : "再利用";
        const auto& s = report->Stats;
        if (s.Instances)
            text += "  ·  " + FormatCount(s.Instances) + " inst";
        else if (s.Triangles)
            text += "  ·  " + FormatCount(s.Triangles) + " tri";
        else if (s.Points)
            text += "  ·  " + FormatCount(s.Points) + " pt";
        const ImU32 color = report->Milliseconds > 100 ? Design::kError : (report->Milliseconds > 16 ? Design::kWarning : Design::Muted());
        draw->AddText(font, size * 0.86f, ImVec2(min.x + 2 * z, min.y - size * 1.12f), color, text.c_str());
    }

    if (z > 0.42f && !n.Collapsed)
    {
        for (const auto& s : v.Outputs)
        {
            const float w = font->CalcTextSizeA(size, FLT_MAX, 0, s.Decl.Name.c_str()).x;
            draw->AddText(font, size, ImVec2(max.x - kPad * z - w, min.y + s.Y * z - size * 0.5f), Design::Text(alpha * 0.9f), s.Decl.Name.c_str());
        }
        // カーソルの下のノードだけ、本物のウィジェットを置く
        const bool hot = n.Id == m_HotNode && z > 0.55f;
        const uint64_t revision = m_Revision;
        if (hot)
        {
            ImGui::PushID(n.Id);
            ImGui::PushFont(nullptr, size);
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(5 * z, (std::max)((kWidget * z - 2 - size) * 0.5f, 0.0f)));
            ImGui::PushStyleVar(ImGuiStyleVar_ItemInnerSpacing, ImVec2(2 * z, 2 * z));
            ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 3 * z);
        }
        const float left = min.x + kPad * z, width = (v.Width - kPad * 2) * z;
        float y = v.PropertyY;
        for (const auto& p : v.Desc->Properties)
        {
            const float h = p.What == PropertyDecl::Kind::Curve ? kCurveHeight : kWidget;
            const ImVec2 a(left, min.y + y * z), b(left + width, min.y + (y + h) * z);
            const Property& value = n.Properties[p.Id];
            y += h + (p.What == PropertyDecl::Kind::Curve ? 6 : 2);
            if (hot)
            {
                ImGui::SetCursorScreenPos(ImVec2(a.x, a.y + 1));
                if (DrawPropertyWidget(n, p, width, true))
                    break; // ソケットの構成が変わったかもしれない。残りは次のフレームで描く
            }
            else if (p.What == PropertyDecl::Kind::Curve)
                DrawCurvePreview(draw, a, b, value.Points, false);
            else if (p.What == PropertyDecl::Kind::Ramp)
                DrawRampPreview(draw, ImVec2(a.x, a.y + 1), ImVec2(b.x, b.y - 1), value.Points, static_cast<int>(n.Number("mode")));
            else if (p.What == PropertyDecl::Kind::Bool)
            {
                SocketDecl d;
                d.Type = SocketType::Bool, d.Name = p.Name, d.Default.Number.x = static_cast<float>(value.Number);
                DrawStaticWidget(draw, a, b, NodeData{}, d);
            }
            else
            {
                draw->AddRectFilled(ImVec2(a.x, a.y + 1), ImVec2(b.x, b.y - 1), ImGui::GetColorU32(ImGuiCol_FrameBg), 3 * z);
                std::string text = value.Text.empty() ? p.Name : value.Text;
                if (p.What == PropertyDecl::Kind::Enum)
                {
                    text = p.Options[std::clamp(static_cast<int>(value.Number), 0, static_cast<int>(p.Options.size()) - 1)];
                    const float cx = b.x - 9 * z, cy = (a.y + b.y) * 0.5f;
                    draw->AddTriangleFilled(ImVec2(cx - 3 * z, cy - 1.5f * z), ImVec2(cx + 3 * z, cy - 1.5f * z), ImVec2(cx, cy + 2.5f * z), Design::Muted());
                }
                const ImVec4 clip(a.x, a.y, b.x - 14 * z, b.y);
                draw->AddText(font, size, ImVec2(a.x + 5 * z, (a.y + b.y - size) * 0.5f), Design::Text(alpha), text.c_str(), nullptr, 0, &clip);
            }
        }
        for (const auto& s : v.Inputs)
        {
            const float cy = min.y + s.Y * z;
            const bool widget = HasWidget(s.Decl, s.Linked);
            if (!widget || s.Decl.Type == SocketType::Vector)
            {
                draw->AddText(font, size, ImVec2(left, cy - size * 0.5f), Design::Text(alpha * 0.9f), s.Decl.Name.c_str());
                if (!s.Linked && s.Decl.Implicit)
                {
                    const float w = font->CalcTextSizeA(size * 0.9f, FLT_MAX, 0, s.Decl.Implicit).x;
                    draw->AddText(font, size * 0.9f, ImVec2(max.x - kPad * z - w, cy - size * 0.45f), Design::Muted(), s.Decl.Implicit);
                }
            }
            if (!widget)
                continue;
            const float top = cy + (s.Decl.Type == SocketType::Vector ? 0.5f : -0.5f) * kRow * z;
            if (hot && revision == m_Revision)
            {
                ImGui::SetCursorScreenPos(ImVec2(left, top + 1));
                DrawSocketWidget(n, s.Decl, width, true);
            }
            else
                DrawStaticWidget(draw, ImVec2(left, top), ImVec2(left + width, top + kWidget * z), n, s.Decl);
        }
        if (hot)
        {
            ImGui::PopStyleVar(3);
            ImGui::PopFont();
            ImGui::PopID();
        }
    }
    if (z > 0.25f)
        for (const auto* list : {&v.Inputs, &v.Outputs})
            for (const auto& s : *list)
                DrawSocketShape(draw, ToScreen({n.Position.x + (s.Output ? v.Width : 0), n.Position.y + s.Y}), radius, s, hovered(s));
}

void GeometryNodeEditor::DrawCanvas(ImVec2 size)
{
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::BeginChild("##canvas", size, 0, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoNavInputs);
    ImGui::PopStyleVar();
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, Design::Space(1.5f)));
    m_CanvasMin = m_Origin = ImGui::GetWindowPos();
    m_CanvasMax = ImVec2(m_CanvasMin.x + ImGui::GetWindowWidth(), m_CanvasMin.y + ImGui::GetWindowHeight());
    m_CanvasHovered = ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
    ImDrawList* draw = ImGui::GetWindowDrawList();

    if (m_FocusRequested && size.x > 40 && size.y > 40)
    {
        m_FocusRequested = false;
        const ImVec4 r = NodesRect([&](const NodeData& n) { return !m_FocusSelected || m_Selection.empty() || m_Selection.count(n.Id); });
        if (r.x < r.z)
        {
            m_Zoom = std::clamp((std::min)(size.x / (r.z - r.x + 90), size.y / (r.w - r.y + 90)), kMinZoom, 1.25f);
            m_Pan = ImVec2(size.x * 0.5f / m_Zoom - (r.x + r.z) * 0.5f, size.y * 0.5f / m_Zoom - (r.y + r.w) * 0.5f);
        }
    }

    // 背景と格子
    draw->AddRectFilled(m_CanvasMin, m_CanvasMax, Design::Mix(Design::Panel(), IM_COL32_BLACK, Design::DarkTheme() ? 0.28f : 0.06f));
    float step = 20 * m_Zoom;
    while (step < 14)
        step *= 5;
    const ImU32 dot = Design::WithAlpha(Design::Text(), 0.10f);
    for (float y = m_CanvasMin.y + std::fmod(m_Pan.y * m_Zoom, step); y < m_CanvasMax.y; y += step)
        for (float x = m_CanvasMin.x + std::fmod(m_Pan.x * m_Zoom, step); x < m_CanvasMax.x; x += step)
            draw->AddRectFilled(ImVec2(x, y), ImVec2(x + 1.3f, y + 1.3f), dot);

    const ImVec2 mouse = ImGui::GetIO().MousePos;
    const bool popup = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
    if (m_Mode == Mode::Idle && !ImGui::IsAnyItemActive() && !popup)
        m_HotNode = m_CanvasHovered ? NodeAt(mouse) : 0;
    m_HoverSocket = m_CanvasHovered || m_Mode == Mode::Link ? SocketAt(mouse, m_Mode == Mode::Link) : SocketRef{};

    auto& g = Graph();
    std::vector<std::pair<int, const NodeData*>> frames; // 入れ子の外側から描く
    for (const auto& n : g.Nodes)
        if (n.Type == "frame")
        {
            int level = 0;
            for (const NodeData* p = &n; p && p->Parent && level < 8; ++level)
                p = g.Find(p->Parent);
            frames.emplace_back(level, &n);
        }
    std::stable_sort(frames.begin(), frames.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    for (const auto& [level, frame] : frames)
        DrawFrameNode(draw, *frame);
    for (const auto& n : g.Nodes)
        if (n.Pair && n.Type.ends_with("_input"))
            DrawZone(draw, n);
    DrawLinks(draw);
    const size_t count = g.Nodes.size();
    for (size_t i = 0; i < g.Nodes.size() && g.Nodes.size() == count; ++i)
        if (g.Nodes[i].Type != "frame")
            DrawNode(draw, g.Nodes[i]);

    HandleCanvasInput();

    if (m_Mode == Mode::Link)
    {
        const ImVec2 from = SocketPosition(m_LinkFrom.Node, m_LinkFrom.Socket, m_LinkFrom.Output);
        ImVec2 to = mouse;
        ImU32 color = Design::Text(0.8f);
        if (const auto view = m_Views.find(m_LinkFrom.Node); view != m_Views.end())
            for (const auto& s : m_LinkFrom.Output ? view->second.Outputs : view->second.Inputs)
                if (s.Decl.Id == m_LinkFrom.Socket)
                    color = SocketColor(s.Decl.Type);
        if (m_HoverSocket) // つなぐ前に、できるかどうかと型変換の有無を知らせる
        {
            const SocketRef &out = m_LinkFrom.Output ? m_LinkFrom : m_HoverSocket, &in = m_LinkFrom.Output ? m_HoverSocket : m_LinkFrom;
            const LinkStatus status = m_Document.CheckLink(g.Id, out.Node, out.Socket, in.Node, in.Socket);
            to = SocketPosition(m_HoverSocket.Node, m_HoverSocket.Socket, m_HoverSocket.Output);
            if (status != LinkStatus::Ok)
            {
                color = status == LinkStatus::Converts ? Design::kWarning : Design::kError;
                ImGui::SetTooltip("%s", LinkStatusText(status));
            }
        }
        DrawCurve(draw, m_LinkFrom.Output ? from : to, m_LinkFrom.Output ? to : from, color, 2.4f * (std::max)(m_Zoom, 0.6f), false);
    }
    if (m_Mode == Mode::Box)
    {
        const ImVec2 a = ToScreen(m_BoxStart);
        draw->AddRectFilled(ImMin(a, mouse), ImMax(a, mouse), Design::WithAlpha(Design::Accent(), 0.12f));
        draw->AddRect(ImMin(a, mouse), ImMax(a, mouse), Design::WithAlpha(Design::Accent(), 0.8f));
    }
    if (m_Mode == Mode::Cut && m_CutPath.size() > 1)
        draw->AddPolyline(m_CutPath.data(), static_cast<int>(m_CutPath.size()), Design::kError, 0, 1.5f);

    DrawTooltip();
    if (ShowMinimap)
        DrawMinimap(draw);
    if (g.Nodes.size() <= 2 && g.Links.empty())
    {
        const char* hint = "Shift+A でノードを追加し、Group Output につなぐと形がシーンに表示されます";
        const ImVec2 t = ImGui::CalcTextSize(hint);
        draw->AddText(ImVec2((m_CanvasMin.x + m_CanvasMax.x - t.x) * 0.5f, m_CanvasMax.y - t.y * 2.5f), Design::Muted(), hint);
    }
    DrawAddPopup();
    DrawContextMenu();
    HandleShortcuts();
    ImGui::PopStyleVar();
    ImGui::EndChild();
}

void GeometryNodeEditor::DrawTooltip()
{
    if (m_Mode != Mode::Idle || !m_CanvasHovered || ImGui::IsAnyItemHovered() || ImGui::IsAnyMouseDown())
        return;
    static int s_Key = 0;
    static double s_Since = 0;
    const int key = m_HoverSocket ? -m_HoverSocket.Node : m_HotNode;
    if (key != s_Key)
        s_Key = key, s_Since = ImGui::GetTime();
    const NodeData* n = Graph().Find(m_HoverSocket ? m_HoverSocket.Node : m_HotNode);
    const auto view = n ? m_Views.find(n->Id) : m_Views.end();
    if (view == m_Views.end() || ImGui::GetTime() - s_Since < 0.45)
        return;
    const NodeReport* report = m_Result ? m_Result->Report(Path64(), n->Id) : nullptr;
    ImGui::BeginTooltip();
    ImGui::PushTextWrapPos(ImGui::GetFontSize() * 28);
    if (!m_HoverSocket)
    {
        ImGui::TextUnformatted(view->second.Desc->Name.c_str());
        ImGui::TextDisabled("%s", view->second.Desc->Description.c_str());
        if (report)
            for (const auto& m : report->Messages)
            {
                ImGui::PushStyleColor(ImGuiCol_Text, m.What == Message::Level::Error ? Design::kError : (m.What == Message::Level::Warning ? Design::kWarning : Design::kInfo));
                ImGui::TextUnformatted(m.Text.c_str());
                ImGui::PopStyleColor();
            }
    }
    for (const auto& s : m_HoverSocket.Output ? view->second.Outputs : view->second.Inputs)
    {
        if (!m_HoverSocket || s.Decl.Id != m_HoverSocket.Socket)
            continue;
        ImGui::TextUnformatted(s.Decl.Name.c_str());
        ImGui::SameLine();
        Design::Badge(TypeName(s.Decl.Type), SocketColor(s.Decl.Type));
        if (IsNumeric(s.Decl.Type))
            ImGui::TextDisabled("%s", s.Field ? "Field（要素ごとに違う値）" : (s.Decl.Use == SocketUse::Field ? "単一の値（Field も使えます）" : "単一の値"));
        if (!s.Decl.Tip.empty())
            ImGui::TextUnformatted(s.Decl.Tip.c_str());
        const auto it = report && s.Output ? report->Outputs.find(s.Decl.Id) : std::map<std::string, Value>::const_iterator{};
        if (!report || !s.Output || it == report->Outputs.end())
            continue;
        const Value& value = it->second;
        if (value.Field && value.Field->IsConstant())
        {
            const Float4& f = value.Field->Value;
            if (value.Type == SocketType::Vector)
                ImGui::Text("値: %.4g, %.4g, %.4g", static_cast<double>(f.x), static_cast<double>(f.y), static_cast<double>(f.z));
            else
                ImGui::Text("値: %.5g", static_cast<double>(f.x));
        }
        else if (value.Geometry && IsGeometry(value.Type))
        {
            const auto stats = value.Geometry->ComputeStats();
            ImGui::Text("頂点 %s · 三角形 %s · 点 %s · インスタンス %s", FormatCount(stats.Vertices).c_str(), FormatCount(stats.Triangles).c_str(), FormatCount(stats.Points).c_str(), FormatCount(stats.Instances).c_str());
        }
    }
    ImGui::PopTextWrapPos();
    ImGui::EndTooltip();
}

// ================================================================ 操作
void GeometryNodeEditor::HandleCanvasInput()
{
    ImGuiIO& io = ImGui::GetIO();
    const ImVec2 mouse = io.MousePos;
    const bool popup = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
    const bool free = m_CanvasHovered && !popup && !ImGui::IsAnyItemHovered() && !ImGui::IsAnyItemActive();
    auto& g = Graph();

    if (m_CanvasHovered && io.MouseWheel != 0 && !popup)
    {
        // カーソルの下の点が動かないように拡大する
        const Float2 before = ToCanvas(mouse);
        m_Zoom = std::clamp(m_Zoom * std::pow(1.13f, io.MouseWheel), kMinZoom, kMaxZoom);
        const Float2 after = ToCanvas(mouse);
        m_Pan.x += after.x - before.x, m_Pan.y += after.y - before.y;
    }
    if (m_Mode == Mode::Idle)
    {
        if (m_CanvasHovered && !popup && (ImGui::IsMouseClicked(ImGuiMouseButton_Middle) || (free && io.KeyAlt && ImGui::IsMouseClicked(ImGuiMouseButton_Left))))
            m_Mode = Mode::Pan;
        else if (free && ImGui::IsMouseClicked(ImGuiMouseButton_Right))
        {
            m_DragStart = mouse;
            if (io.KeyCtrl)
                m_Mode = Mode::Cut, m_CutPath = {mouse};
        }
        else if (free && ImGui::IsMouseReleased(ImGuiMouseButton_Right) && ImLengthSqr(ImVec2(mouse.x - m_DragStart.x, mouse.y - m_DragStart.y)) < 16)
        {
            m_ContextNode = NodeAt(mouse), m_ContextLink = m_ContextNode ? 0 : LinkAt(mouse), m_AddPosition = mouse;
            if (m_ContextNode && !m_Selection.count(m_ContextNode))
                Select(m_ContextNode);
            ImGui::OpenPopup("##context");
        }
        else if (free && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
        {
            m_DragStart = mouse, m_Moved = false;
            const int hit = NodeAt(mouse);
            const bool twice = ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
            if (m_HoverSocket)
            {
                m_Mode = Mode::Link, m_LinkFrom = m_HoverSocket, m_DetachedLink = 0;
                // つながっている入力から引くと、線の端をつまんで付け替える
                if (const LinkData* l = m_HoverSocket.Output ? nullptr : g.InputLink(m_HoverSocket.Node, m_HoverSocket.Socket))
                {
                    m_DetachedLink = l->Id, m_LinkFrom.Node = l->FromNode, m_LinkFrom.Socket = l->FromSocket, m_LinkFrom.Output = true;
                    m_Document.RemoveLink(g.Id, m_DetachedLink);
                    Touch();
                    RebuildViews();
                }
            }
            else if (hit && io.KeyCtrl && io.KeyShift)
                Select(hit), ViewSelected();
            else if (hit && twice)
            {
                Select(hit);
                if (g.Find(hit)->Type == "group")
                    EnterGroup();
                else
                    ToggleCollapse();
            }
            else if (hit)
            {
                if (io.KeyShift)
                {
                    if (!m_Selection.insert(hit).second)
                        m_Selection.erase(hit);
                }
                else if (!m_Selection.count(hit))
                    m_Selection = {hit};
                m_Active = hit, m_Mode = Mode::Move, m_MoveStart.clear();
                for (int id : m_Selection)
                    MoveWithChildren(id, m_MoveStart);
            }
            else if (twice)
                OpenAddMenu();
            else
                m_Mode = Mode::Box, m_BoxStart = ToCanvas(mouse), m_BoxBase = io.KeyShift ? m_Selection : std::set<int>{};
        }
        return;
    }

    switch (m_Mode)
    {
        case Mode::Pan:
            m_Pan.x += io.MouseDelta.x / m_Zoom, m_Pan.y += io.MouseDelta.y / m_Zoom;
            if (!ImGui::IsMouseDown(ImGuiMouseButton_Middle) && !ImGui::IsMouseDown(ImGuiMouseButton_Left))
                m_Mode = Mode::Idle;
            break;
        case Mode::Box: {
            const Float2 a = m_BoxStart, b = ToCanvas(mouse);
            const ImVec4 box((std::min)(a.x, b.x), (std::min)(a.y, b.y), (std::max)(a.x, b.x), (std::max)(a.y, b.y));
            m_Selection = m_BoxBase;
            for (const auto& n : g.Nodes)
            {
                const ImVec4 r = NodeRect(n);
                const bool touch = r.x < box.z && r.z > box.x && r.y < box.w && r.w > box.y;
                const bool inside = r.x > box.x && r.z < box.z && r.y > box.y && r.w < box.w;
                if (n.Type == "frame" ? inside : touch)
                    m_Selection.insert(n.Id);
            }
            if (!ImGui::IsMouseDown(ImGuiMouseButton_Left))
            {
                m_Mode = Mode::Idle;
                m_Active = m_Selection.empty() ? 0 : (m_Selection.count(m_Active) ? m_Active : *m_Selection.begin());
            }
            break;
        }
        case Mode::Move: {
            const ImVec2 d(mouse.x - m_DragStart.x, mouse.y - m_DragStart.y);
            m_Moved |= ImLengthSqr(d) > 16;
            m_InsertLink = 0;
            if (m_Moved)
            {
                for (const auto& [id, start] : m_MoveStart)
                    if (NodeData* n = g.Find(id))
                    {
                        n->Position = {start.x + d.x / m_Zoom, start.y + d.y / m_Zoom};
                        if (SnapToGrid != io.KeyCtrl)
                            n->Position = {std::round(n->Position.x / 20) * 20, std::round(n->Position.y / 20) * 20};
                    }
                // 未接続のノードを線の上に運ぶと、間に挿入できる
                const int id = m_Selection.size() == 1 ? *m_Selection.begin() : 0;
                const NodeData* n = g.Find(id);
                if (n && n->Type != "frame" && std::none_of(g.Links.begin(), g.Links.end(), [&](const LinkData& l) { return l.FromNode == id || l.ToNode == id; }))
                {
                    const ImVec4 r = NodeRect(*n);
                    m_InsertLink = LinkAt(ToScreen({(r.x + r.z) * 0.5f, r.y + kHeader * 0.5f}));
                }
            }
            if (!ImGui::IsMouseDown(ImGuiMouseButton_Left))
                m_Mode = Mode::Idle, FinishMove();
            break;
        }
        case Mode::Link:
            if (!ImGui::IsMouseDown(ImGuiMouseButton_Left))
                m_Mode = Mode::Idle, FinishLink();
            break;
        case Mode::Cut:
            if (ImLengthSqr(ImVec2(mouse.x - m_CutPath.back().x, mouse.y - m_CutPath.back().y)) > 9)
                m_CutPath.push_back(mouse);
            if (!ImGui::IsMouseDown(ImGuiMouseButton_Right))
                m_Mode = Mode::Idle, FinishCut();
            break;
        default: break;
    }
}

void GeometryNodeEditor::FinishMove()
{
    auto& g = Graph();
    if (!m_Moved)
    {
        if (!ImGui::GetIO().KeyShift && m_Selection.size() > 1) // 複数選択中に 1 つをクリックしたら、それだけにする
            m_Selection = {m_Active};
        return;
    }
    // フレームの上で離したら、その中に入れる
    const Float2 p = ToCanvas(ImGui::GetIO().MousePos);
    int frame = 0;
    for (const auto& n : g.Nodes)
        if (n.Type == "frame" && !m_MoveStart.count(n.Id))
            if (const ImVec4 r = NodeRect(n); p.x > r.x && p.x < r.z && p.y > r.y && p.y < r.w)
                frame = n.Id;
    if (frame)
        for (int id : m_Selection)
            if (NodeData* n = g.Find(id); n && !n->Parent)
                n->Parent = frame;
    const bool inserted = m_InsertLink != 0;
    if (inserted)
        InsertOnLink(*m_Selection.begin(), m_InsertLink);
    m_InsertLink = 0;
    Commit(inserted ? "線の間に挿入" : "ノードの移動", inserted);
}

void GeometryNodeEditor::FinishLink()
{
    const std::string graph = Graph().Id;
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    const bool detached = m_DetachedLink != 0;
    m_DetachedLink = 0;
    if (m_HoverSocket)
    {
        const SocketRef &out = m_LinkFrom.Output ? m_LinkFrom : m_HoverSocket, &in = m_LinkFrom.Output ? m_HoverSocket : m_LinkFrom;
        const LinkStatus status = m_Document.CheckLink(graph, out.Node, out.Socket, in.Node, in.Socket);
        if (IsAllowed(status))
        {
            m_Document.AddLink(graph, out.Node, out.Socket, in.Node, in.Socket);
            Commit("接続");
            return;
        }
        Notify(LinkStatusText(status), true);
        if (detached)
            Commit("切断");
    }
    else if (detached)
        Commit("切断");
    else if (ImLengthSqr(ImVec2(mouse.x - m_DragStart.x, mouse.y - m_DragStart.y)) > 100) // 空白で離したら、つなげるノードの一覧を開く
        m_AddLink = m_LinkFrom, m_OpenAdd = true, m_AddPosition = mouse;
}

void GeometryNodeEditor::FinishCut()
{
    const auto cross = [](ImVec2 a, ImVec2 b, ImVec2 c, ImVec2 d) {
        const auto side = [](ImVec2 p, ImVec2 q, ImVec2 r) { return (q.x - p.x) * (r.y - p.y) - (q.y - p.y) * (r.x - p.x); };
        return side(a, b, c) * side(a, b, d) < 0 && side(c, d, a) * side(c, d, b) < 0;
    };
    std::vector<int> cut;
    for (const auto& l : Graph().Links)
    {
        const ImVec2 a = SocketPosition(l.FromNode, l.FromSocket, true), b = SocketPosition(l.ToNode, l.ToSocket, false);
        bool hit = false;
        for (int i = 0; i < 24 && !hit; ++i)
            for (size_t k = 0; k + 1 < m_CutPath.size() && !hit; ++k)
                hit = cross(LinkPoint(a, b, static_cast<float>(i) / 24), LinkPoint(a, b, static_cast<float>(i + 1) / 24), m_CutPath[k], m_CutPath[k + 1]);
        if (hit)
            cut.push_back(l.Id);
    }
    m_CutPath.clear();
    for (int id : cut)
        m_Document.RemoveLink(Graph().Id, id);
    if (!cut.empty())
        Commit("線の切断");
}

void GeometryNodeEditor::HandleShortcuts()
{
    if (!ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows) || ImGui::GetIO().WantTextInput || m_Mode != Mode::Idle)
        return;
    const auto key = [](ImGuiKeyChord chord) { return ImGui::Shortcut(chord, ImGuiInputFlags_RouteFocused); };
    if (key(ImGuiMod_Shift | ImGuiKey_A) || key(ImGuiKey_Space)) OpenAddMenu();
    if (key(ImGuiKey_Delete) || key(ImGuiKey_X)) DeleteSelected(false);
    if (key(ImGuiMod_Ctrl | ImGuiKey_Delete)) DeleteSelected(true);
    if (key(ImGuiMod_Ctrl | ImGuiKey_C)) CopySelected();
    if (key(ImGuiMod_Ctrl | ImGuiKey_X)) CopySelected(), DeleteSelected(false);
    if (key(ImGuiMod_Ctrl | ImGuiKey_V)) PasteClipboard();
    if (key(ImGuiMod_Shift | ImGuiKey_D) || key(ImGuiMod_Ctrl | ImGuiKey_D)) Duplicate();
    if (key(ImGuiMod_Ctrl | ImGuiKey_Z)) Undo();
    if (key(ImGuiMod_Ctrl | ImGuiKey_Y) || key(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_Z)) Redo();
    if (key(ImGuiKey_M)) ToggleMute();
    if (key(ImGuiKey_H)) ToggleCollapse();
    if (key(ImGuiKey_V)) ViewSelected();
    if (key(ImGuiKey_L)) AutoLayout();
    if (key(ImGuiKey_N)) ShowSidebar = !ShowSidebar;
    if (key(ImGuiKey_F)) Focus(true);
    if (key(ImGuiKey_Home)) Focus(false);
    if (key(ImGuiMod_Ctrl | ImGuiKey_J)) FrameSelection();
    if (key(ImGuiMod_Ctrl | ImGuiKey_G)) GroupSelected();
    if (key(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_G)) UngroupSelected();
    if (key(ImGuiKey_Tab))
    {
        const NodeData* n = Graph().Find(m_Active);
        if (n && n->Type == "group")
            EnterGroup();
        else
            ExitGroup();
    }
    if (key(ImGuiMod_Ctrl | ImGuiKey_A))
    {
        m_Selection.clear();
        for (const auto& n : Graph().Nodes)
            m_Selection.insert(n.Id);
    }
}

void GeometryNodeEditor::DrawMinimap(ImDrawList*)
{
    const auto& g = Graph();
    if (g.Nodes.size() < 6 || m_CanvasMax.x - m_CanvasMin.x < 420 || m_CanvasMax.y - m_CanvasMin.y < 260)
        return;
    ImVec4 r = NodesRect([](const NodeData&) { return true; });
    const Float2 a = ToCanvas(m_CanvasMin), b = ToCanvas(m_CanvasMax);
    if (a.x < r.x && a.y < r.y && b.x > r.z && b.y > r.w) // 全体が見えているときは要らない
        return;
    r = Union(r, ImVec4(a.x, a.y, b.x, b.y));
    const ImVec2 size(170, 110), max(m_CanvasMax.x - 10, m_CanvasMax.y - 10), min(max.x - size.x, max.y - size.y);
    const float scale = (std::min)((size.x - 8) / (r.z - r.x), (size.y - 8) / (r.w - r.y));
    const ImVec2 origin((min.x + max.x - (r.z - r.x) * scale) * 0.5f, (min.y + max.y - (r.w - r.y) * scale) * 0.5f);
    const auto map = [&](float x, float y) { return ImVec2(origin.x + (x - r.x) * scale, origin.y + (y - r.y) * scale); };
    ImGui::SetCursorScreenPos(min);
    ImGui::InvisibleButton("##minimap", size);
    if (ImGui::IsItemActive())
    {
        const ImVec2 m = ImGui::GetIO().MousePos;
        m_Pan = ImVec2((m_CanvasMax.x - m_CanvasMin.x) * 0.5f / m_Zoom - (r.x + (m.x - origin.x) / scale),
                       (m_CanvasMax.y - m_CanvasMin.y) * 0.5f / m_Zoom - (r.y + (m.y - origin.y) / scale));
    }
    ImDrawList* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(min, max, Design::WithAlpha(Design::Surface(1), 0.92f), 4);
    draw->AddRect(min, max, Design::Line(), 4);
    draw->PushClipRect(min, max, true);
    for (const auto& n : g.Nodes)
    {
        const ImVec4 q = NodeRect(n);
        const auto v = m_Views.find(n.Id);
        const ImVec2 lo = map(q.x, q.y), hi = map(q.z, q.w);
        const ImU32 color = n.Type == "frame" ? Design::WithAlpha(Design::Text(), 0.10f)
                                              : (m_Selection.count(n.Id) ? Design::Accent() : Design::Mix(v != m_Views.end() ? v->second.Color : Design::Muted(), IM_COL32_WHITE, 0.15f));
        draw->AddRectFilled(lo, ImMax(hi, ImVec2(lo.x + 1.5f, lo.y + 1.5f)), color, 1);
    }
    draw->AddRect(map(a.x, a.y), map(b.x, b.y), Design::Text(0.8f), 2);
    draw->PopClipRect();
}
