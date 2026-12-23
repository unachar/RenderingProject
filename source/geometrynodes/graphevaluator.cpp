#include "graphevaluator.h"
#include <set>
#include <utility>

namespace GeoNodes
{
    namespace
    {
        struct CancelledException
        {
        };

        uint64_t FieldHash(const FieldPtr& f) { return f ? f->Hash : 0; }

        Value MakeField(const FieldPtr& f)
        {
            Value v;
            v.Type = f->Type, v.Field = f, v.Hash = FieldHash(f);
            return v;
        }

        Value ConvertValue(const Value& v, SocketType to)
        {
            if (v.Type == to || to == SocketType::Any)
                return v;
            if (IsNumeric(to) && v.Field)
                return MakeField(Fields::Convert(v.Field, to));
            Value out = v;
            out.Type = to;
            return out;
        }

        Value DefaultValue(SocketType type, const SocketValue& value)
        {
            Value v;
            v.Type = type;
            if (IsNumeric(type))
            {
                Float4 n = value.Number;
                if (type == SocketType::Int)
                    n.x = std::floor(n.x + 0.5f);
                return MakeField(Fields::Constant(n, type));
            }
            v.Text = value.Text;
            v.Hash = Hasher{}.Add(value.Text).Value;
            if (IsGeometry(type))
            {
                static const GeometryPtr empty = std::make_shared<const GeometrySet>();
                v.Geometry = empty;
            }
            return v;
        }

        FieldPtr ImplicitField(const char* name)
        {
            const std::string n = name;
            if (n == "Position")
                return Fields::Position();
            if (n == "Normal")
                return Fields::Normal();
            if (n == "Index")
                return Fields::Index();
            return Fields::Id();
        }

        Value SocketDefault(const NodeData& node, const SocketDecl& decl)
        {
            const auto it = node.Inputs.find(decl.Id);
            if (decl.Implicit)
                return MakeField(ImplicitField(decl.Implicit));
            return DefaultValue(decl.Type, it != node.Inputs.end() ? it->second : decl.Default);
        }

        bool IsZoneOutput(const NodeData& n) { return n.Pair && (n.Type == "repeat_output" || n.Type == "simulation_output"); }
        bool IsZoneInput(const NodeData& n) { return n.Pair && (n.Type == "repeat_input" || n.Type == "simulation_input"); }

        // グラフ 1 つ分の検索表。1 回の評価の間だけ使う
        struct GraphIndex
        {
            const Graph* Source = nullptr;
            std::unordered_map<int, const NodeData*> Nodes;
            std::unordered_map<int, NodeSockets> Sockets;
            std::unordered_map<int, std::vector<const LinkData*>> Incoming;
            std::unordered_map<int, std::vector<int>> Outgoing;
            std::unordered_map<int, std::set<int>> ZoneBodies; // ゾーン入力 → 中のノード

            GraphIndex(const Document& document, const Graph& graph) : Source(&graph)
            {
                for (const auto& n : graph.Nodes)
                {
                    Nodes[n.Id] = &n;
                    Sockets.emplace(n.Id, NodeLibrary::Get().Sockets(document, graph, n));
                }
                for (const auto& l : graph.Links)
                    if (Nodes.count(l.FromNode) && Nodes.count(l.ToNode))
                        Incoming[l.ToNode].push_back(&l), Outgoing[l.FromNode].push_back(l.ToNode);
                for (const auto& n : graph.Nodes)
                    if (IsZoneInput(n))
                    {
                        auto& body = ZoneBodies[n.Id];
                        std::vector<int> stack{n.Id};
                        while (!stack.empty())
                        {
                            const int id = stack.back();
                            stack.pop_back();
                            if (id == n.Pair || !body.insert(id).second)
                                continue;
                            for (int next : Outgoing[id])
                                stack.push_back(next);
                        }
                    }
            }
            std::vector<const LinkData*> Links(int node, const std::string& socket) const
            {
                std::vector<const LinkData*> out;
                if (const auto it = Incoming.find(node); it != Incoming.end())
                    for (const LinkData* l : it->second)
                        if (l->ToSocket == socket)
                            out.push_back(l);
                return out;
            }
        };
    }

