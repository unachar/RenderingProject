#include "nodelibrary.h"

namespace GeoNodes
{
    const NodeLibrary& NodeLibrary::Get()
    {
        static const NodeLibrary library;
        return library;
    }

    NodeLibrary::NodeLibrary()
    {
        RegisterUtilityNodes(m_Nodes);
        RegisterMeshNodes(m_Nodes);
        RegisterPointNodes(m_Nodes);
        RegisterCurveNodes(m_Nodes);
        RegisterMathNodes(m_Nodes);
        RegisterAttributeNodes(m_Nodes);
        RegisterVolumeNodes(m_Nodes);
        RegisterTerrainNodes(m_Nodes);
        for (size_t i = 0; i < m_Nodes.size(); ++i)
        {
            m_Index[m_Nodes[i].Type] = i;
            if (std::find(m_Categories.begin(), m_Categories.end(), m_Nodes[i].Category) == m_Categories.end())
                m_Categories.push_back(m_Nodes[i].Category);
        }
    }

    const NodeDesc* NodeLibrary::Find(const std::string& type) const
    {
        const auto it = m_Index.find(type);
        return it != m_Index.end() ? &m_Nodes[it->second] : nullptr;
    }

    const SocketDecl* NodeLibrary::FindSocket(const std::vector<SocketDecl>& sockets, const std::string& id)
    {
        for (const auto& s : sockets)
            if (s.Id == id)
                return &s;
        return nullptr;
    }

    NodeSockets NodeLibrary::Sockets(const Document& document, const Graph& graph, const NodeData& node) const
    {
        const NodeDesc* desc = Find(node.Type);
        if (!desc)
            return {};
        NodeSockets s = desc->Sockets;
        const auto convert = [](const InterfaceSocket& i) {
            SocketDecl d;
            d.Id = i.Id, d.Name = i.Name, d.Type = i.Type, d.Default = i.Default, d.Min = i.Min, d.Max = i.Max;
            d.Use = SocketUse::Field; // グループとゾーンは Field も単一値も通す
            return d;
        };
        // グラフの入出力とゾーンは文書から決まる
        if (node.Type == "group_input")
            for (const auto& i : graph.Inputs)
                s.Outputs.push_back(convert(i));
        else if (node.Type == "group_output")
            for (const auto& o : graph.Outputs)
                s.Inputs.push_back(convert(o));
        else if (node.Type == "group")
        {
            if (const Graph* g = document.FindGraph(node.Group); g && !node.Group.empty())
            {
                for (const auto& i : g->Inputs)
                    s.Inputs.push_back(convert(i));
                for (const auto& o : g->Outputs)
                    s.Outputs.push_back(convert(o));
            }
        }
        else if (desc->Special && node.Pair)
        {
            const bool input = node.Type.ends_with("_input");
            if (const NodeData* owner = input ? graph.Find(node.Pair) : &node)
                for (const auto& i : owner->Items)
                    s.Inputs.push_back(convert(i)), s.Outputs.push_back(convert(i));
        }
        else if (node.Type == "reroute")
        {
            // 上流の型をそのまま見せる
            const NodeData* n = &node;
            for (int guard = 0; n && guard < 256; ++guard)
            {
                const LinkData* l = graph.InputLink(n->Id, "value");
                n = l ? graph.Find(l->FromNode) : nullptr;
                if (n && n->Type != "reroute")
                {
                    const auto up = Sockets(document, graph, *n);
                    if (const SocketDecl* d = FindSocket(up.Outputs, l->FromSocket))
                        s.Inputs[0].Type = s.Outputs[0].Type = d->Type;
                    break;
                }
            }
        }
        if (desc->Refine)
            desc->Refine(document, node, s);
        return s;
    }

