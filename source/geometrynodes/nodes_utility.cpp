// 入出力・グループ・ゾーン・制御のノード
#include "geometryio.h"
#include "graphevaluator.h"

namespace GeoNodes
{
    namespace
    {
        const std::vector<const char*> kValueTypes{"Geometry", "Float", "Integer", "Boolean", "Vector", "Color", "Material"};
        constexpr SocketType kValueSockets[] = {SocketType::Geometry, SocketType::Float, SocketType::Int, SocketType::Bool,
                                                SocketType::Vector, SocketType::Color, SocketType::Material};

        void ResolveObject(ExecContext& c, const std::string& name, bool relative, GeometrySet& geometry, Matrix& transform, bool& found)
        {
            uint64_t revision = 0;
            found = c.Settings.Scene && c.Settings.Scene->FindObject(name, geometry, transform, revision);
            if (found && relative)
                geometry = Transformed(geometry, transform);
        }
    }

    void RegisterUtilityNodes(std::vector<NodeDesc>& list)
    {
        NodeBuilder(list, "group_input", "Group Input", "Input / Output", "グラフ（グループ）の外から渡される値。項目は右パネルの「入出力」で編集します", "入力 parameter").Special();
        NodeBuilder(list, "group_output", "Group Output", "Input / Output", "グラフの最終結果。ここにつないだ形状がシーンに表示されます", "出力 result geometry output").Special();
        NodeBuilder(list, "group", "Node Group", "Group", "まとめたノード。ダブルクリックで中を編集します", "グループ subgraph").Special();

        NodeBuilder(list, "geometry_input", "Geometry Input", "Input / Output", "このグラフを割り当てたオブジェクトの元の形状", "入力 元の形状 original")
            .GeoOut()
            .Run([](ExecContext& c) {
                if (c.Settings.InputGeometry)
                    c.Set("geometry", *c.Settings.InputGeometry);
                else
                    c.Info("元の形状が割り当てられていません");
            })
            .Timed(); // 元形状の差し替えを確実に拾う

        NodeBuilder(list, "object_info", "Object Info", "Input / Output", "シーンのオブジェクトの形状と変形を読み込みます", "オブジェクト scene transform")
            .TextIn("object", "Object", "", SocketType::Object)
            .Enum("space", "座標", {"Original", "Relative"}, 1)
            .GeoOut()
            .Out("location", "Location", SocketType::Vector)
            .Out("rotation", "Rotation", SocketType::Vector)
            .Out("scale", "Scale", SocketType::Vector)
            .Run([](ExecContext& c) {
                GeometrySet geometry;
                Matrix m;
                bool found = false;
                const std::string name = c.Text("object");
                ResolveObject(c, name, c.Enum("space") == 1, geometry, m, found);
                if (!found)
                {
                    if (!name.empty())
                        c.Warn("オブジェクト「" + name + "」が見つかりません");
                    return;
                }
                Float3 scale;
                Matrix rotation;
                for (int i = 0; i < 3; ++i)
                {
                    const Float3 row{m.m[i][0], m.m[i][1], m.m[i][2]};
                    scale[i] = Length(row);
                    const Float3 unit = scale[i] > 0 ? row / scale[i] : row;
                    rotation.m[i][0] = unit.x, rotation.m[i][1] = unit.y, rotation.m[i][2] = unit.z;
                }
                c.Set("geometry", std::move(geometry));
                c.Set("location", Fields::Constant(m.Translation()));
                c.Set("rotation", Fields::Constant(EulerFromMatrix(rotation)));
                c.Set("scale", Fields::Constant(scale));
            });
        NodeBuilder(list, "collection_info", "Collection Info", "Input / Output", "フォルダー内のオブジェクトをインスタンスとして読み込みます。Instance on Points の Instance に渡すと、点ごとに選び分けられます", "コレクション folder")
            .TextIn("collection", "Collection", "", SocketType::Collection)
            .GeoOut("instances", "Instances", SocketType::Instances)
            .Run([](ExecContext& c) {
                const std::string name = c.Text("collection");
                Instances out;
                std::vector<int32_t> index;
                std::vector<Matrix> transforms;
                if (c.Settings.Scene)
                    for (const auto& member : c.Settings.Scene->CollectionMembers(name))
                    {
                        GeometrySet geometry;
                        Matrix m;
                        bool found = false;
                        ResolveObject(c, member, false, geometry, m, found);
                        if (!found)
                            continue;
                        index.push_back(out.AddPrototype({std::make_shared<const GeometrySet>(std::move(geometry)), ""}));
                        transforms.push_back(m);
                    }
                if (index.empty() && !name.empty())
                    c.Warn("コレクション「" + name + "」に使える形状がありません");
                out.PrototypeIndex.Set(std::move(index)), out.Transforms.Set(std::move(transforms));
                GeometrySet g;
                g.Set(std::move(out));
                c.Set("instances", std::move(g));
            });
        NodeBuilder(list, "scene_time", "Scene Time", "Input / Output", "現在の時刻。つないだ部分は毎フレーム再評価されます", "時間 animation frame seconds")
            .Out("seconds", "Seconds", SocketType::Float)
            .Out("frame", "Frame", SocketType::Int)
            .Timed()
            .Run([](ExecContext& c) {
                c.Set("seconds", Fields::Constant(static_cast<float>(c.Time)));
                c.Set("frame", Fields::Constant({float(c.Frame), 0, 0, 1}, SocketType::Int));
            });
        NodeBuilder(list, "graph_parameter", "Graph Parameter", "Input / Output", "ルートのグラフ入力を名前で読み出します。深いグループの中からも参照できます", "パラメーター exposed")
            .Prop([] {
                PropertyDecl p;
                p.Id = "name", p.Name = "名前", p.What = PropertyDecl::Kind::Text;
                return p;
            }())
            .Enum("type", "型", {"Float", "Integer", "Boolean", "Vector", "Color"})
            .Out("value", "Value", SocketType::Float)
            .Refine([](const Document&, const NodeData& n, NodeSockets& s) {
                constexpr SocketType types[] = {SocketType::Float, SocketType::Int, SocketType::Bool, SocketType::Vector, SocketType::Color};
                s.Outputs[0].Type = types[std::clamp(static_cast<int>(n.Number("type")), 0, 4)];
            })
            .Timed()
            .Run([](ExecContext& c) {
                const std::string name = c.Property("name").Text;
                for (const auto& i : c.Doc.Root().Inputs)
                    if ((i.Name == name || i.Id == name) && IsNumeric(i.Type))
                    {
                        const auto it = c.Settings.Parameters.find(i.Id);
                        c.Set("value", Fields::Constant((it != c.Settings.Parameters.end() ? it->second : i.Default).Number, i.Type));
                        return;
                    }
                c.Warn("グラフ入力「" + name + "」が見つかりません");
            });

        NodeBuilder(list, "switch", "Switch", "Utility", "条件で入力を切り替えます。単一値の条件なら、選ばれない側は計算しません", "条件 分岐 if")
            .Enum("type", "型", kValueTypes)
            .BoolIn("switch", "Switch", false, SocketUse::Field)
            .In("false", "False", SocketType::Geometry, SocketUse::Field)
            .In("true", "True", SocketType::Geometry, SocketUse::Field)
            .Out("output", "Output", SocketType::Geometry, SocketUse::Field)
            .Refine([](const Document&, const NodeData& n, NodeSockets& s) {
                const SocketType t = kValueSockets[std::clamp(static_cast<int>(n.Number("type")), 0, 6)];
                s.Inputs[1].Type = s.Inputs[2].Type = s.Outputs[0].Type = t;
                if (!IsNumeric(t))
                    s.Inputs[0].Use = SocketUse::Single;
            })
            .Lazy([](const NodeData&, const std::function<const FieldPtr(const std::string&)>& known) -> std::vector<std::string> {
                const FieldPtr condition = known("switch");
                if (!condition)
                    return {"switch"};
                if (!condition->IsConstant())
                    return {"false", "true"};
                return {condition->Value.x > 0 ? "true" : "false"};
            })
            .Run([](ExecContext& c) {
                const FieldPtr condition = c.Field("switch");
                const bool on = condition->Value.x > 0;
                const SocketType t = c.Sockets.Outputs[0].Type;
                if (IsNumeric(t))
                {
                    if (condition->IsConstant())
                        c.Set("output", c.Field(on ? "true" : "false"));
                    else
                        c.Set("output", Fields::Op(GEO_OP_SELECT, t, {c.Field("false"), c.Field("true"), condition}));
                }
                else
                    c.Out["output"] = c.In[on ? "true" : "false"].empty() ? Value{} : c.In[on ? "true" : "false"][0];
            });

        NodeBuilder(list, "repeat_input", "Repeat Input", "Utility", "繰り返しの始まり。中のノードを指定回数だけ順に適用します", "ループ loop for zone")
            .IntIn("iterations", "Iterations", 3, 0, 4096)
            .Out("iteration", "Iteration", SocketType::Int)
            .Special();
        NodeBuilder(list, "repeat_output", "Repeat Output", "Utility", "繰り返しの終わり。状態の項目は右パネルで追加します", "ループ loop zone").Special();
        NodeBuilder(list, "simulation_input", "Simulation Input", "Utility", "前のフレームの状態を受け取ります", "シミュレーション physics state zone")
            .Out("delta_time", "Delta Time", SocketType::Float)
            .Special();
        NodeBuilder(list, "simulation_output", "Simulation Output", "Utility", "次のフレームへ渡す状態。時刻を戻すと保存済みの状態を表示します", "シミュレーション physics state zone").Special();
        NodeBuilder(list, "reroute", "Reroute", "Utility", "線を整理する中継点", "中継 dot")
            .In("value", "", SocketType::Any, SocketUse::Field)
            .Out("value", "", SocketType::Any, SocketUse::Field)
            .Special();
        NodeBuilder(list, "frame", "Frame", "Utility", "ノードを囲んで見出しを付けます", "フレーム コメント comment box").Special();
        NodeBuilder(list, "viewer", "Viewer", "Utility", "途中の結果をビューポートとスプレッドシートに表示します", "確認 preview debug spreadsheet")
            .GeoIn()
            .FloatIn("value", "Value", 0, -1e6f, 1e6f, SocketUse::Field)
            .Enum("type", "値の型", {"Float", "Vector", "Color"})
            .Enum("domain", "ドメイン", {"Point", "Face", "Face Corner", "Edge", "Instance", "Spline"})
            .Refine([](const Document&, const NodeData& n, NodeSockets& s) {
                constexpr SocketType types[] = {SocketType::Float, SocketType::Vector, SocketType::Color};
                s.Inputs[1].Type = types[std::clamp(static_cast<int>(n.Number("type")), 0, 2)];
            })
            .Run([](ExecContext& c) {
                GeometrySet g = c.Geometry();
                const FieldPtr value = c.Field("value");
                constexpr Domain domains[] = {Domain::Point, Domain::Face, Domain::Corner, Domain::Edge, Domain::Instance, Domain::Spline};
                const Domain domain = domains[std::clamp(c.Enum("domain"), 0, 5)];
                const bool hasValue = !value->IsConstant() || value->Value.x != 0 || value->Value.y != 0 || value->Value.z != 0;
                if (hasValue)
                {
                    if (g.MeshData && domain <= Domain::Corner)
                    {
                        auto data = Evaluate(FieldContext::On(*g.MeshData, domain), {value});
                        g.WriteMesh().Attributes.Set("viewer", domain, std::move(data[0]));
                    }
                    if (g.Points && domain == Domain::Point)
                    {
                        auto data = Evaluate(FieldContext::On(*g.Points), {value});
                        g.WritePoints().Attributes.Set("viewer", domain, std::move(data[0]));
                    }
                    if (g.CurveData && (domain == Domain::Point || domain == Domain::Spline))
                    {
                        auto data = Evaluate(FieldContext::On(*g.CurveData, domain), {value});
                        g.WriteCurves().Attributes.Set("viewer", domain, std::move(data[0]));
                    }
                    if (g.InstanceData && domain == Domain::Instance)
                    {
                        auto data = Evaluate(FieldContext::On(*g.InstanceData), {value});
                        g.WriteInstances().Attributes.Set("viewer", domain, std::move(data[0]));
                    }
                }
                c.Set("geometry", std::move(g));
            });

        NodeBuilder(list, "bake", "Bake", "Utility", "結果をファイルに保存し、「保存済みを使う」の間は上流を計算しません", "ベイク 焼き込み cache freeze")
            .GeoIn()
            .Flag("use", "保存済みを使う", false)
            .Prop([] {
                PropertyDecl p;
                p.Id = "path", p.Name = "ファイル", p.What = PropertyDecl::Kind::Text;
                return p;
            }())
            .GeoOut()
            .Lazy([](const NodeData& n, const std::function<const FieldPtr(const std::string&)>&) -> std::vector<std::string> {
                return n.Number("use") != 0 ? std::vector<std::string>{} : std::vector<std::string>{"geometry"};
            })
            .Run([](ExecContext& c) {
                if (!c.Flag("use"))
                    return c.Set("geometry", c.Geometry());
                GeometrySet g;
                std::string error;
                if (!LoadGeometry(c.Property("path").Text, g, error))
                    return c.Error("保存済みの形状を読み込めません: " + error);
                c.Set("geometry", std::move(g));
            });
        NodeBuilder(list, "bounding_box", "Bounding Box", "Utility", "形状を囲む箱と、その最小・最大座標", "範囲 bounds size")
            .GeoIn()
            .GeoOut("box", "Bounding Box", SocketType::Mesh)
            .Out("min", "Min", SocketType::Vector)
            .Out("max", "Max", SocketType::Vector)
            .Run([](ExecContext& c) {
                const Bounds b = c.SharedGeometry("geometry")->ComputeBounds();
                if (!b.Valid())
                    return;
                Mesh m;
                auto& p = m.Positions.Write();
                for (int i = 0; i < 8; ++i)
                    p.push_back({i & 1 ? b.Hi.x : b.Lo.x, i & 2 ? b.Hi.y : b.Lo.y, i & 4 ? b.Hi.z : b.Lo.z});
                m.AddFace({0, 4, 6, 2}), m.AddFace({1, 3, 7, 5}), m.AddFace({0, 1, 5, 4});
                m.AddFace({2, 6, 7, 3}), m.AddFace({0, 2, 3, 1}), m.AddFace({4, 5, 7, 6});
                GeometrySet g;
                g.Set(std::move(m));
                c.Set("box", std::move(g));
                c.Set("min", Fields::Constant(b.Lo)), c.Set("max", Fields::Constant(b.Hi));
            });
    }
}