    // ============================================================ ExecContext
    GeometryPtr ExecContext::SharedGeometry(const char* id) const
    {
        const auto it = In.find(id);
        return it != In.end() && !it->second.empty() && it->second[0].Geometry ? it->second[0].Geometry
                                                                               : std::make_shared<const GeometrySet>();
    }
    GeometrySet ExecContext::Geometry(const char* id) const { return *SharedGeometry(id); }
    std::vector<GeometrySet> ExecContext::Geometries(const char* id) const
    {
        std::vector<GeometrySet> out;
        if (const auto it = In.find(id); it != In.end())
            for (const auto& v : it->second)
                if (v.Geometry)
                    out.push_back(*v.Geometry);
        return out;
    }
    FieldPtr ExecContext::Field(const char* id) const
    {
        const auto it = In.find(id);
        return it != In.end() && !it->second.empty() && it->second[0].Field ? it->second[0].Field : Fields::Constant(0.0f);
    }
    std::string ExecContext::Text(const char* id) const
    {
        const auto it = In.find(id);
        return it != In.end() && !it->second.empty() ? it->second[0].Text : std::string();
    }
    const Property& ExecContext::Property(const char* id) const
    {
        static const GeoNodes::Property empty;
        const auto it = Node.Properties.find(id);
        return it != Node.Properties.end() ? it->second : empty;
    }
    void ExecContext::Set(const char* id, GeometrySet geometry)
    {
        Value v;
        v.Type = SocketType::Geometry;
        v.Geometry = std::make_shared<const GeometrySet>(std::move(geometry));
        v.Hash = Hasher{}.Add(Key).Add(std::string(id)).Value; // 内容ではなく「どう作ったか」で識別する
        Out[id] = std::move(v);
    }
    void ExecContext::Set(const char* id, const FieldPtr& field) { Out[id] = MakeField(field); }
    void ExecContext::Set(const char* id, const std::string& text)
    {
        Value v;
        v.Type = SocketType::String, v.Text = text, v.Hash = Hasher{}.Add(text).Value;
        Out[id] = std::move(v);
    }

    // ============================================================ 1 回の評価
    class EvaluationRun
    {
      public:
        EvaluationRun(Evaluator& owner, const Document& document, const EvalSettings& settings, const std::atomic<bool>* cancel)
            : m_Owner(owner), m_Document(document), m_Settings(settings), m_Cancel(cancel)
        {
        }

        void Run(EvalResult& result)
        {
            m_Result = &result;
            Scope& root = NewScope(nullptr, m_Document.Root(), 0);
            root.Time = m_Settings.Time, root.Frame = m_Settings.Frame;
            for (const auto& i : m_Document.Root().Inputs)
            {
                const auto it = m_Settings.Parameters.find(i.Id);
                Value v = DefaultValue(i.Type, it != m_Settings.Parameters.end() ? it->second : i.Default);
                if (IsGeometry(i.Type) && m_Settings.InputGeometry)
                    v.Geometry = m_Settings.InputGeometry, v.Hash = Hasher{}.Add(m_Settings.InputGeometryRevision).Add(uint64_t{77}).Value;
                root.Inputs[i.Id] = v;
            }
            bool found = false;
            for (const auto& n : m_Document.Root().Nodes)
            {
                if (n.Type != "group_output" || found)
                    continue;
                found = true;
                EnsureInputs(root, n.Id);
                for (const auto& o : m_Document.Root().Outputs)
                {
                    const Value v = Input(root, n.Id, o.Id);
                    result.Outputs[o.Id] = v;
                    if (IsGeometry(o.Type) && v.Geometry && result.Geometry.Empty())
                        result.Geometry = *v.Geometry;
                }
            }
            if (!found)
                result.Messages.push_back({Message::Level::Warning, "Group Output ノードがありません"});
            if (m_Settings.ViewerNode)
            {
                const auto scope = m_Paths.find(m_Settings.ViewerPath);
                if (scope != m_Paths.end() && scope->second->Index->Nodes.count(m_Settings.ViewerNode))
                {
                    Ensure(*scope->second, m_Settings.ViewerNode);
                    const auto& out = scope->second->Memo[m_Settings.ViewerNode];
                    if (const auto it = out.find("geometry"); it != out.end() && it->second.Geometry)
                        result.Viewer = *it->second.Geometry, result.HasViewer = true;
                }
            }
        }

