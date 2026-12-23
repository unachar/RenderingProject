// 属性とマテリアル
#include "geoparallel.h"
#include "nodehelpers.h"

namespace GeoNodes
{
    namespace
    {
        constexpr SocketUse kField = SocketUse::Field;
        const std::vector<const char*> kTypeNames{"Float", "Integer", "Boolean", "Vector", "Color"};
        constexpr SocketType kTypes[] = {SocketType::Float, SocketType::Int, SocketType::Bool, SocketType::Vector, SocketType::Color};
        const std::vector<const char*> kDomainNames{"Point", "Edge", "Face", "Face Corner", "Spline", "Instance"};
        constexpr Domain kDomains[] = {Domain::Point, Domain::Edge, Domain::Face, Domain::Corner, Domain::Spline, Domain::Instance};

        SocketType TypeOf(const NodeData& n) { return kTypes[std::clamp(static_cast<int>(n.Number("type")), 0, 4)]; }
        Domain DomainOf(ExecContext& c) { return kDomains[std::clamp(c.Enum("domain"), 0, 5)]; }

        PropertyDecl NameProperty(const char* value = "")
        {
            PropertyDecl p;
            p.Id = "name", p.Name = "属性名", p.What = PropertyDecl::Kind::Text, p.Default.Text = value;
            return p;
        }

        // 値を評価して、そのドメインを持つすべてのコンポーネントへ保存する。書き込んだ数を返す
        int Store(GeometrySet& g, const std::string& name, Domain domain, const FieldPtr& value, const FieldPtr& selection)
        {
            int written = 0;
            const auto merge = [&](const FieldContext& context, const AttributeSet& existing) {
                auto r = Evaluate(context, {value, Fields::Convert(selection, SocketType::Bool)});
                const auto& mask = std::get<std::vector<uint8_t>>(r[1]);
                if (std::find(mask.begin(), mask.end(), uint8_t{0}) != mask.end())
                {
                    GArray old;
                    if (!existing.Find(name) || !context.Lookup(name, old))
                        old = MakeArray(value->Type, context.Size());
                    old = ConvertArray(old, value->Type);
                    std::visit([&](auto& d) {
                        const auto& o = std::get<std::decay_t<decltype(d)>>(old);
                        for (size_t i = 0; i < d.size(); ++i)
                            if (!mask[i])
                                d[i] = o[i];
                    }, r[0]);
                }
                ++written;
                return std::move(r[0]);
            };
            if (g.MeshData && domain <= Domain::Corner)
            {
                auto data = merge(FieldContext::On(*g.MeshData, domain), g.MeshData->Attributes);
                g.WriteMesh().Attributes.Set(name, domain, std::move(data));
            }
            if (g.Points && domain == Domain::Point)
            {
                auto data = merge(FieldContext::On(*g.Points), g.Points->Attributes);
                g.WritePoints().Attributes.Set(name, domain, std::move(data));
            }
            if (g.CurveData && (domain == Domain::Point || domain == Domain::Spline))
            {
                auto data = merge(FieldContext::On(*g.CurveData, domain), g.CurveData->Attributes);
                g.WriteCurves().Attributes.Set(name, domain, std::move(data));
            }
            if (g.InstanceData && domain == Domain::Instance)
            {
                auto data = merge(FieldContext::On(*g.InstanceData), g.InstanceData->Attributes);
                g.WriteInstances().Attributes.Set(name, domain, std::move(data));
            }
            return written;
        }

        // 別ジオメトリの値を番号や位置で引く Field
        struct Sampler final : FieldBarrier
        {
            enum class Mode
            {
                Index, NearestPoint, NearestSurface
            } How = Mode::Index;
            std::vector<Float3> Points; // PointGrid が参照するので、この構造体と寿命をそろえる
            std::unique_ptr<PointGrid> Grid;
            std::unique_ptr<TriangleTree> Tree;
            GArray Values; // NearestSurface では三角形の角ごと
            enum class Result
            {
                Value, Position, Distance, Normal, Index
            } Want = Result::Value;

