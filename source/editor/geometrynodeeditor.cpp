// Geometry Node Editor：文書・履歴・評価・編集操作。描画は geometrynodecanvas.cpp と geometrynodepanels.cpp
#include "geometrynodeeditorinternal.h"
#include <filesystem>
#include <fstream>

using namespace GeometryNodeEditorDetail;

GeometryNodeEditor::GeometryNodeEditor()
{
    New();
}
GeometryNodeEditor::~GeometryNodeEditor() = default;

GeoNodes::Graph& GeometryNodeEditor::Graph()
{
    GeoNodes::Graph* g = m_Document.FindGraph(m_GraphId);
    if (!g)
    {
        m_GraphId = m_Document.Root().Id, m_Trail.clear();
        g = &m_Document.Root();
    }
    return *g;
}
const GeoNodes::Graph& GeometryNodeEditor::Graph() const
{
    return const_cast<GeometryNodeEditor*>(this)->Graph();
}

uint64_t GeometryNodeEditor::Path64() const
{
    uint64_t path = 0;
    for (const auto& [graph, node] : m_Trail)
        path = EvalResult::ChildPath(path, node);
    return path;
}

// ================================================================ 文書と履歴
void GeometryNodeEditor::New()
{
    SetDocument(GeoNodes::Document::Create());
}

void GeometryNodeEditor::SetDocument(GeoNodes::Document document, const std::string& path)
{
    m_Document = std::move(document), m_Path = path;
    m_GraphId = m_Document.Root().Id, m_Trail.clear(), m_Selection.clear();
    m_Active = m_ViewerNode = 0, m_ViewerPath = 0;
    m_Revision = m_NextRevision++, m_SavedRevision = m_Revision, m_ViewRevision = 0;
    m_Snapshots = {{std::make_shared<const GeoNodes::Document>(m_Document), "開いた状態", m_Revision}};
    m_History = 0, m_NeedsEvaluation = true, m_FocusRequested = true, m_FocusSelected = false;
    m_Mode = Mode::Idle, m_EditedDuringItem = false;
    m_Result.reset();
}

bool GeometryNodeEditor::Open(const std::string& path, std::string& error)
{
    std::ifstream in(std::filesystem::path(std::u8string(path.begin(), path.end())), std::ios::binary);
    if (!in)
        return error = "ファイルを開けません: " + path, false;
    std::stringstream text;
    text << in.rdbuf();
    GeoNodes::Document d;
    if (!GeoNodes::Document::FromJson(text.str(), d, error))
        return false;
    const auto report = d.Sanitize();
    SetDocument(std::move(d), path);
    if (!report.empty())
        Notify("読み込み時に " + std::to_string(report.size()) + " 件を修正しました: " + report.front(), true);
    return true;
}

bool GeometryNodeEditor::Save(const std::string& path, std::string& error)
{
    const std::filesystem::path target(std::u8string(path.begin(), path.end()));
    std::error_code code;
    if (target.has_parent_path())
        std::filesystem::create_directories(target.parent_path(), code);
    // 途中で落ちても元のファイルを失わないよう、書き終えてから置き換える
    auto temporary = target;
    temporary += ".tmp";
    {
        std::ofstream out(temporary, std::ios::binary);
        out << m_Document.ToJson() << '\n';
        out.flush();
        if (!out)
            return error = "書き込めません: " + path, false;
    }
    std::filesystem::rename(temporary, target, code);
    if (code)
        return error = "保存先を置き換えられません: " + code.message(), false;
    m_Path = path, m_SavedRevision = m_Revision;
    Notify("保存しました");
    return true;
}

void GeometryNodeEditor::Touch(bool evaluate)
{
    m_Revision = m_NextRevision++;
    m_NeedsEvaluation |= evaluate;
}

void GeometryNodeEditor::Commit(const char* label, bool evaluate)
{
    Touch(evaluate);
    m_Snapshots.resize(m_History + 1);
    m_Snapshots.push_back({std::make_shared<const GeoNodes::Document>(m_Document), label, m_Revision});
    if (m_Snapshots.size() > 200)
        m_Snapshots.erase(m_Snapshots.begin());
    m_History = m_Snapshots.size() - 1;
}

