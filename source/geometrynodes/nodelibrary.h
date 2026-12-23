#pragma once
// ノードの登録表。ソケットの宣言・説明・実行関数をひとまとめに持ち、UI と評価が同じ表を見る。
#include "geometryfield.h"
#include "geometrygraph.h"

namespace GeoNodes
{
    class ExecContext;

    enum class SocketUse : uint8_t
    {
        Single, // Field を受け取れない
        Field,  // 要素ごとに評価する（出力なら、Field の入力があるときだけ Field になる）
        Source  // 出力専用：常に Field（Position など）
    };

    struct SocketDecl
    {
        std::string Id, Name;
        SocketType Type = SocketType::Float;
        SocketValue Default;
        float Min = -1e6f, Max = 1e6f;
        SocketUse Use = SocketUse::Single;
        bool Multi = false;      // 複数の線を受け取る（Join Geometry）
        bool Angle = false;      // UI で度として表示する
        const char* Implicit = nullptr; // 未接続のときに使う文脈の値（"Position" など）の表示名
        std::string Tip;
    };

    struct PropertyDecl
    {
        enum class Kind : uint8_t
        {
            Enum, Bool, Int, Float, Text, Curve, Ramp
        };
        std::string Id, Name;
        Kind What = Kind::Enum;
        std::vector<const char*> Options;
        Property Default;
        float Min = 0, Max = 100;
    };

    struct NodeSockets
    {
        std::vector<SocketDecl> Inputs, Outputs;
    };

    struct NodeDesc
    {
        std::string Type, Name, Category;
        std::string Keywords;    // 検索用（日本語・英語の別名）
        std::string Description; // 日本語の説明
        NodeSockets Sockets;
        std::vector<PropertyDecl> Properties;
        // 設定に応じてソケットを増減・改名する
        std::function<void(const Document&, const NodeData&, NodeSockets&)> Refine;
        std::function<void(ExecContext&)> Execute;
        // 未評価の入力のうち、いま必要なものだけを返す（Switch など）。空なら実行できる
        std::function<std::vector<std::string>(const NodeData&, const std::function<const FieldPtr(const std::string&)>&)> Needs;
        bool TimeDependent = false;
        bool GpuCapable = false; // GPU 実装がある（docs の表と UI の表示に使う）
        bool Special = false;    // 評価器が直接扱う（グループ、ゾーン、Reroute、Frame）
    };

    class NodeLibrary
    {
      public:
        static const NodeLibrary& Get();
        const NodeDesc* Find(const std::string& type) const;
        const std::vector<NodeDesc>& All() const { return m_Nodes; }
        const std::vector<std::string>& Categories() const { return m_Categories; }
        // 文書とノードの設定を反映した実際のソケット
        NodeSockets Sockets(const Document& document, const Graph& graph, const NodeData& node) const;
        static const SocketDecl* FindSocket(const std::vector<SocketDecl>& sockets, const std::string& id);

      private:
        NodeLibrary();
        std::vector<NodeDesc> m_Nodes;
        std::map<std::string, size_t> m_Index;
        std::vector<std::string> m_Categories;
        friend class NodeBuilder;
    };

    // 登録用の補助。nodes_*.cpp が使う
    class NodeBuilder
    {
      public:
        NodeBuilder(std::vector<NodeDesc>& list, const char* type, const char* name, const char* category,
                    const char* description, const char* keywords = "");
        NodeBuilder& In(const char* id, const char* name, SocketType type, SocketUse use = SocketUse::Single);
        NodeBuilder& GeoIn(const char* id = "geometry", const char* name = "Geometry", SocketType type = SocketType::Geometry);
        NodeBuilder& FloatIn(const char* id, const char* name, float value, float lo, float hi, SocketUse use = SocketUse::Single);
        NodeBuilder& IntIn(const char* id, const char* name, int value, int lo, int hi, SocketUse use = SocketUse::Single);
        NodeBuilder& BoolIn(const char* id, const char* name, bool value, SocketUse use = SocketUse::Single);
        NodeBuilder& VecIn(const char* id, const char* name, Float3 value, SocketUse use = SocketUse::Single, float lo = -1e6f, float hi = 1e6f);
        NodeBuilder& ColorIn(const char* id, const char* name, Float4 value, SocketUse use = SocketUse::Single);
        NodeBuilder& TextIn(const char* id, const char* name, const char* value, SocketType type = SocketType::String);
        NodeBuilder& Selection(); // Bool の Field。既定は true
        NodeBuilder& PositionIn(const char* id = "vector", const char* name = "Vector"); // 未接続なら Position
        NodeBuilder& Multi();     // 直前の入力を複数入力にする
        NodeBuilder& AsAngle();
        NodeBuilder& Implicit(const char* label);
        NodeBuilder& Tip(const char* text);
        NodeBuilder& Out(const char* id, const char* name, SocketType type, SocketUse use = SocketUse::Single);
        NodeBuilder& GeoOut(const char* id = "geometry", const char* name = "Geometry", SocketType type = SocketType::Geometry);
        NodeBuilder& Enum(const char* id, const char* name, std::vector<const char*> options, int value = 0);
        NodeBuilder& Flag(const char* id, const char* name, bool value);
        NodeBuilder& Prop(PropertyDecl decl);
        NodeBuilder& Refine(std::function<void(const Document&, const NodeData&, NodeSockets&)> fn);
        NodeBuilder& Run(std::function<void(ExecContext&)> fn);
        NodeBuilder& Lazy(std::function<std::vector<std::string>(const NodeData&, const std::function<const FieldPtr(const std::string&)>&)> fn);
        NodeBuilder& Timed();
        NodeBuilder& Gpu();
        NodeBuilder& Special();

      private:
        std::vector<NodeDesc>& m_List;
        size_t m_Index;
        NodeDesc& Desc() { return m_List[m_Index]; }
    };

    void RegisterUtilityNodes(std::vector<NodeDesc>& list);   // 入出力・グループ・ゾーン・制御
    void RegisterMathNodes(std::vector<NodeDesc>& list);      // Field 入力・数学・ノイズ
    void RegisterMeshNodes(std::vector<NodeDesc>& list);      // プリミティブ・メッシュ加工
    void RegisterPointNodes(std::vector<NodeDesc>& list);     // 点・インスタンス
    void RegisterCurveNodes(std::vector<NodeDesc>& list);
    void RegisterAttributeNodes(std::vector<NodeDesc>& list); // 属性・マテリアル
    void RegisterVolumeNodes(std::vector<NodeDesc>& list);    // SDF・ボリューム
    void RegisterTerrainNodes(std::vector<NodeDesc>& list);   // 地形・惑星
}