      private:
        struct Scope
        {
            Scope* Parent = nullptr; // ゾーンの反復だけが持つ（同じグラフの外側）
            const GraphIndex* Index = nullptr;
            uint64_t Path = 0;
            int Depth = 0;
            std::unordered_map<int, std::map<std::string, Value>> Memo;
            std::map<std::string, Value> Inputs; // group_input が返す値
            int ZoneInput = 0;
            const std::set<int>* Body = nullptr;
            std::map<std::string, Value> ZoneValues;
            double Time = 0;
            int Frame = 0;
        };

        Scope& NewScope(Scope* zoneParent, const Graph& graph, uint64_t path)
        {
            auto& index = m_Indices[&graph];
            if (!index)
                index = std::make_unique<GraphIndex>(m_Document, graph);
            auto scope = std::make_unique<Scope>();
            scope->Parent = zoneParent, scope->Index = index.get(), scope->Path = path;
            if (zoneParent)
                scope->Depth = zoneParent->Depth + 1, scope->Time = zoneParent->Time, scope->Frame = zoneParent->Frame;
            else
                m_Paths[path] = scope.get();
            m_Scopes.push_back(std::move(scope));
            return *m_Scopes.back();
        }

        Scope& Home(Scope& scope, int node) // node を評価するべき範囲（ゾーンの外のノードは外側で 1 回だけ）
        {
            Scope* s = &scope;
            while (s->Body && !s->Body->count(node))
                s = s->Parent;
            return *s;
        }

        const SocketDecl* Decl(Scope& scope, int node, const std::string& socket) const
        {
            return NodeLibrary::FindSocket(scope.Index->Sockets.at(node).Inputs, socket);
        }

        Value Input(Scope& scope, int node, const std::string& socket)
        {
            const SocketDecl* decl = Decl(scope, node, socket);
            const auto links = scope.Index->Links(node, socket);
            if (!links.empty())
                return Upstream(scope, *links[0], decl ? decl->Type : SocketType::Any);
            return decl ? SocketDefault(*scope.Index->Nodes.at(node), *decl) : Value{};
        }

        Value Upstream(Scope& scope, const LinkData& link, SocketType type)
        {
            const auto& outputs = Home(scope, link.FromNode).Memo[link.FromNode];
            const auto it = outputs.find(link.FromSocket);
            return it != outputs.end() ? ConvertValue(it->second, type) : DefaultValue(type, {});
        }

        bool Ready(Scope& scope, int node) { return Home(scope, node).Memo.count(node) != 0; }

        // いま node を実行するために足りない上流ノード
        std::vector<int> Missing(Scope& scope, int node)
        {
            const NodeData& data = *scope.Index->Nodes.at(node);
            std::vector<int> out;
            const auto collect = [&](int target, const std::string* socket) {
                const auto it = scope.Index->Incoming.find(target);
                if (it == scope.Index->Incoming.end())
                    return;
                for (const LinkData* l : it->second)
                    if ((!socket || l->ToSocket == *socket) && !Ready(scope, l->FromNode))
                        out.push_back(l->FromNode);
            };
            if (IsZoneOutput(data))
            {
                collect(data.Pair, nullptr); // 中身は反復ごとの範囲で評価する
                return out;
            }
            if (IsZoneInput(data) && scope.ZoneInput == node)
                return out;
            const NodeDesc* desc = NodeLibrary::Get().Find(data.Type);
            if (data.Muted || !desc->Needs)
            {
                collect(node, nullptr);
                return out;
            }
            const auto known = [&](const std::string& socket) -> const FieldPtr {
                for (const LinkData* l : scope.Index->Links(node, socket))
                    if (!Ready(scope, l->FromNode))
                        return nullptr;
                return Input(scope, node, socket).Field;
            };
            for (const auto& socket : desc->Needs(data, known))
                collect(node, &socket);
            return out;
        }

