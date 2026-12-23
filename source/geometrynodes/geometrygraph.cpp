#include "geometrygraph.h"
#include "graphevaluator.h"
#include <json/json.h>
#include <set>
#include <sstream>

namespace GeoNodes
{
    NodeData* Graph::Find(int id)
    {
        for (auto& n : Nodes)
            if (n.Id == id)
                return &n;
        return nullptr;
    }
    const NodeData* Graph::Find(int id) const { return const_cast<Graph*>(this)->Find(id); }
    const LinkData* Graph::InputLink(int node, const std::string& socket) const
    {
        for (const auto& l : Links)
            if (l.ToNode == node && l.ToSocket == socket)
                return &l;
        return nullptr;
    }

    const char* LinkStatusText(LinkStatus s)
    {
        switch (s)
        {
            case LinkStatus::Ok: return "接続できます";
            case LinkStatus::Converts: return "型を自動変換して接続します";
            case LinkStatus::TypeMismatch: return "型が合いません";
            case LinkStatus::FieldToSingle: return "このソケットは要素ごとの値（Field）を受け取れません";
            case LinkStatus::Cycle: return "循環参照になります";
            case LinkStatus::SameNode: return "同じノードには接続できません";
            default: return "ゾーンの中の値は、ゾーンの出力ノードを通してください";
        }
    }

    LinkStatus CompareTypes(SocketType from, SocketType to)
    {
        if (from == to || from == SocketType::Any || to == SocketType::Any)
            return LinkStatus::Ok;
        if (IsGeometry(from) && IsGeometry(to))
            return to == SocketType::Geometry || from == SocketType::Geometry ? LinkStatus::Ok : LinkStatus::TypeMismatch;
        if (IsNumeric(from) && IsNumeric(to))
            return LinkStatus::Converts;
        return LinkStatus::TypeMismatch;
    }

    Document Document::Create()
    {
        Document d;
        Graph g;
        g.Id = "main", g.Name = "Geometry Graph";
        g.Inputs.push_back({"geometry", "Geometry", SocketType::Geometry, {}, 0, 0});
        g.Outputs.push_back({"geometry", "Geometry", SocketType::Geometry, {}, 0, 0});
        d.Graphs.push_back(std::move(g));
        d.AddNode("main", "group_input", {-300, 0});
        d.AddNode("main", "group_output", {400, 0});
        return d;
    }

    Graph* Document::FindGraph(const std::string& id)
    {
        if (id.empty() && !Graphs.empty())
            return &Graphs.front();
        for (auto& g : Graphs)
            if (g.Id == id)
                return &g;
        return nullptr;
    }
    const Graph* Document::FindGraph(const std::string& id) const { return const_cast<Document*>(this)->FindGraph(id); }

    int Document::AddNode(const std::string& graph, const std::string& type, Float2 position)
    {
        Graph* g = FindGraph(graph);
        if (!g || !NodeLibrary::Get().Find(type))
            return 0;
        NodeData n;
        n.Id = g->NextId++, n.Type = type, n.Position = position;
        if (type == "frame")
            n.Width = 420, n.Height = 260;
        for (const auto& p : NodeLibrary::Get().Find(type)->Properties)
            n.Properties[p.Id] = p.Default;
        g->Nodes.push_back(std::move(n));
        return g->Nodes.back().Id;
    }

    int Document::AddZone(const std::string& graph, bool simulation, Float2 position)
    {
        const std::string prefix = simulation ? "simulation" : "repeat";
        const int in = AddNode(graph, prefix + "_input", position);
        const int out = AddNode(graph, prefix + "_output", {position.x + 420, position.y});
        Graph* g = FindGraph(graph);
        if (!in || !out)
            return 0;
        g->Find(in)->Pair = out, g->Find(out)->Pair = in;
        g->Find(out)->Items.push_back({"geometry", "Geometry", SocketType::Geometry, {}, 0, 0});
        AddLink(graph, in, "geometry", out, "geometry");
        return out;
    }

    namespace
    {
        using Adjacency = std::unordered_map<int, std::vector<int>>;

        Adjacency Downstream(const Graph& g)
        {
            Adjacency next;
            for (const auto& l : g.Links)
                next[l.FromNode].push_back(l.ToNode);
            return next;
        }
        std::set<int> Reach(const Adjacency& next, int from)
        {
            std::set<int> seen;
            std::vector<int> stack{from};
            while (!stack.empty())
            {
                const int n = stack.back();
                stack.pop_back();
                if (!seen.insert(n).second)
                    continue;
                if (const auto it = next.find(n); it != next.end())
                    stack.insert(stack.end(), it->second.begin(), it->second.end());
            }
            return seen;
        }
    }