            GArray Evaluate(const FieldContext& context, const std::vector<GArray>& in) const override
            {
                const size_t n = context.Size();
                if (How == Mode::Index)
                {
                    const auto& index = std::get<std::vector<int32_t>>(in[0]);
                    const int32_t size = static_cast<int32_t>(ArraySize(Values));
                    if (size == 0)
                        return MakeArray(ArrayType(Values), n);
                    std::vector<int32_t> clamped(n);
                    for (size_t i = 0; i < n; ++i)
                        clamped[i] = std::clamp(index[i], 0, size - 1);
                    return Gather(Values, clamped);
                }
                const auto& p = std::get<std::vector<Float3>>(in[0]);
                if (How == Mode::NearestPoint)
                {
                    std::vector<int32_t> nearest(n);
                    std::vector<float> distance(n);
                    ParallelFor(n, 512, [&](size_t b, size_t e) {
                        for (size_t i = b; i < e; ++i)
                        {
                            float d2;
                            nearest[i] = (std::max)(Grid->Nearest(p[i], d2), 0), distance[i] = std::sqrt(d2);
                        }
                    });
                    if (Want == Result::Distance)
                        return distance;
                    if (Want == Result::Index)
                        return nearest;
                    if (Points.empty())
                        return MakeArray(Want == Result::Position ? SocketType::Vector : ArrayType(Values), n);
                    return Gather(Want == Result::Position ? GArray(Points) : Values, nearest);
                }
                std::vector<TriangleTree::Hit> hits(n);
                ParallelFor(n, 256, [&](size_t b, size_t e) {
                    for (size_t i = b; i < e; ++i)
                        hits[i] = Tree->Nearest(p[i]);
                });
                if (Want == Result::Distance)
                {
                    std::vector<float> out(n);
                    for (size_t i = 0; i < n; ++i)
                        out[i] = hits[i].Triangle < 0 ? 0 : std::sqrt(hits[i].Distance2);
                    return out;
                }
                if (Want == Result::Position || Want == Result::Normal)
                {
                    std::vector<Float3> out(n);
                    for (size_t i = 0; i < n; ++i)
                        if (hits[i].Triangle >= 0)
                            out[i] = Want == Result::Position ? hits[i].Position : Tree->Triangles().FaceNormals()[hits[i].Triangle];
                    return out;
                }
                GArray out = MakeArray(ArrayType(Values), n);
                std::visit([&](auto& d) {
                    using A = std::decay_t<decltype(d)>;
                    const A& v = std::get<A>(Values);
                    for (size_t i = 0; i < n; ++i)
                    {
                        const int32_t t = hits[i].Triangle * 3;
                        const Float3& w = hits[i].Barycentric;
                        if (t < 0)
                            continue;
                        if constexpr (std::is_same_v<A, std::vector<uint8_t>> || std::is_same_v<A, std::vector<int32_t>>)
                            d[i] = v[t + (w.x >= w.y && w.x >= w.z ? 0 : (w.y >= w.z ? 1 : 2))];
                        else
                            d[i] = v[t] * w.x + v[t + 1] * w.y + v[t + 2] * w.z;
                    }
                }, out);
                return out;
            }
        };

        // 値を読む対象のコンポーネント（メッシュ → 点 → カーブ → インスタンスの順に、あるもの）
        bool SourceContext(const GeometrySet& g, Domain domain, FieldContext& context)
        {
            if (g.MeshData && domain <= Domain::Corner)
                return context = FieldContext::On(*g.MeshData, domain), true;
            if (g.Points && domain == Domain::Point)
                return context = FieldContext::On(*g.Points), true;
            if (g.CurveData && (domain == Domain::Point || domain == Domain::Spline))
                return context = FieldContext::On(*g.CurveData, domain), true;
            if (g.InstanceData && domain == Domain::Instance)
                return context = FieldContext::On(*g.InstanceData), true;
            return false;
        }

        bool HasAttribute(const GeometrySet& g, const std::string& name)
        {
            return (g.MeshData && g.MeshData->Attributes.Find(name)) || (g.Points && g.Points->Attributes.Find(name)) ||
                   (g.CurveData && g.CurveData->Attributes.Find(name)) || (g.InstanceData && g.InstanceData->Attributes.Find(name));
        }