void GeometryNodeEditor::Undo()
{
    if (!CanUndo())
        return;
    const std::string label = m_Snapshots[m_History--].Label;
    m_Document = *m_Snapshots[m_History].Doc, m_Revision = m_Snapshots[m_History].Revision;
    m_NeedsEvaluation = true, m_ViewRevision = 0;
    Notify("元に戻しました: " + label);
}
void GeometryNodeEditor::Redo()
{
    if (!CanRedo())
        return;
    m_Document = *m_Snapshots[++m_History].Doc, m_Revision = m_Snapshots[m_History].Revision;
    m_NeedsEvaluation = true, m_ViewRevision = 0;
    Notify("やり直しました: " + m_Snapshots[m_History].Label);
}

void GeometryNodeEditor::Notify(const std::string& text, bool error)
{
    m_Notice = text, m_NoticeError = error;
    m_NoticeUntil = (ImGui::GetCurrentContext() ? ImGui::GetTime() : 0) + (error ? 8 : 3);
}

// ================================================================ 評価
void GeometryNodeEditor::Tick(float deltaTime)
{
    if (Playing)
        Time += deltaTime;
    if (const auto result = m_Evaluator.Poll())
    {
        m_Result = result;
        if (m_Host.OnResult)
            m_Host.OnResult(result);
    }
    const bool animate = Playing && m_TimeDependent && !m_Evaluator.Busy();
    // つまみを動かしている間は実行中の計算を取り消さない（取り消し続けると結果が一度も出ない）
    const bool dragging = ImGui::GetCurrentContext() && ImGui::IsAnyMouseDown();
    if ((m_NeedsEvaluation && (!m_Evaluator.Busy() || !dragging)) || animate)
        Submit();
}

void GeometryNodeEditor::Submit()
{
    m_NeedsEvaluation = false, m_TimeDependent = false;
    for (const auto& g : m_Document.Graphs)
        for (const auto& n : g.Nodes)
            m_TimeDependent |= n.Type == "scene_time" || n.Type == "simulation_output";
    EvalSettings settings;
    settings.Time = Time, settings.Frame = static_cast<int>(Time * settings.FrameRate + 0.5), settings.Parameters = m_Parameters;
    settings.ViewerNode = m_ViewerNode, settings.ViewerPath = m_ViewerPath, settings.ViewerGraph = m_ViewerGraph;
    if (m_Host.PrepareSettings)
        m_Host.PrepareSettings(settings);
    m_Evaluator.Submit(std::make_shared<const GeoNodes::Document>(m_Document), std::move(settings), true);
}

// ================================================================ 編集操作
int GeometryNodeEditor::AddNode(const std::string& type, ImVec2 screen)
{
    const Float2 p = ToCanvas(screen);
    const std::string graph = Graph().Id;
    int id = 0;
    if (type == "repeat_output" || type == "simulation_output")
    {
        id = m_Document.AddZone(graph, type[0] == 's', p);
        m_Selection = {id, Graph().Find(id)->Pair};
    }
    else if (type.rfind("group:", 0) == 0) // 既存のグループを配置
    {
        const std::string target = type.substr(6);
        if (m_Document.GroupContains(target, graph))
        {
            Notify("グループの中に自分自身は置けません", true);
            return 0;
        }
        id = m_Document.AddNode(graph, "group", p);
        Graph().Find(id)->Group = target, m_Selection = {id};
    }
    else
        id = m_Document.AddNode(graph, type, p), m_Selection = {id};
    m_Active = id;
    PushRecent(type);
    return id;
}

void GeometryNodeEditor::PushRecent(const std::string& type)
{
    Recent.erase(std::remove(Recent.begin(), Recent.end(), type), Recent.end());
    Recent.push_front(type);
    if (Recent.size() > 8)
        Recent.pop_back();
}

void GeometryNodeEditor::ConnectNew(int id)
{
    const auto& g = Graph();
    const NodeData* n = g.Find(id);
    if (!n || !m_AddLink)
        return;
    if (n->Pair && m_AddLink.Output) // ゾーンは入口につなぐ
        n = g.Find(n->Pair);
    const auto sockets = NodeLibrary::Get().Sockets(m_Document, g, *n);
    for (const LinkStatus wanted : {LinkStatus::Ok, LinkStatus::Converts})
        for (const auto& s : m_AddLink.Output ? sockets.Inputs : sockets.Outputs)
        {
            const int from = m_AddLink.Output ? m_AddLink.Node : n->Id, to = m_AddLink.Output ? n->Id : m_AddLink.Node;
            const std::string out = m_AddLink.Output ? m_AddLink.Socket : s.Id, in = m_AddLink.Output ? s.Id : m_AddLink.Socket;
            if (m_Document.CheckLink(g.Id, from, out, to, in) == wanted)
            {
                m_Document.AddLink(g.Id, from, out, to, in);
                return;
            }
        }
}