    LinkStatus Document::CheckLink(const std::string& graph, int fromNode, const std::string& fromSocket, int toNode,
                                   const std::string& toSocket) const
    {
        const Graph* g = FindGraph(graph);
        const NodeData *from = g ? g->Find(fromNode) : nullptr, *to = g ? g->Find(toNode) : nullptr;
        if (!from || !to)
            return LinkStatus::TypeMismatch;
        if (fromNode == toNode)
            return LinkStatus::SameNode;
        const auto& library = NodeLibrary::Get();
        const NodeSockets a = library.Sockets(*this, *g, *from), b = library.Sockets(*this, *g, *to);
        const SocketDecl* out = NodeLibrary::FindSocket(a.Outputs, fromSocket);
        const SocketDecl* in = NodeLibrary::FindSocket(b.Inputs, toSocket);
        if (!out || !in)
            return LinkStatus::TypeMismatch;
        const LinkStatus type = CompareTypes(out->Type, in->Type);
        if (!IsAllowed(type))
            return type;
        const Adjacency next = Downstream(*g);
        if (Reach(next, toNode).count(fromNode))
            return LinkStatus::Cycle;
        // ゾーン入力の下流は、ゾーン出力を通らずに外へ出られない
        for (const auto& zone : g->Nodes)
        {
            if (!zone.Pair || (zone.Type != "repeat_input" && zone.Type != "simulation_input"))
                continue;
            Adjacency inner = next;
            inner.erase(zone.Pair);
            if (fromNode == zone.Pair || toNode == zone.Pair || !Reach(inner, zone.Id).count(fromNode))
                continue;
            // つなぐ先の下流にゾーン出力があるか、まだ何にも続いていない（組み立て中の）ノードなら中とみなす
            const auto after = Reach(next, toNode);
            const bool ends = std::any_of(after.begin(), after.end(), [&](int id) {
                const NodeData* n = g->Find(id);
                return n && (n->Type == "group_output" || (n->Type.ends_with("_output") && id != zone.Pair && n->Pair));
            });
            if (!after.count(zone.Pair) && ends)
                return LinkStatus::ZoneCrossing;
        }
        if (IsNumeric(in->Type) && in->Use == SocketUse::Single && FieldAnalysis(*this, *g).IsField(fromNode, fromSocket))
            return LinkStatus::FieldToSingle;
        return type;
    }

    int Document::AddLink(const std::string& graph, int fromNode, const std::string& fromSocket, int toNode,
                          const std::string& toSocket)
    {
        Graph* g = FindGraph(graph);
        if (!g || !IsAllowed(CheckLink(graph, fromNode, fromSocket, toNode, toSocket)))
            return 0;
        const auto sockets = NodeLibrary::Get().Sockets(*this, *g, *g->Find(toNode));
        const SocketDecl* in = NodeLibrary::FindSocket(sockets.Inputs, toSocket);
        g->Links.erase(std::remove_if(g->Links.begin(), g->Links.end(),
                                      [&](const LinkData& l) {
                                          return l.ToNode == toNode && l.ToSocket == toSocket &&
                                                 (!in->Multi || (l.FromNode == fromNode && l.FromSocket == fromSocket));
                                      }),
                       g->Links.end());
        LinkData l;
        l.Id = g->NextId++, l.FromNode = fromNode, l.FromSocket = fromSocket, l.ToNode = toNode, l.ToSocket = toSocket;
        g->Links.push_back(l);
        return l.Id;
    }

    void Document::RemoveLink(const std::string& graph, int link)
    {
        if (Graph* g = FindGraph(graph))
            g->Links.erase(std::remove_if(g->Links.begin(), g->Links.end(), [&](const LinkData& l) { return l.Id == link; }),
                           g->Links.end());
    }