        void AssignMaterial(GeometrySet& g, const std::string& material, const FieldPtr& selection)
        {
            if (g.MeshData)
            {
                const int32_t slot = g.MaterialSlot(material);
                const FieldContext context = FieldContext::On(*g.MeshData, Domain::Face);
                const auto mask = EvaluateMask(context, selection);
                GArray old;
                std::vector<int32_t> index(g.MeshData->FaceCount());
                if (context.Lookup("material_index", old))
                    index = ConvertTo<int32_t>(std::move(old));
                for (size_t i = 0; i < index.size(); ++i)
                    index[i] = mask[i] ? slot : index[i];
                g.WriteMesh().Attributes.Set("material_index", Domain::Face, std::move(index));
            }
            if (g.InstanceData) // 参照先の形状にも割り当てる
            {
                Instances& in = g.WriteInstances();
                for (auto& p : in.Prototypes)
                    if (p.Geometry)
                    {
                        GeometrySet child = *p.Geometry;
                        AssignMaterial(child, material, selection);
                        p.Geometry = std::make_shared<const GeometrySet>(std::move(child));
                    }
            }
            if (g.SdfData)
            {
                auto s = std::make_shared<Sdf>(*g.SdfData);
                s->Material = material, g.SdfData = s;
            }
            if (g.VolumeData)
            {
                Volume v = *g.VolumeData;
                v.Material = material, g.Set(std::move(v));
            }
        }
    }

