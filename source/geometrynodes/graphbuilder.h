#pragma once
// コードからグラフを組み立てる補助。サンプルグラフの生成とテストが使う（できる文書は UI で作ったものと同じ）
#include "graphevaluator.h"
#include <stdexcept>

namespace GeoNodes
{
    class GraphBuilder
    {
      public:
        struct Port
        {
            int Node = 0;
            std::string Socket;
        };
        Document Doc = Document::Create();
        std::string GraphId = "main";

        // 最初の出力ソケットを返す
        Port Add(const char* type, float x, float y)
        {
            const int id = Doc.AddNode(GraphId, type, {x, y});
            if (!id)
                throw std::runtime_error(std::string("unknown node ") + type);
            m_Last = id;
            const auto s = Sockets(id);
            return {id, s.Outputs.empty() ? "" : s.Outputs[0].Id};
        }
        Port Out(const Port& p, const char* socket) const { return {p.Node, socket}; }
        GraphBuilder& Prop(const Port& p, const char* key, double v) { return Node(p.Node).Properties[key].Number = v, *this; }
        GraphBuilder& Text(const Port& p, const char* key, const char* v) { return Node(p.Node).Properties[key].Text = v, *this; }
        GraphBuilder& Points(const Port& p, const char* key, std::vector<float> v) { return Node(p.Node).Properties[key].Points = std::move(v), *this; }
        GraphBuilder& Set(const Port& p, const char* key, float v) { return Value(p, key).Number = {v, v, v, 1}, *this; }
        GraphBuilder& Set(const Port& p, const char* key, Float3 v) { return Value(p, key).Number = {v.x, v.y, v.z, 1}, *this; }
        GraphBuilder& Set(const Port& p, const char* key, Float4 v) { return Value(p, key).Number = v, *this; }
        GraphBuilder& Set(const Port& p, const char* key, const char* v) { return Value(p, key).Text = v, *this; }
        GraphBuilder& Label(const Port& p, const char* text) { return Node(p.Node).Label = text, *this; }
        // 接続できなければ例外（サンプルの誤りをテストで見つける）
        GraphBuilder& Link(const Port& from, const Port& to, const char* socket)
        {
            if (!Doc.AddLink(GraphId, from.Node, from.Socket, to.Node, socket))
                throw std::runtime_error("cannot link " + Node(from.Node).Type + "." + from.Socket + " -> " + Node(to.Node).Type + "." + socket + ": " +
                                         LinkStatusText(Doc.CheckLink(GraphId, from.Node, from.Socket, to.Node, socket)));
            return *this;
        }
        Port Output() const { return {FindType("group_output"), "geometry"}; }
        Port Input(const char* socket = "geometry") const { return {FindType("group_input"), socket}; }
        GraphBuilder& Finish(const Port& from) { return Link(from, Output(), "geometry"); }
        // ルートの入力（公開パラメーター）を追加する
        Port Parameter(const char* id, const char* name, SocketType type, Float4 value, float lo = 0, float hi = 100)
        {
            Doc.FindGraph(GraphId)->Inputs.push_back({id, name, type, {value, ""}, lo, hi});
            return Input(id);
        }
        // ノードを囲むフレーム
        int Frame(const char* title, std::initializer_list<Port> members)
        {
            Float2 lo{1e9f, 1e9f}, hi{-1e9f, -1e9f};
            for (const auto& m : members)
            {
                const auto& n = Node(m.Node);
                lo = {(std::min)(lo.x, n.Position.x), (std::min)(lo.y, n.Position.y)}, hi = {(std::max)(hi.x, n.Position.x), (std::max)(hi.y, n.Position.y)};
            }
            const int id = Doc.AddNode(GraphId, "frame", {lo.x - 24, lo.y - 44});
            Node(id).Label = title, Node(id).Width = hi.x - lo.x + 236, Node(id).Height = hi.y - lo.y + 260;
            for (const auto& m : members)
                Node(m.Node).Parent = id;
            return id;
        }
        NodeData& Node(int id) { return *Doc.FindGraph(GraphId)->Find(id); }
        NodeSockets Sockets(int id) { return NodeLibrary::Get().Sockets(Doc, *Doc.FindGraph(GraphId), Node(id)); }

      private:
        SocketValue& Value(const Port& p, const char* key)
        {
            const auto s = Sockets(p.Node);
            const SocketDecl* d = NodeLibrary::FindSocket(s.Inputs, key);
            if (!d)
                throw std::runtime_error("no socket " + Node(p.Node).Type + "." + key);
            return Node(p.Node).Inputs[key];
        }
        int FindType(const char* type) const
        {
            for (const auto& n : Doc.FindGraph(GraphId)->Nodes)
                if (n.Type == type)
                    return n.Id;
            throw std::runtime_error(std::string("no node ") + type);
        }
        int m_Last = 0;
    };
}