    void Document::RemoveNodes(const std::string& graph, std::vector<int> nodes, bool reconnect)
    {
        Graph* g = FindGraph(graph);
        if (!g)
            return;
        // ゾーンは対で消す
        for (size_t i = 0; i < nodes.size(); ++i)
            if (const NodeData* n = g->Find(nodes[i]); n && n->Pair && std::find(nodes.begin(), nodes.end(), n->Pair) == nodes.end())
                nodes.push_back(n->Pair);
        for (int id : nodes)
        {
            const NodeData* n = g->Find(id);
            if (!n)
                continue;
            if (reconnect)
            {
                // 最初の「型が合う入力の線」を出力側へ渡す
                const auto links = g->Links;
                const auto sockets = NodeLibrary::Get().Sockets(*this, *g, *n);
                for (const auto& out : links)
                {
                    if (out.FromNode != id)
                        continue;
                    const SocketDecl* o = NodeLibrary::FindSocket(sockets.Outputs, out.FromSocket);
                    for (const auto& i : sockets.Inputs)
                    {
                        const LinkData* in = g->InputLink(id, i.Id);
                        if (!o || !in || IsGeometry(i.Type) != IsGeometry(o->Type) || !IsAllowed(CompareTypes(i.Type, o->Type)))
                            continue;
                        const LinkData source = *in;
                        AddLink(graph, source.FromNode, source.FromSocket, out.ToNode, out.ToSocket);
                        break;
                    }
                }
            }
            g->Links.erase(std::remove_if(g->Links.begin(), g->Links.end(),
                                          [&](const LinkData& l) { return l.FromNode == id || l.ToNode == id; }),
                           g->Links.end());
            g->Nodes.erase(std::remove_if(g->Nodes.begin(), g->Nodes.end(), [&](const NodeData& x) { return x.Id == id; }),
                           g->Nodes.end());
            for (auto& other : g->Nodes)
                if (other.Parent == id)
                    other.Parent = 0;
        }
    }

    Graph Document::Copy(const std::string& graph, const std::vector<int>& nodes) const
    {
        Graph out;
        const Graph* g = FindGraph(graph);
        if (!g)
            return out;
        std::set<int> ids(nodes.begin(), nodes.end());
        for (int id : nodes)
            if (const NodeData* n = g->Find(id); n && n->Pair)
                ids.insert(n->Pair);
        for (const auto& n : g->Nodes)
            if (ids.count(n.Id))
                out.Nodes.push_back(n);
        for (const auto& l : g->Links)
            if (ids.count(l.ToNode) && ids.count(l.FromNode))
                out.Links.push_back(l);
        return out;
    }

    std::vector<int> Document::Paste(const std::string& graph, const Graph& clipboard, Float2 offset)
    {
        std::vector<int> created;
        Graph* g = FindGraph(graph);
        if (!g)
            return created;
        std::map<int, int> ids;
        for (const auto& n : clipboard.Nodes)
        {
            if (n.Type == "group" && (!FindGraph(n.Group) || n.Group == g->Id || GroupContains(n.Group, g->Id)))
                continue;
            ids[n.Id] = g->NextId++;
        }
        for (const auto& n : clipboard.Nodes)
        {
            if (!ids.count(n.Id))
                continue;
            NodeData copy = n;
            copy.Id = ids[n.Id];
            copy.Position = {n.Position.x + offset.x, n.Position.y + offset.y};
            copy.Pair = n.Pair && ids.count(n.Pair) ? ids[n.Pair] : 0;
            copy.Parent = n.Parent && ids.count(n.Parent) ? ids[n.Parent] : 0;
            created.push_back(copy.Id);
            g->Nodes.push_back(std::move(copy));
        }
        for (const auto& l : clipboard.Links)
            if (ids.count(l.FromNode) && ids.count(l.ToNode))
                g->Links.push_back({g->NextId++, ids[l.FromNode], ids[l.ToNode], l.FromSocket, l.ToSocket});
        return created;
    }

    bool Document::GroupContains(const std::string& group, const std::string& target) const
    {
        if (group == target)
            return true;
        std::set<std::string> seen;
        std::vector<std::string> stack{group};
        while (!stack.empty())
        {
            const std::string id = stack.back();
            stack.pop_back();
            if (!seen.insert(id).second)
                continue;
            if (id == target)
                return true;
            if (const Graph* g = FindGraph(id))
                for (const auto& n : g->Nodes)
                    if (n.Type == "group")
                        stack.push_back(n.Group);
        }
        return false;
    }