    void RegisterAttributeNodes(std::vector<NodeDesc>& list)
    {
        const char* const kAttribute = "Attribute";
        const auto typed = [](size_t input, size_t output) {
            return [input, output](const Document&, const NodeData& n, NodeSockets& s) {
                if (input != SIZE_MAX)
                    s.Inputs[input].Type = TypeOf(n);
                if (output != SIZE_MAX)
                    s.Outputs[output].Type = TypeOf(n);
            };
        };
        NodeBuilder(list, "store_named_attribute", "Store Named Attribute", kAttribute, "計算した値に名前を付けて形状に保存します。\"uv\" と \"color\" は描画にも使われます", "保存 属性 write color uv")
            .Prop(NameProperty("value")).Enum("type", "型", kTypeNames).Enum("domain", "ドメイン", kDomainNames)
            .GeoIn().Selection().FloatIn("value", "Value", 0, -1e6f, 1e6f, kField).GeoOut()
            .Refine(typed(2, SIZE_MAX))
            .Run([](ExecContext& c) {
                GeometrySet g = c.Geometry();
                const std::string name = c.Property("name").Text;
                if (name.empty() || name == "position" || name[0] == '.')
                    c.Error(name == "position" ? "位置は Set Position で変えてください" : "属性名を入力してください（先頭の「.」は内部用です）");
                else if (!Store(g, name, DomainOf(c), c.Field("value"), c.Field("selection")) && !g.Empty())
                    c.Warn(std::string("この形状には ") + DomainName(DomainOf(c)) + " ドメインがありません");
                c.Set("geometry", std::move(g));
            });
        NodeBuilder(list, "named_attribute", "Named Attribute", kAttribute, "名前を付けて保存した値を読み出します。無い場合は 0 です", "読み出し 属性 read")
            .Prop(NameProperty("value")).Enum("type", "型", kTypeNames)
            .Out("value", "Value", SocketType::Float, SocketUse::Source)
            .Refine(typed(SIZE_MAX, 0))
            .Run([](ExecContext& c) { c.Set("value", Fields::Attribute(c.Property("name").Text, TypeOf(c.Node))); });
        NodeBuilder(list, "capture_attribute", "Capture Attribute", kAttribute, "この時点の値を記録します。後で形が変わっても、記録した値を使えます", "記録 固定 freeze")
            .Enum("type", "型", kTypeNames).Enum("domain", "ドメイン", kDomainNames)
            .GeoIn().FloatIn("value", "Value", 0, -1e6f, 1e6f, kField).GeoOut().Out("value", "Value", SocketType::Float, SocketUse::Source)
            .Refine(typed(1, 1))
            .Run([](ExecContext& c) {
                GeometrySet g = c.Geometry();
                const std::string name = ".capture_" + std::to_string(c.Key);
                Store(g, name, DomainOf(c), c.Field("value"), Fields::Constant({1, 1, 1, 1}, SocketType::Bool));
                c.Set("geometry", std::move(g)), c.Set("value", Fields::Attribute(name, TypeOf(c.Node)));
            });
        NodeBuilder(list, "remove_attribute", "Remove Attribute", kAttribute, "保存した値を消します", "削除 属性 delete")
            .Prop(NameProperty()).GeoIn().GeoOut()
            .Run([](ExecContext& c) {
                GeometrySet g = c.Geometry();
                const std::string name = c.Property("name").Text;
                if (!HasAttribute(g, name))
                    c.Warn("属性「" + name + "」はありません");
                else
                {
                    if (g.MeshData && g.MeshData->Attributes.Find(name)) g.WriteMesh().Attributes.Remove(name);
                    if (g.Points && g.Points->Attributes.Find(name)) g.WritePoints().Attributes.Remove(name);
                    if (g.CurveData && g.CurveData->Attributes.Find(name)) g.WriteCurves().Attributes.Remove(name);
                    if (g.InstanceData && g.InstanceData->Attributes.Find(name)) g.WriteInstances().Attributes.Remove(name);
                }
                c.Set("geometry", std::move(g));
            });
        NodeBuilder(list, "sample_index", "Sample Index", kAttribute, "別の形状から、番号で値を読み取ります", "番号 取得 lookup")
            .Enum("type", "型", kTypeNames).Enum("domain", "ドメイン", kDomainNames)
            .GeoIn().FloatIn("value", "Value", 0, -1e6f, 1e6f, kField).IntIn("index", "Index", 0, 0, 100000000, kField)
            .Out("value", "Value", SocketType::Float, kField)
            .Refine(typed(1, 0))
            .Run([](ExecContext& c) {
                const GeometrySet g = c.Geometry();
                FieldContext context = FieldContext::On(PointCloud{});
                auto s = std::make_shared<Sampler>();
                s->Values = MakeArray(TypeOf(c.Node), 0);
                if (SourceContext(g, DomainOf(c), context))
                    s->Values = Evaluate(context, {c.Field("value")})[0];
                const FieldPtr index = c.Field("index");
                if (index->IsConstant()) // 番号が決まっていれば単一値として返す（他のノードの単一値ソケットへつなげる）
                {
                    const std::vector<Float3> one(1);
                    const auto v = ConvertTo<Float4>(s->Evaluate(FieldContext::On(one), {std::vector<int32_t>{ToInt(index->Value.x)}}));
                    return c.Set("value", Fields::Constant(v[0], TypeOf(c.Node)));
                }
                c.Set("value", Fields::Barrier(TypeOf(c.Node), {index}, s, c.Key));
            });
        NodeBuilder(list, "sample_nearest", "Sample Nearest", kAttribute, "別の形状の、最も近い点または面の上の値を読み取ります", "最近 近い 転写 transfer closest")
            .Enum("target", "対象", {"Surface", "Points"}).Enum("type", "型", kTypeNames)
            .GeoIn().FloatIn("value", "Value", 0, -1e6f, 1e6f, kField).PositionIn("position", "Sample Position")
            .Out("value", "Value", SocketType::Float, SocketUse::Source)
            .Refine(typed(1, 0))
            .Run([](ExecContext& c) {
                const GeometrySet g = c.Geometry();
                auto s = std::make_shared<Sampler>();
                s->Values = MakeArray(TypeOf(c.Node), 0);
                FieldContext context = FieldContext::On(PointCloud{});
                if (c.Enum("target") == 0 && g.MeshData && g.MeshData->FaceCount())
                {
                    s->How = Sampler::Mode::NearestSurface, s->Tree = std::make_unique<TriangleTree>(*g.MeshData);
                    s->Values = Evaluate(FieldContext::On(s->Tree->Triangles(), Domain::Corner), {c.Field("value")})[0];
                }
                else if (SourceContext(g, Domain::Point, context) && context.Size())
                {
                    s->How = Sampler::Mode::NearestPoint, s->Points = context.Positions();
                    Bounds b;
                    for (const auto& p : s->Points)
                        b.Add(p);
                    s->Grid = std::make_unique<PointGrid>(s->Points, (std::max)(Length(b.Size()) / std::cbrt(float(s->Points.size())), 1e-4f));
                    s->Values = Evaluate(context, {c.Field("value")})[0];
                }
                else
                    return c.Set("value", Fields::Constant(Float4{}, TypeOf(c.Node)));
                c.Set("value", Fields::Barrier(TypeOf(c.Node), {c.Field("position")}, s, c.Key));
            });
        NodeBuilder(list, "geometry_proximity", "Geometry Proximity", kAttribute, "別の形状までの距離と、最も近い位置を求めます", "距離 近さ distance avoid 避ける")
            .Enum("target", "対象", {"Surface", "Points"})
            .GeoIn().PositionIn("position", "Source Position")
            .Out("position", "Position", SocketType::Vector, SocketUse::Source).Out("distance", "Distance", SocketType::Float, SocketUse::Source).Out("normal", "Normal", SocketType::Vector, SocketUse::Source)
            .Run([](ExecContext& c) {
                const GeometrySet g = c.Geometry();
                const bool surface = c.Enum("target") == 0 && g.MeshData && g.MeshData->FaceCount();
                FieldContext context = FieldContext::On(PointCloud{});
                if (!surface && (!SourceContext(g, Domain::Point, context) || !context.Size()))
                    return c.Warn("比べる形状がありません");
                const auto output = [&](const char* id, SocketType type, Sampler::Result want) {
                    auto s = std::make_shared<Sampler>();
                    s->Want = want, s->Values = std::vector<float>();
                    if (surface)
                        s->How = Sampler::Mode::NearestSurface, s->Tree = std::make_unique<TriangleTree>(*g.MeshData);
                    else
                    {
                        s->How = Sampler::Mode::NearestPoint, s->Points = context.Positions();
                        Bounds b;
                        for (const auto& p : s->Points)
                            b.Add(p);
                        s->Grid = std::make_unique<PointGrid>(s->Points, (std::max)(Length(b.Size()) / std::cbrt(float(s->Points.size())), 1e-4f));
                    }
                    c.Set(id, Fields::Barrier(type, {c.Field("position")}, s, Hasher{}.Add(c.Key).Add(uint64_t(want)).Value));
                };
                output("position", SocketType::Vector, Sampler::Result::Position);
                output("distance", SocketType::Float, Sampler::Result::Distance);
                if (surface)
                    output("normal", SocketType::Vector, Sampler::Result::Normal);
            });
        NodeBuilder(list, "attribute_statistic", "Attribute Statistic", kAttribute, "値の平均・最小・最大などを求めます。出力は単一値です", "統計 平均 最小 最大 average min max")
            .Enum("domain", "ドメイン", kDomainNames)
            .GeoIn().Selection().FloatIn("value", "Value", 0, -1e6f, 1e6f, kField)
            .Out("mean", "Mean", SocketType::Float).Out("min", "Min", SocketType::Float).Out("max", "Max", SocketType::Float).Out("sum", "Sum", SocketType::Float).Out("deviation", "Standard Deviation", SocketType::Float).Out("count", "Count", SocketType::Int)
            .Run([](ExecContext& c) {
                const GeometrySet g = c.Geometry();
                FieldContext context = FieldContext::On(PointCloud{});
                if (!SourceContext(g, DomainOf(c), context))
                    return;
                const auto v = EvaluateAs<float>(context, c.Field("value"));
                const auto mask = EvaluateMask(context, c.Field("selection"));
                double sum = 0, square = 0;
                float lo = (std::numeric_limits<float>::max)(), hi = -lo;
                size_t n = 0;
                for (size_t i = 0; i < v.size(); ++i)
                    if (mask[i])
                        sum += v[i], square += double(v[i]) * v[i], lo = (std::min)(lo, v[i]), hi = (std::max)(hi, v[i]), ++n;
                if (!n)
                    lo = hi = 0;
                const double mean = n ? sum / double(n) : 0;
                c.Set("mean", Fields::Constant(float(mean))), c.Set("min", Fields::Constant(lo)), c.Set("max", Fields::Constant(hi)), c.Set("sum", Fields::Constant(float(sum)));
                c.Set("deviation", Fields::Constant(float(n ? std::sqrt((std::max)(square / double(n) - mean * mean, 0.0)) : 0)));
                c.Set("count", Fields::Constant({float(n), 0, 0, 1}, SocketType::Int));
            });

        // ---- マテリアル
        const char* const kMaterial = "Material";
        NodeBuilder(list, "set_material", "Set Material", kMaterial, "面にマテリアルを割り当てます", "マテリアル 割り当て assign")
            .GeoIn().Selection().TextIn("material", "Material", "", SocketType::Material).GeoOut()
            .Run([](ExecContext& c) {
                GeometrySet g = c.Geometry();
                AssignMaterial(g, c.Text("material"), c.Field("selection"));
                c.Set("geometry", std::move(g));
            });
        NodeBuilder(list, "replace_material", "Replace Material", kMaterial, "使われているマテリアルを別のものに差し替えます", "置き換え swap")
            .GeoIn().TextIn("old", "Old", "", SocketType::Material).TextIn("new", "New", "", SocketType::Material).GeoOut()
            .Run([](ExecContext& c) {
                const std::string from = c.Text("old"), to = c.Text("new");
                int count = 0;
                std::function<void(GeometrySet&)> replace = [&](GeometrySet& g) {
                    for (auto& m : g.Materials)
                        if (m == from)
                            m = to, ++count;
                    if (g.InstanceData)
                        for (auto& p : g.WriteInstances().Prototypes)
                            if (p.Geometry)
                            {
                                GeometrySet child = *p.Geometry;
                                replace(child);
                                p.Geometry = std::make_shared<const GeometrySet>(std::move(child));
                            }
                };
                GeometrySet g = c.Geometry();
                replace(g);
                if (!count && !g.Empty())
                    c.Info("差し替えるマテリアルは使われていません");
                c.Set("geometry", std::move(g));
            });
        NodeBuilder(list, "material_selection", "Material Selection", kMaterial, "指定したマテリアルの面を選びます", "選択 マテリアル")
            .GeoIn().TextIn("material", "Material", "", SocketType::Material).Out("selection", "Selection", SocketType::Bool, SocketUse::Source)
            .Run([](ExecContext& c) {
                const auto g = c.SharedGeometry("geometry");
                int slot = -1;
                for (size_t i = 0; i < g->Materials.size(); ++i)
                    if (g->Materials[i] == c.Text("material"))
                        slot = static_cast<int>(i);
                c.Set("selection", Fields::Op(GEO_OP_EQUAL, SocketType::Bool, {Fields::Attribute("material_index", SocketType::Int), Fields::Constant({float(slot), 0, 0, 1}, SocketType::Int)}, {0.5f}));
            });
        NodeBuilder(list, "material_index", "Material Index", kMaterial, "面のマテリアル番号", "番号 slot")
            .Out("index", "Index", SocketType::Int, SocketUse::Source)
            .Run([](ExecContext& c) { c.Set("index", Fields::Attribute("material_index", SocketType::Int)); });
        NodeBuilder(list, "attribute_to_material", "Attribute to Material Parameter", kMaterial, "値を頂点カラーか UV に書き込みます。Material Graph の Vertex Color / Texture Coordinate ノードから読めます", "頂点カラー vertex color uv 受け渡し")
            .Enum("target", "書き込み先", {"Vertex Color RGB", "Vertex Color Alpha", "UV"})
            .GeoIn().ColorIn("color", "Color", {1, 1, 1, 1}, kField).FloatIn("value", "Value", 1, 0, 1, kField).VecIn("uv", "UV", {}, kField).GeoOut()
            .Refine([](const Document&, const NodeData& n, NodeSockets& s) {
                const int target = std::clamp(static_cast<int>(n.Number("target")), 0, 2);
                s.Inputs = {s.Inputs[0], s.Inputs[1 + target]};
            })
            .Run([](ExecContext& c) {
                GeometrySet g = c.Geometry();
                const FieldPtr all = Fields::Constant({1, 1, 1, 1}, SocketType::Bool);
                const auto store = [&](const char* name, const FieldPtr& value) {
                    if (g.InstanceData && !g.MeshData)
                        Store(g, name, Domain::Instance, value, all);
                    Store(g, name, Domain::Corner, value, all);
                    if (g.Points || g.CurveData)
                        Store(g, name, Domain::Point, value, all);
                };
                if (c.Enum("target") == 0)
                    store("color", c.Field("color"));
                else if (c.Enum("target") == 1)
                    store("alpha", c.Field("value"));
                else
                    store("uv", c.Field("uv"));
                c.Set("geometry", std::move(g));
            });
    }
}