        // 深いグラフでもスタックを使い切らないよう、再帰せずに後順で評価する
        void Ensure(Scope& start, int target)
        {
            Scope& home = Home(start, target);
            if (home.Memo.count(target))
                return;
            std::vector<int> stack{target};
            std::set<int> open;
            while (!stack.empty())
            {
                CheckCancel();
                const int node = stack.back();
                if (Ready(home, node))
                {
                    stack.pop_back();
                    open.erase(node);
                    continue;
                }
                Scope& scope = Home(home, node);
                if (&scope != &home)
                {
                    Ensure(scope, node);
                    stack.pop_back();
                    continue;
                }
                const auto missing = Missing(scope, node);
                if (missing.empty())
                {
                    Execute(scope, node);
                    stack.pop_back();
                    open.erase(node);
                    continue;
                }
                if (!open.insert(node).second && std::any_of(missing.begin(), missing.end(), [&](int m) { return open.count(m) != 0; }))
                {
                    // 保存ファイルの手編集などで循環が混ざったときの最後の砦
                    Report(scope, node).Messages.push_back({Message::Level::Error, "循環参照があります"});
                    m_Result->HasError = true;
                    scope.Memo[node];
                    continue;
                }
                stack.insert(stack.end(), missing.begin(), missing.end());
            }
        }

        void EnsureInputs(Scope& scope, int node)
        {
            const auto it = scope.Index->Incoming.find(node);
            if (it == scope.Index->Incoming.end())
                return;
            for (const LinkData* l : it->second)
                Ensure(scope, l->FromNode);
        }

        NodeReport& Report(Scope& scope, int node) { return m_Result->Reports[EvalResult::ReportKey(scope.Path, node)]; }

        void Execute(Scope& scope, int id)
        {
            const NodeData& node = *scope.Index->Nodes.at(id);
            const NodeSockets& sockets = scope.Index->Sockets.at(id);
            auto& memo = scope.Memo[id];
            if (node.Type == "group_input")
                memo = scope.Inputs;
            else if (IsZoneInput(node))
                ZoneEntry(scope, node, sockets, memo);
            else if (IsZoneOutput(node))
                RunZone(scope, node, memo);
            else if (node.Muted)
                PassThrough(scope, node, sockets, memo);
            else if (node.Type == "reroute")
            {
                Value v = Input(scope, id, "value");
                memo["value"] = v;
            }
            else if (node.Type == "group")
                RunGroup(scope, node, sockets, memo);
            else
            {
                RunNode(scope, node, sockets, memo);
                return;
            }
            Describe(Report(scope, id), memo);
        }

        // Mute：出力ごとに、型の合う最初の入力をそのまま流す
        void PassThrough(Scope& scope, const NodeData& node, const NodeSockets& sockets, std::map<std::string, Value>& memo)
        {
            for (const auto& o : sockets.Outputs)
            {
                memo[o.Id] = DefaultValue(o.Type, {});
                for (const auto& i : sockets.Inputs)
                    if (i.Id != "selection" && IsGeometry(i.Type) == IsGeometry(o.Type) && IsAllowed(CompareTypes(i.Type, o.Type)))
                    {
                        memo[o.Id] = ConvertValue(Input(scope, node.Id, i.Id), o.Type);
                        break;
                    }
            }
        }

        void ZoneEntry(Scope& scope, const NodeData& node, const NodeSockets& sockets, std::map<std::string, Value>& memo)
        {
            if (scope.ZoneInput == node.Id)
            {
                memo = scope.ZoneValues;
                return;
            }
            for (const auto& i : sockets.Inputs) // ゾーンの外から覗いたとき（Viewer）は初期値を見せる
                memo[i.Id] = Input(scope, node.Id, i.Id);
            memo["iteration"] = memo["delta_time"] = MakeField(Fields::Constant(0.0f));
        }

        std::vector<Value> StepZone(Scope& scope, const NodeData& in, const NodeData& out, const std::vector<Value>& state,
                                    int iteration, double time, int frame, float delta)
        {
            Scope& inner = NewScope(&scope, *scope.Index->Source, scope.Path);
            inner.ZoneInput = in.Id, inner.Body = &scope.Index->ZoneBodies.at(in.Id);
            inner.Time = time, inner.Frame = frame;
            for (size_t k = 0; k < out.Items.size(); ++k)
                inner.ZoneValues[out.Items[k].Id] = state[k];
            inner.ZoneValues["iteration"] = MakeField(Fields::Constant({float(iteration), 0, 0, 1}, SocketType::Int));
            inner.ZoneValues["delta_time"] = MakeField(Fields::Constant(delta));
            EnsureInputs(inner, out.Id);
            std::vector<Value> next;
            for (const auto& item : out.Items)
                next.push_back(Input(inner, out.Id, item.Id));
            // 反復の途中結果は使い終わったら手放す（キャッシュ側には残る）
            const Scope* finished = &inner;
            m_Scopes.erase(std::find_if(m_Scopes.begin(), m_Scopes.end(), [&](const auto& s) { return s.get() == finished; }));
            return next;
        }

