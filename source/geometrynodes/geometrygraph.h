#pragma once
// グラフ文書（値型）。UI・評価・保存が共有する唯一の状態。評価結果や表示状態は持たない。
#include "geotypes.h"
#include <map>

namespace GeoNodes
{
    struct SocketValue
    {
        Float4 Number{0, 0, 0, 1};
        std::string Text; // String / Material / Object / Collection

        bool operator==(const SocketValue& o) const { return Number == o.Number && Text == o.Text; }
    };

    struct Property
    {
        double Number = 0; // Enum / Int / Float / Bool
        std::string Text;
        std::vector<float> Points; // カーブ (x, y)… / カラーランプ (t, r, g, b, a)…

        bool operator==(const Property& o) const { return Number == o.Number && Text == o.Text && Points == o.Points; }
    };

    struct InterfaceSocket // グループの入出力、ゾーンの状態
    {
        std::string Id, Name;
        SocketType Type = SocketType::Geometry;
        SocketValue Default;
        float Min = -10000, Max = 10000;
    };

    struct NodeData
    {
        int Id = 0;
        std::string Type, Label;
        Float2 Position;
        float Width = 0; // 0 = 既定。フレームでは幅
        float Height = 0; // フレームだけが使う
        bool Muted = false, Collapsed = false;
        int Parent = 0;   // 属するフレーム（0 = なし）
        int Pair = 0;     // ゾーンの相手ノード
        std::string Group; // group ノードの参照先グラフ
        std::vector<InterfaceSocket> Items; // ゾーンの状態（出力側のノードが持つ）
        std::map<std::string, Property> Properties;
        std::map<std::string, SocketValue> Inputs; // 既定値から変えたソケットだけ

        double Number(const char* key, double fallback = 0) const
        {
            const auto it = Properties.find(key);
            return it != Properties.end() ? it->second.Number : fallback;
        }
    };

    struct LinkData
    {
        int Id = 0, FromNode = 0, ToNode = 0;
        std::string FromSocket, ToSocket;
    };

    struct Graph
    {
        std::string Id, Name;
        std::vector<NodeData> Nodes;
        std::vector<LinkData> Links;
        std::vector<InterfaceSocket> Inputs, Outputs;
        int NextId = 1;

        NodeData* Find(int id);
        const NodeData* Find(int id) const;
        const LinkData* InputLink(int node, const std::string& socket) const;
    };

    // 接続の可否
    enum class LinkStatus : uint8_t
    {
        Ok,
        Converts,      // 暗黙の型変換が入る
        TypeMismatch,
        FieldToSingle, // Field を単一値ソケットへつなごうとした
        Cycle,
        SameNode,
        ZoneCrossing   // ゾーンの内側から外側へ直接つなごうとした
    };
    const char* LinkStatusText(LinkStatus s);
    inline bool IsAllowed(LinkStatus s) { return s == LinkStatus::Ok || s == LinkStatus::Converts; }
    // 型だけの判定
    LinkStatus CompareTypes(SocketType from, SocketType to);

    class Document
    {
      public:
        static constexpr int kVersion = 1;
        std::vector<Graph> Graphs; // [0] がルート

        static Document Create(); // Geometry 入出力だけのグラフ
        Graph& Root() { return Graphs.front(); }
        const Graph& Root() const { return Graphs.front(); }
        Graph* FindGraph(const std::string& id);
        const Graph* FindGraph(const std::string& id) const;

        // ---- 編集（すべて文書の整合性を保つ）
        int AddNode(const std::string& graph, const std::string& type, Float2 position);
        // ゾーンは入力・出力の対で追加し、出力側の id を返す
        int AddZone(const std::string& graph, bool simulation, Float2 position);
        LinkStatus CheckLink(const std::string& graph, int fromNode, const std::string& fromSocket, int toNode,
                             const std::string& toSocket) const;
        // 入力に既存の線があれば置き換える（複数入力ソケットは追加する）。失敗したら 0
        int AddLink(const std::string& graph, int fromNode, const std::string& fromSocket, int toNode,
                    const std::string& toSocket);
        void RemoveLink(const std::string& graph, int link);
        // reconnect なら、前後を素通しでつなぎ直す
        void RemoveNodes(const std::string& graph, std::vector<int> nodes, bool reconnect = false);
        // 選択ノードをグループ化して、置き換えた group ノードの id を返す。失敗したら 0
        int MakeGroup(const std::string& graph, const std::vector<int>& nodes, const std::string& name, std::string& error);
        bool Ungroup(const std::string& graph, int node, std::string& error);
        std::vector<int> Paste(const std::string& graph, const Graph& clipboard, Float2 offset);
        Graph Copy(const std::string& graph, const std::vector<int>& nodes) const;
        // group が target を（間接的に）含むか。含むなら target の中に group を置けない
        bool GroupContains(const std::string& group, const std::string& target) const;

        std::string ToJson() const;
        static bool FromJson(const std::string& text, Document& out, std::string& error);
        // 参照切れの線・不明なノードを取り除いて報告する
        std::vector<std::string> Sanitize();
    };
}