void GeometryNodeEditor::InsertOnLink(int id, int linkId)
{
    const std::string graph = Graph().Id;
    LinkData link;
    for (const auto& l : Graph().Links)
        if (l.Id == linkId)
            link = l;
    if (!link.Id || link.FromNode == id || link.ToNode == id)
        return;
    const auto sockets = NodeLibrary::Get().Sockets(m_Document, Graph(), *Graph().Find(id));
    const GeoNodes::Document backup = m_Document;
    for (const auto& i : sockets.Inputs)
        for (const auto& o : sockets.Outputs)
        {
            m_Document.RemoveLink(graph, linkId);
            if (m_Document.AddLink(graph, link.FromNode, link.FromSocket, id, i.Id) && m_Document.AddLink(graph, id, o.Id, link.ToNode, link.ToSocket))
                return;
            m_Document = backup;
        }
}

void GeometryNodeEditor::DeleteSelected(bool reconnect)
{
    if (m_Selection.empty())
        return;
    m_Document.RemoveNodes(Graph().Id, {m_Selection.begin(), m_Selection.end()}, reconnect);
    m_Selection.clear();
    Commit(reconnect ? "つないだまま削除" : "ノードの削除");
}

void GeometryNodeEditor::CopySelected()
{
    if (m_Selection.empty())
        return;
    m_Clipboard = m_Document.Copy(Graph().Id, {m_Selection.begin(), m_Selection.end()});
    Notify(std::to_string(m_Clipboard.Nodes.size()) + " 個のノードをコピーしました");
}

void GeometryNodeEditor::PasteClipboard()
{
    if (m_Clipboard.Nodes.empty())
        return;
    Float2 lo{FLT_MAX, FLT_MAX};
    for (const auto& n : m_Clipboard.Nodes)
        lo = {(std::min)(lo.x, n.Position.x), (std::min)(lo.y, n.Position.y)};
    const ImVec2 center((m_CanvasMin.x + m_CanvasMax.x) * 0.5f, (m_CanvasMin.y + m_CanvasMax.y) * 0.5f);
    const Float2 at = ToCanvas(m_CanvasHovered ? ImGui::GetIO().MousePos : center);
    const auto created = m_Document.Paste(Graph().Id, m_Clipboard, {at.x - lo.x, at.y - lo.y});
    m_Selection = {created.begin(), created.end()};
    m_Active = created.empty() ? 0 : created.front();
    Commit("貼り付け");
}

void GeometryNodeEditor::Duplicate()
{
    if (m_Selection.empty())
        return;
    const auto created = m_Document.Paste(Graph().Id, m_Document.Copy(Graph().Id, {m_Selection.begin(), m_Selection.end()}), {28, 28});
    m_Selection = {created.begin(), created.end()};
    m_Active = created.empty() ? 0 : created.front();
    Commit("複製");
}

void GeometryNodeEditor::ToggleMute()
{
    const NodeData* first = m_Selection.empty() ? nullptr : Graph().Find(*m_Selection.begin());
    if (!first)
        return;
    const bool muted = !first->Muted;
    for (int id : m_Selection)
        if (NodeData* n = Graph().Find(id))
            n->Muted = muted;
    Commit(muted ? "ミュート" : "ミュート解除");
}

void GeometryNodeEditor::ToggleCollapse()
{
    const NodeData* first = m_Selection.empty() ? nullptr : Graph().Find(*m_Selection.begin());
    if (!first)
        return;
    const bool collapsed = !first->Collapsed;
    for (int id : m_Selection)
        if (NodeData* n = Graph().Find(id))
            n->Collapsed = collapsed;
    Commit(collapsed ? "折りたたみ" : "展開", false);
}