    int Document::MakeGroup(const std::string& graph, const std::vector<int>& selection, const std::string& name, std::string& error)
    {
        Graph* g = FindGraph(graph);
        std::set<int> ids;
        Float2 center;
        for (int id : selection)
        {
            const NodeData* n = g ? g->Find(id) : nullptr;
            if (!n || n->Type == "group_input" || n->Type == "group_output")
                continue;
            ids.insert(id);
            if (n->Pair)
                ids.insert(n->Pair);
        }
        if (ids.empty())
            return error = "グループにできるノードが選ばれていません", 0;
        // 選択の外を通って戻ってくる経路があると、まとめたときに循環する
        const Adjacency next = Downstream(*g);
        for (const auto& l : g->Links)
            if (ids.count(l.FromNode) && !ids.count(l.ToNode))
                for (int reached : Reach(next, l.ToNode))
                    if (ids.count(reached))
                        return error = "選択の外のノードを経由してつながっているため、グループにすると循環します", 0;

        Graph group;
        int serial = 1;
        do
            group.Id = "group" + std::to_string(serial++);
        while (FindGraph(group.Id));
        group.Name = name.empty() ? "Group" : name;
        Float2 lo{1e9f, 1e9f}, hi{-1e9f, -1e9f};
        for (const auto& n : g->Nodes)
            if (ids.count(n.Id))
            {
                lo = {(std::min)(lo.x, n.Position.x), (std::min)(lo.y, n.Position.y)};
                hi = {(std::max)(hi.x, n.Position.x), (std::max)(hi.y, n.Position.y)};
                NodeData copy = n;
                if (!ids.count(copy.Parent))
                    copy.Parent = 0;
                group.Nodes.push_back(copy);
                group.NextId = (std::max)(group.NextId, n.Id + 1);
            }
        center = {(lo.x + hi.x) * 0.5f, (lo.y + hi.y) * 0.5f};
        const auto links = g->Links;
        for (const auto& l : links)
            group.NextId = (std::max)(group.NextId, l.Id + 1);
        NodeData input, output;
        input.Id = group.NextId++, input.Type = "group_input", input.Position = {lo.x - 260, lo.y};
        output.Id = group.NextId++, output.Type = "group_output", output.Position = {hi.x + 300, lo.y};

        struct Outer
        {
            int Node;
            std::string Socket, Port;
        };
        std::vector<Outer> sources, targets; // グループの入力 / 出力になる線
        const auto& library = NodeLibrary::Get();
        const auto uniqueId = [](const std::vector<InterfaceSocket>& list, std::string id) {
            const std::string stem = id;
            for (int k = 2; std::any_of(list.begin(), list.end(), [&](const auto& s) { return s.Id == id; }); ++k)
                id = stem + std::to_string(k);
            return id;
        };
        for (const auto& l : links)
        {
            const bool from = ids.count(l.FromNode) != 0, to = ids.count(l.ToNode) != 0;
            if (from && to)
                group.Links.push_back(l);
            else if (to)
            {
                std::string port;
                for (const auto& s : sources)
                    if (s.Node == l.FromNode && s.Socket == l.FromSocket)
                        port = s.Port;
                if (port.empty())
                {
                    const NodeData* n = g->Find(l.ToNode);
                    const auto sockets = library.Sockets(*this, *g, *n);
                    const SocketDecl* d = NodeLibrary::FindSocket(sockets.Inputs, l.ToSocket);
                    if (!d)
                        continue;
                    port = uniqueId(group.Inputs, l.ToSocket);
                    const auto value = n->Inputs.find(l.ToSocket);
                    group.Inputs.push_back({port, d->Name, d->Type, value != n->Inputs.end() ? value->second : d->Default, d->Min, d->Max});
                    sources.push_back({l.FromNode, l.FromSocket, port});
                }
                group.Links.push_back({group.NextId++, input.Id, l.ToNode, port, l.ToSocket});
            }
            else if (from)
            {
                std::string port;
                for (const auto& in : group.Links)
                    if (in.ToNode == output.Id && in.FromNode == l.FromNode && in.FromSocket == l.FromSocket)
                        port = in.ToSocket;
                if (port.empty())
                {
                    const auto sockets = library.Sockets(*this, *g, *g->Find(l.FromNode));
                    const SocketDecl* d = NodeLibrary::FindSocket(sockets.Outputs, l.FromSocket);
                    if (!d)
                        continue;
                    port = uniqueId(group.Outputs, l.FromSocket);
                    group.Outputs.push_back({port, d->Name, d->Type, {}, 0, 0});
                    group.Links.push_back({group.NextId++, l.FromNode, output.Id, l.FromSocket, port});
                }
                targets.push_back({l.ToNode, l.ToSocket, port});
            }
        }
        group.Nodes.push_back(input), group.Nodes.push_back(output);
        const std::string groupId = group.Id;
        const std::string owner = g->Id;
        // 対のゾーンも含めて元のノードを消し、group ノードへつなぎ直す
        RemoveNodes(owner, std::vector<int>(ids.begin(), ids.end()));
        Graphs.push_back(std::move(group));
        g = FindGraph(owner); // push_back で参照が無効になる
        const int node = AddNode(owner, "group", center);
        g->Find(node)->Group = groupId;
        for (const auto& s : sources)
            g->Links.push_back({g->NextId++, s.Node, node, s.Socket, s.Port});
        for (const auto& t : targets)
            g->Links.push_back({g->NextId++, node, t.Node, t.Port, t.Socket});
        return node;
    }