        void RunZone(Scope& scope, const NodeData& out, std::map<std::string, Value>& memo)
        {
            const NodeData& in = *scope.Index->Nodes.at(out.Pair);
            std::vector<Value> state;
            for (const auto& item : out.Items)
                state.push_back(Input(scope, in.Id, item.Id));
            if (scope.Depth > 16)
            {
                Report(scope, out.Id).Messages.push_back({Message::Level::Error, "ゾーンの入れ子が深すぎます"});
                m_Result->HasError = true;
            }
            else if (out.Type == "repeat_output")
            {
                const FieldPtr count = Input(scope, in.Id, "iterations").Field;
                const int iterations = count && count->IsConstant() ? std::clamp(ToInt(count->Value.x), 0, 4096) : 0;
                for (int i = 0; i < iterations; ++i)
                {
                    CheckCancel();
                    state = StepZone(scope, in, out, state, i, scope.Time, scope.Frame, 0);
                }
            }
            else
                state = RunSimulation(scope, in, out, state);
            for (size_t k = 0; k < out.Items.size(); ++k)
                memo[out.Items[k].Id] = state[k];
        }

        // 通常の DAG とは別に、フレーム番号 → 状態 の表を持つ。巻き戻しは表から、先送りは 1 フレームずつ進める
        std::vector<Value> RunSimulation(Scope& scope, const NodeData& in, const NodeData& out, const std::vector<Value>& initial)
        {
            Hasher signature;
            for (const auto& v : initial)
                signature.Add(v.Hash);
            signature.Add(uint64_t(m_Settings.FrameRate * 1000));
            // 中身のノードと、外から流れ込む値が変わったら最初からやり直す
            const auto& body = scope.Index->ZoneBodies.at(in.Id);
            std::set<int> members(body.begin(), body.end());
            members.insert(out.Id);
            for (int id : members)
            {
                const NodeData& n = *scope.Index->Nodes.at(id);
                signature.Add(uint64_t(id)).Add(n.Type).Add(uint64_t(n.Muted));
                for (const auto& [key, p] : n.Properties)
                {
                    signature.Add(key).Add(float(p.Number)).Add(p.Text);
                    signature.Bytes(p.Points.data(), p.Points.size() * sizeof(float));
                }
                for (const auto& [key, v] : n.Inputs)
                    signature.Add(key).Add(v.Number.x).Add(v.Number.y).Add(v.Number.z).Add(v.Number.w).Add(v.Text);
                if (const auto it = scope.Index->Incoming.find(id); it != scope.Index->Incoming.end() && id != in.Id)
                    for (const LinkData* l : it->second)
                    {
                        signature.Add(uint64_t(l->FromNode)).Add(l->FromSocket).Add(l->ToSocket);
                        if (!members.count(l->FromNode))
                        {
                            Ensure(scope, l->FromNode);
                            signature.Add(Upstream(scope, *l, SocketType::Any).Hash);
                        }
                    }
            }
            auto& simulation = m_Owner.m_Simulations[EvalResult::ReportKey(scope.Path, out.Id)];
            if (simulation.Signature != signature.Value)
                simulation.Signature = signature.Value, simulation.Frames.clear();
            const int frame = (std::max)(scope.Frame, 0);
            if (simulation.Frames.empty())
                simulation.Frames[0] = initial;
            auto it = simulation.Frames.upper_bound(frame);
            --it;
            int at = it->first;
            std::vector<Value> state = it->second;
            constexpr int kMaxCatchUp = 2000;
            if (frame - at > kMaxCatchUp)
                Report(scope, out.Id).Messages.push_back({Message::Level::Warning, "先送りが長すぎるため、途中のフレームで止めました。続けて再生すると追いつきます"});
            const int target = (std::min)(frame, at + kMaxCatchUp);
            const float delta = 1.0f / (std::max)(m_Settings.FrameRate, 1.0f);
            while (at < target)
            {
                CheckCancel();
                ++at;
                state = StepZone(scope, in, out, state, at - 1, at * double(delta), at, delta);
                simulation.Frames[at] = state;
                if (simulation.Frames.size() > 256) // 先頭（初期状態）は残し、古い順に手放す
                    simulation.Frames.erase(std::next(simulation.Frames.begin()));
            }
            return state;
        }