void GeometryNodeEditor::FrameSelection()
{
    std::vector<int> members;
    for (int id : m_Selection)
        if (const NodeData* n = Graph().Find(id); n && n->Type != "frame")
            members.push_back(id);
    if (members.empty())
        return Notify("フレームで囲むノードを選んでください");
    const int frame = m_Document.AddNode(Graph().Id, "frame", Graph().Find(members[0])->Position);
    for (int id : members)
        Graph().Find(id)->Parent = frame;
    Select(frame);
    Commit("フレームで囲む", false);
}

void GeometryNodeEditor::GroupSelected()
{
    std::string error;
    const int node = m_Document.MakeGroup(Graph().Id, {m_Selection.begin(), m_Selection.end()}, "Group", error);
    if (!node)
        return Notify(error, true);
    Select(node);
    Commit("グループ化");
}

void GeometryNodeEditor::UngroupSelected()
{
    std::string error;
    bool any = false;
    for (int id : std::vector<int>(m_Selection.begin(), m_Selection.end()))
        any |= m_Document.Ungroup(Graph().Id, id, error);
    if (!any)
        return Notify(error.empty() ? "グループを選んでください" : error, true);
    m_Selection.clear();
    Commit("グループ解除");
}

void GeometryNodeEditor::EnterGroup()
{
    const NodeData* n = Graph().Find(m_Active);
    if (!n || n->Type != "group" || !m_Document.FindGraph(n->Group))
        return;
    m_Trail.emplace_back(m_GraphId, n->Id);
    m_GraphId = n->Group, m_Selection.clear(), m_Active = 0;
    m_ViewRevision = 0, m_FocusRequested = true, m_FocusSelected = false;
}

void GeometryNodeEditor::ExitGroup()
{
    if (m_Trail.empty())
        return;
    const auto [graph, node] = m_Trail.back();
    m_Trail.pop_back();
    m_GraphId = graph;
    Select(node);
    m_ViewRevision = 0, m_FocusRequested = true, m_FocusSelected = false;
}

void GeometryNodeEditor::AutoLayout()
{
    RebuildViews();
    auto& g = Graph();
    const bool all = m_Selection.size() < 2;
    std::vector<int> ids;
    for (const auto& n : g.Nodes)
        if (n.Type != "frame" && (all || m_Selection.count(n.Id)))
            ids.push_back(n.Id);
    if (ids.empty())
        return;
    const std::set<int> members(ids.begin(), ids.end());
    std::map<int, std::vector<int>> next, previous;
    for (const auto& l : g.Links)
        if (members.count(l.FromNode) && members.count(l.ToNode))
            next[l.FromNode].push_back(l.ToNode), previous[l.ToNode].push_back(l.FromNode);

    // 右端（出力側）からの最長距離を列番号にする。長い鎖でも再帰しないよう、下流が決まったものから処理する
    std::map<int, int> column, waiting;
    std::vector<int> ready;
    for (int id : ids)
        if ((waiting[id] = static_cast<int>(next[id].size())) == 0)
            ready.push_back(id);
    while (!ready.empty())
    {
        const int id = ready.back();
        ready.pop_back();
        for (int from : previous[id])
        {
            column[from] = (std::max)(column[from], column[id] + 1);
            if (--waiting[from] == 0)
                ready.push_back(from);
        }
    }
    std::map<int, std::vector<int>> columns;
    std::map<int, float> center;
    float right = -FLT_MAX, middle = 0;
    for (int id : ids)
    {
        const NodeData& n = *g.Find(id);
        columns[column[id]].push_back(id);
        center[id] = n.Position.y;
        right = (std::max)(right, n.Position.x + m_Views[id].Width), middle += n.Position.y / static_cast<float>(ids.size());
    }
    // 縦の並びは、つながる相手の平均の高さに合わせて数回ならす
    constexpr float kGapY = 26, kGapX = 64;
    for (int pass = 0; pass < 6; ++pass)
        for (auto& [index, list] : columns)
        {
            for (int id : list)
            {
                const auto& around = pass % 2 ? previous[id] : next[id];
                float sum = 0;
                for (int o : around)
                    sum += center[o];
                if (!around.empty())
                    center[id] = sum / static_cast<float>(around.size());
            }
            std::stable_sort(list.begin(), list.end(), [&](int a, int b) { return center[a] < center[b]; });
            float total = 0, mean = 0;
            for (int id : list)
                total += m_Views[id].Height + kGapY, mean += center[id] / static_cast<float>(list.size());
            float y = mean - total * 0.5f;
            for (int id : list)
                center[id] = y + m_Views[id].Height * 0.5f, y += m_Views[id].Height + kGapY;
        }
    float x = right;
    for (auto& [index, list] : columns)
    {
        float width = 0;
        for (int id : list)
            width = (std::max)(width, m_Views[id].Width);
        x -= width;
        for (int id : list)
            g.Find(id)->Position = {x, middle + center[id] - m_Views[id].Height * 0.5f};
        x -= kGapX;
    }
    Commit("自動整列", false);
    Focus(!all);
}