    bool Document::Ungroup(const std::string& graph, int nodeId, std::string& error)
    {
        Graph* g = FindGraph(graph);
        const NodeData* node = g ? g->Find(nodeId) : nullptr;
        const Graph* source = node && node->Type == "group" ? FindGraph(node->Group) : nullptr;
        if (!source)
            return error = "グループノードではありません", false;
        const Graph group = *source;
        const NodeData instance = *node;
        const auto links = g->Links;
        Graph inner;
        std::set<int> inputs, outputs;
        for (const auto& n : group.Nodes)
            if (n.Type == "group_input")
                inputs.insert(n.Id);
            else if (n.Type == "group_output")
                outputs.insert(n.Id);
            else
                inner.Nodes.push_back(n);
        for (const auto& l : group.Links)
            if (!inputs.count(l.FromNode) && !outputs.count(l.ToNode))
                inner.Links.push_back(l);
        Float2 lo{1e9f, 1e9f};
        for (const auto& n : inner.Nodes)
            lo = {(std::min)(lo.x, n.Position.x), (std::min)(lo.y, n.Position.y)};
        const auto created = Paste(graph, inner, {instance.Position.x - lo.x, instance.Position.y - lo.y});
        std::map<int, int> ids;
        for (size_t i = 0; i < created.size(); ++i)
            ids[inner.Nodes[i].Id] = created[i];
        for (const auto& l : group.Links)
        {
            if (inputs.count(l.FromNode) && ids.count(l.ToNode))
            {
                const auto outer = std::find_if(links.begin(), links.end(), [&](const LinkData& o) { return o.ToNode == nodeId && o.ToSocket == l.FromSocket; });
                if (outer != links.end())
                    g->Links.push_back({g->NextId++, outer->FromNode, ids[l.ToNode], outer->FromSocket, l.ToSocket});
                else // 線が無ければ、group ノードに設定されていた値を写す
                {
                    SocketValue value;
                    for (const auto& i : group.Inputs)
                        if (i.Id == l.FromSocket)
                            value = i.Default;
                    if (const auto it = instance.Inputs.find(l.FromSocket); it != instance.Inputs.end())
                        value = it->second;
                    g->Find(ids[l.ToNode])->Inputs[l.ToSocket] = value;
                }
            }
            if (outputs.count(l.ToNode) && ids.count(l.FromNode))
                for (const auto& o : links)
                    if (o.FromNode == nodeId && o.FromSocket == l.ToSocket)
                        g->Links.push_back({g->NextId++, ids[l.FromNode], o.ToNode, l.FromSocket, o.ToSocket});
        }
        RemoveNodes(graph, {nodeId});
        return true;
    }