        void RunGroup(Scope& scope, const NodeData& node, const NodeSockets& sockets, std::map<std::string, Value>& memo)
        {
            const Graph* graph = m_Document.FindGraph(node.Group);
            if (!graph || node.Group.empty() || scope.Depth > 32)
            {
                Report(scope, node.Id).Messages.push_back({Message::Level::Error, graph ? "グループの入れ子が深すぎます" : "グループが見つかりません"});
                m_Result->HasError = true;
                return;
            }
            Scope& inner = NewScope(nullptr, *graph, EvalResult::ChildPath(scope.Path, node.Id));
            inner.Depth = scope.Depth + 1, inner.Time = scope.Time, inner.Frame = scope.Frame;
            for (const auto& i : sockets.Inputs)
                inner.Inputs[i.Id] = Input(scope, node.Id, i.Id);
            for (const auto& n : graph->Nodes)
                if (n.Type == "group_output")
                {
                    EnsureInputs(inner, n.Id);
                    for (const auto& o : graph->Outputs)
                        memo[o.Id] = Input(inner, n.Id, o.Id);
                    break;
                }
        }

        void RunNode(Scope& scope, const NodeData& node, const NodeSockets& sockets, std::map<std::string, Value>& memo)
        {
            const NodeDesc& desc = *NodeLibrary::Get().Find(node.Type);
            ExecContext context(m_Document, node, m_Settings, sockets);
            context.Cancel = m_Cancel, context.Time = scope.Time, context.Frame = scope.Frame;
            Hasher key;
            key.Add(node.Type);
            for (const auto& [name, p] : node.Properties)
            {
                key.Add(name).Add(float(p.Number)).Add(p.Text);
                key.Bytes(p.Points.data(), p.Points.size() * sizeof(float));
            }
            for (const auto& i : sockets.Inputs)
            {
                auto& values = context.In[i.Id];
                const auto links = scope.Index->Links(node.Id, i.Id);
                for (const LinkData* l : links)
                {
                    // 遅延評価で使わなかった入力は渡さない（キーには「未使用」として入れる）
                    if (!Ready(scope, l->FromNode))
                    {
                        key.Add(uint64_t{0xdead});
                        continue;
                    }
                    values.push_back(Upstream(scope, *l, i.Type));
                    if (!i.Multi)
                        break;
                }
                if (links.empty() && !i.Multi)
                    values.push_back(SocketDefault(node, i));
                key.Add(i.Id);
                for (const auto& v : values)
                {
                    key.Add(v.Hash);
                    if (IsNumeric(i.Type) && i.Use == SocketUse::Single && v.Field && !v.Field->IsConstant())
                        context.Error(i.Name + " は単一の値だけを受け取れます（Field が接続されています）");
                }
            }
            if (desc.TimeDependent)
                key.Add(float(scope.Time)).Add(uint64_t(uint32_t(scope.Frame)));
            if (node.Type == "object_info" || node.Type == "collection_info")
                key.Add(SceneRevision(context));
            context.Key = key.Value;

            NodeReport& report = Report(scope, node.Id);
            if (const auto it = m_Owner.m_Cache.find(context.Key); it != m_Owner.m_Cache.end())
            {
                it->second.LastUse = ++m_Owner.m_Tick;
                memo = it->second.Outputs;
                report.Messages = it->second.Messages;
                report.Cached = report.Executions == 0 || report.Cached;
                ++m_Result->CacheHits;
                Describe(report, memo);
                NoteErrors(report.Messages);
                return;
            }

            const auto start = std::chrono::steady_clock::now();
            const bool invalid = std::any_of(context.Messages.begin(), context.Messages.end(), [](const Message& m) { return m.What == Message::Level::Error; });
            if (!invalid && desc.Execute)
            {
                try
                {
                    desc.Execute(context);
                }
                catch (const std::bad_alloc&)
                {
                    context.Error("メモリが足りません。解像度や個数を下げてください");
                }
                catch (const std::exception& e)
                {
                    context.Error(std::string("評価に失敗しました: ") + e.what());
                }
            }
            CheckCancel(); // 取り消された計算は途中かもしれないので、キャッシュへ入れない
            for (const auto& o : sockets.Outputs)
            {
                if (!context.Out.count(o.Id))
                    context.Out[o.Id] = DefaultValue(o.Type, {});
                else
                    context.Out[o.Id] = ConvertValue(context.Out[o.Id], o.Type);
            }
            memo = context.Out;
            report.Milliseconds += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
            ++report.Executions, ++m_Result->Executed;
            report.Cached = false;
            report.Messages = context.Messages;
            NoteErrors(context.Messages);
            Describe(report, memo);

            Evaluator::CacheEntry entry;
            entry.Outputs = memo, entry.Messages = context.Messages, entry.LastUse = ++m_Owner.m_Tick;
            entry.Bytes = report.Bytes + 512;
            m_Owner.m_CacheBytes += entry.Bytes;
            m_Owner.m_Cache.emplace(context.Key, std::move(entry));
        }