void GeometryNodeEditor::Focus(bool selectedOnly)
{
    m_FocusRequested = true, m_FocusSelected = selectedOnly;
}

void GeometryNodeEditor::LinkViewerGeometry(int source, int viewer)
{
    // 値を見るには、値を置く要素が要る。この値を使っている側で、最初に頂点か点を持つ結果を選ぶ
    const std::string graph = Graph().Id;
    std::vector<int> queue{source};
    std::set<int> seen{source};
    for (size_t i = 0; i < queue.size(); ++i)
    {
        const NodeData* n = Graph().Find(queue[i]);
        const NodeReport* report = n && m_Result ? m_Result->Report(Path64(), n->Id) : nullptr;
        if (report && (report->Stats.Vertices || report->Stats.Points))
            for (const auto& o : NodeLibrary::Get().Sockets(m_Document, Graph(), *n).Outputs)
                if (IsGeometry(o.Type) && m_Document.AddLink(graph, n->Id, o.Id, viewer, "geometry"))
                    return;
        for (const auto& l : Graph().Links)
            if (l.FromNode == queue[i] && l.ToNode != viewer && seen.insert(l.ToNode).second)
                queue.push_back(l.ToNode);
    }
}

void GeometryNodeEditor::ViewSelected()
{
    const std::string graph = Graph().Id;
    const NodeData* n = Graph().Find(m_Active);
    m_NeedsEvaluation = true;
    if (!n || m_Selection.empty() || n->Type == "group_output" || n->Type == "frame")
    {
        m_ViewerNode = 0; // 何も選ばずに実行したら解除
        return;
    }
    if (n->Type == "viewer")
    {
        m_ViewerNode = n->Id, m_ViewerPath = Path64(), m_ViewerGraph = graph;
        return;
    }
    const int source = n->Id;
    const auto sockets = NodeLibrary::Get().Sockets(m_Document, Graph(), *n);
    int viewer = 0;
    for (const auto& other : Graph().Nodes)
        if (other.Type == "viewer")
            viewer = other.Id;
    if (!viewer)
        viewer = m_Document.AddNode(graph, "viewer", {n->Position.x + kNodeWidth + 60, n->Position.y - 90});
    std::string geometry, value;
    SocketType type = SocketType::Float;
    for (const auto& o : sockets.Outputs)
        if (IsGeometry(o.Type) && geometry.empty())
            geometry = o.Id;
        else if (IsNumeric(o.Type) && value.empty())
            value = o.Id, type = o.Type;
    if (!geometry.empty())
    {
        m_Document.AddLink(graph, source, geometry, viewer, "geometry");
        if (const LinkData* old = Graph().InputLink(viewer, "value")) // 前に見ていた値を残さない
            m_Document.RemoveLink(graph, old->Id);
    }
    else if (!value.empty()) // 値だけのノードは、つながっている形状の上で見る
    {
        Graph().Find(viewer)->Properties["type"].Number = type == SocketType::Vector ? 1 : (type == SocketType::Color ? 2 : 0);
        m_Document.AddLink(graph, source, value, viewer, "value");
        if (!Graph().InputLink(viewer, "geometry"))
            LinkViewerGeometry(source, viewer);
    }
    m_ViewerNode = viewer, m_ViewerPath = Path64(), m_ViewerGraph = graph;
    Commit("Viewer につなぐ");
}

void GeometryNodeEditor::OpenAddMenu()
{
    m_OpenAdd = true, m_AddLink = {};
    m_AddPosition = m_CanvasHovered ? ImGui::GetIO().MousePos : ImVec2((m_CanvasMin.x + m_CanvasMax.x) * 0.5f, (m_CanvasMin.y + m_CanvasMax.y) * 0.5f);
}