    // ============================================================ NodeBuilder
    NodeBuilder::NodeBuilder(std::vector<NodeDesc>& list, const char* type, const char* name, const char* category,
                             const char* description, const char* keywords)
        : m_List(list), m_Index(list.size())
    {
        NodeDesc d;
        d.Type = type, d.Name = name, d.Category = category, d.Description = description, d.Keywords = keywords;
        list.push_back(std::move(d));
    }
    NodeBuilder& NodeBuilder::In(const char* id, const char* name, SocketType type, SocketUse use)
    {
        SocketDecl s;
        s.Id = id, s.Name = name, s.Type = type, s.Use = use;
        Desc().Sockets.Inputs.push_back(std::move(s));
        return *this;
    }
    NodeBuilder& NodeBuilder::GeoIn(const char* id, const char* name, SocketType type) { return In(id, name, type); }
    NodeBuilder& NodeBuilder::FloatIn(const char* id, const char* name, float v, float lo, float hi, SocketUse use)
    {
        In(id, name, SocketType::Float, use);
        auto& s = Desc().Sockets.Inputs.back();
        s.Default.Number = {v, v, v, 1}, s.Min = lo, s.Max = hi;
        return *this;
    }
    NodeBuilder& NodeBuilder::IntIn(const char* id, const char* name, int v, int lo, int hi, SocketUse use)
    {
        FloatIn(id, name, float(v), float(lo), float(hi), use);
        Desc().Sockets.Inputs.back().Type = SocketType::Int;
        return *this;
    }
    NodeBuilder& NodeBuilder::BoolIn(const char* id, const char* name, bool v, SocketUse use)
    {
        FloatIn(id, name, v ? 1.0f : 0.0f, 0, 1, use);
        Desc().Sockets.Inputs.back().Type = SocketType::Bool;
        return *this;
    }
    NodeBuilder& NodeBuilder::VecIn(const char* id, const char* name, Float3 v, SocketUse use, float lo, float hi)
    {
        In(id, name, SocketType::Vector, use);
        auto& s = Desc().Sockets.Inputs.back();
        s.Default.Number = {v.x, v.y, v.z, 1}, s.Min = lo, s.Max = hi;
        return *this;
    }
    NodeBuilder& NodeBuilder::ColorIn(const char* id, const char* name, Float4 v, SocketUse use)
    {
        In(id, name, SocketType::Color, use);
        Desc().Sockets.Inputs.back().Default.Number = v;
        return *this;
    }
    NodeBuilder& NodeBuilder::TextIn(const char* id, const char* name, const char* v, SocketType type)
    {
        In(id, name, type);
        Desc().Sockets.Inputs.back().Default.Text = v;
        return *this;
    }
    NodeBuilder& NodeBuilder::Selection() { return BoolIn("selection", "Selection", true, SocketUse::Field).Tip("処理する要素。Field をつなぐと一部だけに適用できます"); }
    NodeBuilder& NodeBuilder::PositionIn(const char* id, const char* name)
    {
        In(id, name, SocketType::Vector, SocketUse::Field);
        return Implicit("Position");
    }
    NodeBuilder& NodeBuilder::Multi() { Desc().Sockets.Inputs.back().Multi = true; return *this; }
    NodeBuilder& NodeBuilder::AsAngle() { Desc().Sockets.Inputs.back().Angle = true; return *this; }
    NodeBuilder& NodeBuilder::Implicit(const char* label) { Desc().Sockets.Inputs.back().Implicit = label; return *this; }
    NodeBuilder& NodeBuilder::Tip(const char* text) { Desc().Sockets.Inputs.back().Tip = text; return *this; }
    NodeBuilder& NodeBuilder::Out(const char* id, const char* name, SocketType type, SocketUse use)
    {
        SocketDecl s;
        s.Id = id, s.Name = name, s.Type = type, s.Use = use;
        Desc().Sockets.Outputs.push_back(std::move(s));
        return *this;
    }
    NodeBuilder& NodeBuilder::GeoOut(const char* id, const char* name, SocketType type) { return Out(id, name, type); }
    NodeBuilder& NodeBuilder::Enum(const char* id, const char* name, std::vector<const char*> options, int value)
    {
        PropertyDecl p;
        p.Id = id, p.Name = name, p.What = PropertyDecl::Kind::Enum, p.Options = std::move(options), p.Default.Number = value;
        return Prop(std::move(p));
    }
    NodeBuilder& NodeBuilder::Flag(const char* id, const char* name, bool value)
    {
        PropertyDecl p;
        p.Id = id, p.Name = name, p.What = PropertyDecl::Kind::Bool, p.Default.Number = value;
        return Prop(std::move(p));
    }
    NodeBuilder& NodeBuilder::Prop(PropertyDecl p) { Desc().Properties.push_back(std::move(p)); return *this; }
    NodeBuilder& NodeBuilder::Refine(std::function<void(const Document&, const NodeData&, NodeSockets&)> fn) { Desc().Refine = std::move(fn); return *this; }
    NodeBuilder& NodeBuilder::Run(std::function<void(ExecContext&)> fn) { Desc().Execute = std::move(fn); return *this; }
    NodeBuilder& NodeBuilder::Lazy(std::function<std::vector<std::string>(const NodeData&, const std::function<const FieldPtr(const std::string&)>&)> fn)
    {
        Desc().Needs = std::move(fn);
        return *this;
    }
    NodeBuilder& NodeBuilder::Timed() { Desc().TimeDependent = true; return *this; }
    NodeBuilder& NodeBuilder::Gpu() { Desc().GpuCapable = true; return *this; }
    NodeBuilder& NodeBuilder::Special() { Desc().Special = true; return *this; }
}