    // ============================================================ JSON
    namespace
    {
        Json::Value ToJsonValue(const SocketValue& v)
        {
            Json::Value j;
            if (!v.Text.empty())
                j["text"] = v.Text;
            for (float f : {v.Number.x, v.Number.y, v.Number.z, v.Number.w})
                j["v"].append(f);
            return j;
        }
        SocketValue SocketFromJson(const Json::Value& j)
        {
            SocketValue v;
            v.Text = j.get("text", "").asString();
            const auto& a = j["v"];
            if (a.isArray() && a.size() == 4)
                v.Number = {a[0].asFloat(), a[1].asFloat(), a[2].asFloat(), a[3].asFloat()};
            return v;
        }
        Json::Value InterfaceToJson(const std::vector<InterfaceSocket>& list)
        {
            Json::Value out(Json::arrayValue);
            for (const auto& s : list)
            {
                Json::Value j;
                j["id"] = s.Id, j["name"] = s.Name, j["type"] = TypeName(s.Type), j["default"] = ToJsonValue(s.Default);
                j["min"] = s.Min, j["max"] = s.Max;
                out.append(j);
            }
            return out;
        }
        SocketType TypeFromName(const std::string& name)
        {
            for (int i = 0; i < static_cast<int>(SocketType::Count); ++i)
                if (name == TypeName(static_cast<SocketType>(i)))
                    return static_cast<SocketType>(i);
            return SocketType::Any;
        }
        std::vector<InterfaceSocket> InterfaceFromJson(const Json::Value& list)
        {
            std::vector<InterfaceSocket> out;
            for (const auto& j : list)
                out.push_back({j["id"].asString(), j["name"].asString(), TypeFromName(j["type"].asString()),
                               SocketFromJson(j["default"]), j.get("min", -10000.0f).asFloat(), j.get("max", 10000.0f).asFloat()});
            return out;
        }
    }

    std::string Document::ToJson() const
    {
        Json::Value root;
        root["format"] = "RenderingProject.GeometryGraph";
        root["version"] = kVersion;
        root["graphs"] = Json::Value(Json::arrayValue);
        for (const auto& g : Graphs)
        {
            Json::Value jg;
            jg["id"] = g.Id, jg["name"] = g.Name, jg["nextId"] = g.NextId;
            jg["inputs"] = InterfaceToJson(g.Inputs), jg["outputs"] = InterfaceToJson(g.Outputs);
            jg["nodes"] = Json::Value(Json::arrayValue), jg["links"] = Json::Value(Json::arrayValue);
            for (const auto& n : g.Nodes)
            {
                Json::Value j;
                j["id"] = n.Id, j["type"] = n.Type, j["x"] = n.Position.x, j["y"] = n.Position.y;
                if (!n.Label.empty()) j["label"] = n.Label;
                if (n.Width != 0) j["width"] = n.Width;
                if (n.Height != 0) j["height"] = n.Height;
                if (n.Muted) j["muted"] = true;
                if (n.Collapsed) j["collapsed"] = true;
                if (n.Parent) j["parent"] = n.Parent;
                if (n.Pair) j["pair"] = n.Pair;
                if (!n.Group.empty()) j["group"] = n.Group;
                if (!n.Items.empty()) j["items"] = InterfaceToJson(n.Items);
                for (const auto& [key, p] : n.Properties)
                {
                    Json::Value& jp = j["properties"][key];
                    jp["n"] = p.Number;
                    if (!p.Text.empty()) jp["text"] = p.Text;
                    for (float f : p.Points)
                        jp["points"].append(f);
                }
                for (const auto& [key, v] : n.Inputs)
                    j["values"][key] = ToJsonValue(v);
                jg["nodes"].append(j);
            }
            for (const auto& l : g.Links)
            {
                Json::Value j;
                j["id"] = l.Id, j["from"] = l.FromNode, j["out"] = l.FromSocket, j["to"] = l.ToNode, j["in"] = l.ToSocket;
                jg["links"].append(j);
            }
            root["graphs"].append(jg);
        }
        Json::StreamWriterBuilder writer;
        writer["indentation"] = " ";
        writer["emitUTF8"] = true;
        return Json::writeString(writer, root);
    }