        uint64_t SceneRevision(const ExecContext& context) const
        {
            Hasher h;
            if (!m_Settings.Scene)
                return 0;
            std::vector<std::string> names{context.Text("object")};
            if (context.Node.Type == "collection_info")
                names = m_Settings.Scene->CollectionMembers(context.Text("collection"));
            for (const auto& name : names)
            {
                GeometrySet geometry;
                Matrix transform;
                uint64_t revision = 0;
                if (m_Settings.Scene->FindObject(name, geometry, transform, revision))
                {
                    h.Add(name).Add(revision);
                    h.Bytes(&transform, sizeof(transform));
                }
            }
            return h.Value;
        }

        void NoteErrors(const std::vector<Message>& messages)
        {
            for (const auto& m : messages)
                m_Result->HasError |= m.What == Message::Level::Error;
        }

        void Describe(NodeReport& report, const std::map<std::string, Value>& outputs)
        {
            report.Outputs = outputs;
            report.Bytes = 0;
            for (const auto& [name, v] : outputs)
                if (v.Geometry && IsGeometry(v.Type))
                {
                    report.Bytes += v.Geometry->Bytes();
                    if (!report.HasGeometry || !v.Geometry->Empty())
                        report.Stats = v.Geometry->ComputeStats();
                    report.HasGeometry = true;
                }
        }

        void CheckCancel() const
        {
            if (m_Cancel && m_Cancel->load(std::memory_order_relaxed))
                throw CancelledException{};
        }

        Evaluator& m_Owner;
        const Document& m_Document;
        const EvalSettings& m_Settings;
        const std::atomic<bool>* m_Cancel;
        EvalResult* m_Result = nullptr;
        std::map<const Graph*, std::unique_ptr<GraphIndex>> m_Indices;
        std::vector<std::unique_ptr<Scope>> m_Scopes;
        std::unordered_map<uint64_t, Scope*> m_Paths;
    };

    EvalResult Evaluator::Run(const Document& document, const EvalSettings& settings, const std::atomic<bool>* cancel)
    {
        EvalResult result;
        const auto start = std::chrono::steady_clock::now();
        if (document.Graphs.empty())
            return result;
        try
        {
            EvaluationRun(*this, document, settings, cancel).Run(result);
        }
        catch (const CancelledException&)
        {
            result.Cancelled = true;
        }
        Trim(settings.CacheBytes);
        result.Milliseconds = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        return result;
    }

    void Evaluator::ClearCache()
    {
        m_Cache.clear();
        m_CacheBytes = 0;
    }

    void Evaluator::Trim(size_t budget)
    {
        if (m_CacheBytes <= budget)
            return;
        std::vector<std::pair<uint64_t, uint64_t>> order; // 使った順
        for (const auto& [key, entry] : m_Cache)
            order.emplace_back(entry.LastUse, key);
        std::sort(order.begin(), order.end());
        for (const auto& [tick, key] : order)
        {
            if (m_CacheBytes <= budget * 3 / 4)
                break;
            const auto it = m_Cache.find(key);
            m_CacheBytes -= it->second.Bytes;
            m_Cache.erase(it);
        }
    }