    bool Document::FromJson(const std::string& text, Document& out, std::string& error)
    {
        Json::Value root;
        Json::CharReaderBuilder reader;
        std::istringstream stream(text);
        // jsoncpp は型が違う読み出しで例外を投げる。壊れたファイルで落ちないようここで受け止める
        try
        {
            if (!Json::parseFromStream(reader, stream, &root, &error))
                return false;
            if (!root.isObject() || root.get("format", "").asString() != "RenderingProject.GeometryGraph")
                return error = "Geometry Graph のファイルではありません", false;
            const int version = root.get("version", 0).asInt();
            if (version < 1 || version > kVersion)
                return error = "対応していないバージョンです: " + std::to_string(version), false;
            // 旧版からの変換はここに 1 段ずつ追加する（version 1 が最初の版）
            Document d;
            for (const auto& jg : root["graphs"])
            {
                Graph g;
                g.Id = jg["id"].asString(), g.Name = jg["name"].asString(), g.NextId = jg.get("nextId", 1).asInt();
                g.Inputs = InterfaceFromJson(jg["inputs"]), g.Outputs = InterfaceFromJson(jg["outputs"]);
                for (const auto& j : jg["nodes"])
                {
                    NodeData n;
                    n.Id = j["id"].asInt(), n.Type = j["type"].asString(), n.Label = j.get("label", "").asString();
                    n.Position = {j["x"].asFloat(), j["y"].asFloat()};
                    n.Width = j.get("width", 0).asFloat(), n.Height = j.get("height", 0).asFloat();
                    n.Muted = j.get("muted", false).asBool(), n.Collapsed = j.get("collapsed", false).asBool();
                    n.Parent = j.get("parent", 0).asInt(), n.Pair = j.get("pair", 0).asInt(), n.Group = j.get("group", "").asString();
                    n.Items = InterfaceFromJson(j["items"]);
                    if (const NodeDesc* desc = NodeLibrary::Get().Find(n.Type))
                        for (const auto& p : desc->Properties)
                            n.Properties[p.Id] = p.Default;
                    const auto& properties = j["properties"];
                    for (const auto& key : properties.getMemberNames())
                    {
                        Property p;
                        p.Number = properties[key].get("n", 0).asDouble(), p.Text = properties[key].get("text", "").asString();
                        for (const auto& f : properties[key]["points"])
                            p.Points.push_back(f.asFloat());
                        n.Properties[key] = p;
                    }
                    const auto& values = j["values"];
                    for (const auto& key : values.getMemberNames())
                        n.Inputs[key] = SocketFromJson(values[key]);
                    g.NextId = (std::max)(g.NextId, n.Id + 1);
                    g.Nodes.push_back(std::move(n));
                }
                for (const auto& j : jg["links"])
                {
                    g.Links.push_back({j["id"].asInt(), j["from"].asInt(), j["to"].asInt(), j["out"].asString(), j["in"].asString()});
                    g.NextId = (std::max)(g.NextId, g.Links.back().Id + 1);
                }
                d.Graphs.push_back(std::move(g));
            }
            if (d.Graphs.empty())
                return error = "グラフが含まれていません", false;
            out = std::move(d);
            return true;
        }
        catch (const std::exception& e)
        {
            error = std::string("ファイルの形式が正しくありません: ") + e.what();
            return false;
        }
    }

    std::vector<std::string> Document::Sanitize()
    {
        std::vector<std::string> report;
        for (auto& g : Graphs)
        {
            std::set<int> ids;
            g.Nodes.erase(std::remove_if(g.Nodes.begin(), g.Nodes.end(),
                                         [&](const NodeData& n) {
                                             if (n.Id <= 0 || ids.count(n.Id))
                                                 return report.push_back(g.Name + ": 重複したノード ID " + std::to_string(n.Id)), true;
                                             ids.insert(n.Id);
                                             if (!NodeLibrary::Get().Find(n.Type))
                                                 return report.push_back(g.Name + ": 不明なノード " + n.Type), true;
                                             if (n.Type == "group" && !FindGraph(n.Group))
                                                 return report.push_back(g.Name + ": 参照先の無いグループ " + n.Group), true;
                                             return false;
                                         }),
                          g.Nodes.end());
            for (auto& n : g.Nodes)
            {
                if (n.Pair && !g.Find(n.Pair))
                    n.Pair = 0;
                if (n.Parent && (!g.Find(n.Parent) || g.Find(n.Parent)->Type != "frame" || n.Parent == n.Id))
                    n.Parent = 0;
            }
        }
        for (auto& g : Graphs)
        {
            for (auto it = g.Nodes.begin(); it != g.Nodes.end();)
                if (it->Type == "group" && GroupContains(it->Group, g.Id))
                    report.push_back(g.Name + ": 自分自身を含むグループを外しました"), it = g.Nodes.erase(it);
                else
                    ++it;
            // 線は 1 本ずつ検査し直して追加する（型・循環・ソケット名の変更をまとめて確認できる）
            const auto links = std::move(g.Links);
            g.Links.clear();
            for (const auto& l : links)
            {
                const LinkStatus status = CheckLink(g.Id, l.FromNode, l.FromSocket, l.ToNode, l.ToSocket);
                if (IsAllowed(status))
                    g.Links.push_back(l);
                else
                    report.push_back(g.Name + ": 線を外しました（" + l.FromSocket + " → " + l.ToSocket + "、" + LinkStatusText(status) + "）");
            }
        }
        return report;
    }
}