    // ============================================================ AsyncEvaluator
    AsyncEvaluator::AsyncEvaluator() : m_Thread([this] { Loop(); }) {}
    AsyncEvaluator::~AsyncEvaluator()
    {
        {
            const std::lock_guard<std::mutex> lock(m_Lock);
            m_Stop = true, m_Cancel = true;
        }
        m_Wake.notify_all();
        m_Thread.join();
    }
    uint64_t AsyncEvaluator::Submit(std::shared_ptr<const Document> document, EvalSettings settings, bool cancelRunning)
    {
        const std::lock_guard<std::mutex> lock(m_Lock);
        m_Pending = std::move(document), m_PendingSettings = std::move(settings);
        if (cancelRunning)
            m_Cancel = true;
        if (!m_Busy) // 計算スレッドが動き出す前でも「計算中」と答える（依頼直後に完了と誤解されないように）
            m_Busy = true, m_Started = std::chrono::steady_clock::now();
        m_Wake.notify_all();
        return ++m_Request;
    }
    std::shared_ptr<const EvalResult> AsyncEvaluator::Poll()
    {
        const std::lock_guard<std::mutex> lock(m_Lock);
        return std::exchange(m_Result, nullptr);
    }
    double AsyncEvaluator::BusySeconds() const
    {
        const std::lock_guard<std::mutex> lock(m_Lock);
        return m_Busy ? std::chrono::duration<double>(std::chrono::steady_clock::now() - m_Started).count() : 0;
    }
    void AsyncEvaluator::Loop()
    {
        Evaluator evaluator;
        std::unique_lock<std::mutex> lock(m_Lock);
        for (;;)
        {
            m_Wake.wait(lock, [this] { return m_Stop || m_Pending; });
            if (m_Stop)
                return;
            const auto document = std::exchange(m_Pending, nullptr);
            const EvalSettings settings = m_PendingSettings;
            const uint64_t request = m_Request;
            m_Cancel = false, m_Busy = true, m_Started = std::chrono::steady_clock::now();
            lock.unlock();
            if (m_ResetSimulation.exchange(false))
                evaluator.ResetSimulation();
            auto result = std::make_shared<EvalResult>(evaluator.Run(*document, settings, &m_Cancel));
            lock.lock();
            m_Busy = m_Pending != nullptr;
            if (!result->Cancelled)
                m_Result = result, m_Completed = request;
        }
    }

    // ============================================================ FieldAnalysis
    FieldAnalysis::FieldAnalysis(const Document& document, const Graph& graph)
    {
        const GraphIndex index(document, graph);
        std::unordered_map<int, int> waiting;
        std::vector<int> ready;
        for (const auto& n : graph.Nodes)
        {
            const auto it = index.Incoming.find(n.Id);
            waiting[n.Id] = it != index.Incoming.end() ? static_cast<int>(it->second.size()) : 0;
            if (waiting[n.Id] == 0)
                ready.push_back(n.Id);
        }
        while (!ready.empty())
        {
            const int id = ready.back();
            ready.pop_back();
            const NodeData& node = *index.Nodes.at(id);
            const NodeSockets& sockets = index.Sockets.at(id);
            bool any = false;
            for (const auto& i : sockets.Inputs)
            {
                if (i.Use != SocketUse::Field || !IsNumeric(i.Type))
                    continue;
                const auto links = index.Links(id, i.Id);
                any |= links.empty() ? i.Implicit != nullptr : false;
                for (const LinkData* l : links)
                    any |= m_Fields.count(Key(l->FromNode, l->FromSocket)) != 0;
            }
            if (node.Type == "reroute")
                for (const LinkData* l : index.Links(id, "value"))
                    any |= m_Fields.count(Key(l->FromNode, l->FromSocket)) != 0;
            for (const auto& o : sockets.Outputs)
            {
                bool field = o.Use == SocketUse::Source || (o.Use != SocketUse::Single && any);
                if (node.Type == "group" && !field)
                    if (const Graph* inner = document.FindGraph(node.Group); inner && inner != &graph)
                        for (const auto& n : inner->Nodes)
                            if (n.Type == "group_output")
                                if (const LinkData* l = inner->InputLink(n.Id, o.Id))
                                    field |= FieldAnalysis(document, *inner).IsField(l->FromNode, l->FromSocket);
                if (field && IsNumeric(o.Type))
                    m_Fields[Key(id, o.Id)] = true;
            }
            if (const auto it = index.Outgoing.find(id); it != index.Outgoing.end())
                for (int next : it->second)
                    if (--waiting[next] == 0)
                        ready.push_back(next);
        }
    }
}
