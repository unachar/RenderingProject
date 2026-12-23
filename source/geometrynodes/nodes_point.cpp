// 点の散布とインスタンス
#include "geoparallel.h"
#include "nodehelpers.h"

namespace GeoNodes
{
    namespace
    {
        constexpr SocketUse kField = SocketUse::Field;

        // 三角形ごとに「面積 × 最大密度」個の候補を出し、密度で間引く。三角形だけで結果が決まるので並列・GPU でも同じ点になる
        struct Scatter
        {
            std::vector<Float3> Positions, Normals;
            std::vector<int32_t> Ids, Triangles;
            std::vector<Float3> Barycentric;
        };
        bool ScatterOnFaces(const Mesh& tri, const std::vector<float>& density, const std::vector<uint8_t>& selected, uint32_t seed, size_t limit, Scatter& out, size_t& wanted)
        {
            const size_t n = tri.FaceCount();
            std::vector<uint32_t> first(n + 1);
            const auto& p = tri.Positions.Get();
            double total = 0;
            for (size_t t = 0; t < n; ++t)
            {
                const int32_t a = tri.CornerVerts[t * 3], b = tri.CornerVerts[t * 3 + 1], c = tri.CornerVerts[t * 3 + 2];
                const float area = Length(Cross(p[b] - p[a], p[c] - p[a])) * 0.5f;
                const float top = (std::max)({density[t * 3], density[t * 3 + 1], density[t * 3 + 2], 0.0f});
                const float expected = selected[t] && std::isfinite(top) ? area * top : 0;
                total += expected;
                if (total > static_cast<double>(limit) * 4) // 確保する前に止める
                    return wanted = static_cast<size_t>(total), false;
                first[t + 1] = first[t] + static_cast<uint32_t>(std::floor(expected + Unit(HashU32(static_cast<uint32_t>(t), seed))));
            }
            const size_t count = first[n];
            std::vector<uint8_t> keep(count);
            std::vector<Float3> w(count);
            std::vector<int32_t> owner(count);
            ParallelFor(n, 1024, [&](size_t begin, size_t end) {
                for (size_t t = begin; t < end; ++t)
                    for (uint32_t i = first[t]; i < first[t + 1]; ++i)
                    {
                        uint32_t h = HashU32(static_cast<uint32_t>(t), i - first[t], seed);
                        const float u = std::sqrt(Unit(h)), v = Unit(h = HashU32(h + 1));
                        w[i] = {1 - u, u * (1 - v), u * v};
                        const float d = density[t * 3] * w[i].x + density[t * 3 + 1] * w[i].y + density[t * 3 + 2] * w[i].z;
                        const float top = (std::max)({density[t * 3], density[t * 3 + 1], density[t * 3 + 2]});
                        keep[i] = Unit(HashU32(h + 2)) * top < d;
                        owner[i] = static_cast<int32_t>(t);
                    }
            });
            const auto& normals = tri.SmoothShade ? tri.VertexNormals() : tri.FaceNormals();
            for (size_t i = 0; i < count; ++i)
            {
                if (!keep[i])
                    continue;
                const int32_t t = owner[i];
                const int32_t a = tri.CornerVerts[t * 3], b = tri.CornerVerts[t * 3 + 1], c = tri.CornerVerts[t * 3 + 2];
                out.Positions.push_back(p[a] * w[i].x + p[b] * w[i].y + p[c] * w[i].z);
                out.Normals.push_back(tri.SmoothShade ? Normalize(normals[a] * w[i].x + normals[b] * w[i].y + normals[c] * w[i].z) : normals[t]);
                out.Ids.push_back(static_cast<int32_t>(HashU32(static_cast<uint32_t>(t), i - first[t]) & 0xffffff));
                out.Triangles.push_back(t), out.Barycentric.push_back(w[i]);
            }
            wanted = out.Positions.size();
            return wanted <= limit;
        }

        // 先に来た点を優先して、minimum より近い点を取り除く
        std::vector<uint8_t> PoissonKeep(const std::vector<Float3>& p, float minimum)
        {
            std::vector<uint8_t> keep(p.size(), 1);
            const PointGrid grid(p, minimum);
            for (size_t i = 0; i < p.size(); ++i)
                if (keep[i])
                    grid.Visit(p[i], minimum, [&](int32_t j, float) { keep[j] &= j <= static_cast<int32_t>(i); });
            return keep;
        }

        void ForInstances(ExecContext& c, const std::function<void(const FieldContext&, Instances&, const std::vector<uint8_t>&)>& fn)
        {
            GeometrySet g = c.Geometry("instances");
            if (g.InstanceData)
            {
                const auto source = g.InstanceData;
                const FieldContext context = FieldContext::On(*source);
                const auto mask = EvaluateMask(context, c.Field("selection"));
                fn(context, g.WriteInstances(), mask);
            }
            else if (!g.Empty())
                c.Warn("インスタンスがありません");
            c.Set("instances", std::move(g));
        }

        NodeBuilder InstanceNode(std::vector<NodeDesc>& list, const char* type, const char* name, const char* description, const char* keywords)
        {
            NodeBuilder b(list, type, name, "Instance", description, keywords);
            b.GeoIn("instances", "Instances", SocketType::Instances).Selection();
            return b;
        }
    }

    void RegisterPointNodes(std::vector<NodeDesc>& list)
    {
        NodeBuilder(list, "distribute_points_on_faces", "Distribute Points on Faces", "Point", "面の上に点を散らします。Density に模様をつなぐと、場所ごとに密度を変えられます", "散布 scatter 配置 植生 poisson")
            .Enum("method", "方式", {"Random", "Poisson Disk"})
            .GeoIn("mesh", "Mesh", SocketType::Mesh).Selection().FloatIn("density", "Density", 10, 0, 1e5f, kField).FloatIn("distance", "Distance Min", 0.1f, 0.0001f, 1e4f).IntIn("seed", "Seed", 0, 0, 100000)
            .GeoOut("points", "Points", SocketType::Points).Out("normal", "Normal", SocketType::Vector, SocketUse::Source).Out("rotation", "Rotation", SocketType::Vector, SocketUse::Source).Gpu()
            .Refine([](const Document&, const NodeData& n, NodeSockets& s) { if (n.Number("method") == 0) s.Inputs.erase(s.Inputs.begin() + 3); })
            .Run([](ExecContext& c) {
                const GeometrySet g = c.Geometry("mesh");
                c.Set("normal", Fields::Attribute("normal", SocketType::Vector)), c.Set("rotation", Fields::Attribute("rotation", SocketType::Vector));
                if (!RequireMesh(c, g))
                    return;
                const Mesh tri = Triangulated(*g.MeshData);
                const auto density = EvaluateAs<float>(FieldContext::On(tri, Domain::Corner), c.Field("density"));
                const auto mask = EvaluateMask(FieldContext::On(tri, Domain::Face), c.Field("selection"));
                Scatter s;
                size_t wanted = 0;
                if (!ScatterOnFaces(tri, density, mask, static_cast<uint32_t>(c.Int("seed")), c.Settings.MaxPoints, s, wanted))
                    return c.Error("点が多すぎます（約 " + std::to_string(wanted) + " / 上限 " + std::to_string(c.Settings.MaxPoints) + "）。Density を下げてください");
                PointCloud points;
                // 面の属性を点へ引き継ぐ
                for (const auto& a : tri.Attributes.All())
                {
                    const GArray corner = AdaptDomain(tri, *a.Data, a.On, Domain::Corner);
                    GArray data = MakeArray(a.Type(), s.Positions.size());
                    std::visit([&](auto& d) {
                        using A = std::decay_t<decltype(d)>;
                        const A& v = std::get<A>(corner);
                        for (size_t i = 0; i < d.size(); ++i)
                        {
                            const int32_t t = s.Triangles[i] * 3;
                            const Float3& w = s.Barycentric[i];
                            if constexpr (std::is_same_v<A, std::vector<uint8_t>> || std::is_same_v<A, std::vector<int32_t>>)
                                d[i] = v[t + (w.x >= w.y && w.x >= w.z ? 0 : (w.y >= w.z ? 1 : 2))];
                            else
                                d[i] = v[t] * w.x + v[t + 1] * w.y + v[t + 2] * w.z;
                        }
                    }, data);
                    points.Attributes.Set(a.Name, Domain::Point, std::move(data));
                }
                std::vector<Float3> rotation(s.Normals.size());
                for (size_t i = 0; i < rotation.size(); ++i)
                    rotation[i] = AlignYToVector(s.Normals[i]);
                points.Positions.Set(std::move(s.Positions));
                points.Attributes.Set("normal", Domain::Point, std::move(s.Normals));
                points.Attributes.Set("rotation", Domain::Point, std::move(rotation));
                points.Attributes.Set("id", Domain::Point, std::move(s.Ids));
                if (c.Enum("method") == 1)
                    points = FilterPoints(points, PoissonKeep(points.Positions.Get(), c.Float("distance")));
                GeometrySet out;
                out.Set(std::move(points));
                c.Set("points", std::move(out));
            });
        NodeBuilder(list, "distribute_points_in_volume", "Distribute Points in Volume", "Point", "ボリューム・SDF・閉じたメッシュの内側に点を散らします", "散布 内部 scatter inside")
            .Enum("method", "方式", {"Random", "Grid"})
            .GeoIn().FloatIn("density", "Density", 10, 0, 1e5f).FloatIn("spacing", "Spacing", 0.2f, 0.001f, 1e4f).IntIn("seed", "Seed", 0, 0, 100000)
            .GeoOut("points", "Points", SocketType::Points)
            .Refine([](const Document&, const NodeData& n, NodeSockets& s) { s.Inputs.erase(s.Inputs.begin() + (n.Number("method") == 0 ? 2 : 1)); })
            .Run([](ExecContext& c) {
                const GeometrySet g = c.Geometry();
                const Bounds box = g.ComputeBounds(false);
                if (!box.Valid())
                    return;
                const Float3 size = box.Size();
                std::vector<Float3> p;
                const uint32_t seed = static_cast<uint32_t>(c.Int("seed"));
                if (c.Enum("method") == 0)
                {
                    const double count = double(size.x) * size.y * size.z * c.Float("density");
                    if (count > double(c.Settings.MaxPoints) * 4)
                        return c.Error("点が多すぎます。Density を下げてください");
                    p.resize(static_cast<size_t>(count));
                    for (size_t i = 0; i < p.size(); ++i)
                    {
                        uint32_t h = HashU32(static_cast<uint32_t>(i), seed);
                        const float x = Unit(h), y = Unit(h = HashU32(h + 1)), z = Unit(HashU32(h + 2));
                        p[i] = box.Lo + Float3{x, y, z} * size;
                    }
                }
                else
                {
                    const float s = c.Float("spacing");
                    const double count = (size.x / s + 1.0) * (size.y / s + 1.0) * (size.z / s + 1.0);
                    if (count > double(c.Settings.MaxPoints) * 4)
                        return c.Error("点が多すぎます。Spacing を広げてください");
                    for (float z = box.Lo.z + s * 0.5f; z < box.Hi.z; z += s)
                        for (float y = box.Lo.y + s * 0.5f; y < box.Hi.y; y += s)
                            for (float x = box.Lo.x + s * 0.5f; x < box.Hi.x; x += s)
                                p.push_back({x, y, z});
                }
                std::vector<uint8_t> keep(p.size());
                if (g.SdfData)
                {
                    std::vector<float> d(p.size());
                    CompileSdf(g.SdfData->Root).RunScalar(p.data(), p.size(), d.data());
                    for (size_t i = 0; i < p.size(); ++i)
                        keep[i] = d[i] < 0;
                }
                if (g.VolumeData)
                    for (size_t i = 0; i < p.size(); ++i) // 密度を確率とみなす
                        keep[i] |= Unit(HashU32(static_cast<uint32_t>(i), seed ^ 0x5bd1e995u)) < g.VolumeData->Sample(p[i]);
                if (g.MeshData)
                {
                    const TriangleTree tree(*g.MeshData);
                    ParallelFor(p.size(), 256, [&](size_t b, size_t e) {
                        for (size_t i = b; i < e; ++i)
                            keep[i] |= tree.WindingNumber(p[i]) > 0.5f;
                    });
                }
                PointCloud points;
                std::vector<int32_t> id(p.size());
                std::iota(id.begin(), id.end(), 0);
                points.Positions.Set(std::move(p)), points.Attributes.Set("id", Domain::Point, std::move(id));
                GeometrySet out;
                out.Set(FilterPoints(points, keep));
                c.Set("points", std::move(out));
            });
        NodeBuilder(list, "points", "Points", "Point", "指定した個数の点を作ります。位置は Field で決められます", "点 generate array 配列")
            .IntIn("count", "Count", 10, 0, 4000000).VecIn("position", "Position", {}, kField).FloatIn("radius", "Radius", 0.1f, 0, 1000, kField)
            .GeoOut("points", "Points", SocketType::Points)
            .Run([](ExecContext& c) {
                const size_t n = static_cast<size_t>((std::max)(c.Int("count"), 0));
                if (!CheckBudget(c, n, c.Settings.MaxPoints, "点の数"))
                    return;
                PointCloud p;
                p.Positions.Set(std::vector<Float3>(n));
                auto r = Evaluate(FieldContext::On(p), {Fields::Convert(c.Field("position"), SocketType::Vector), Fields::Convert(c.Field("radius"), SocketType::Float)});
                p.Positions.Set(std::move(std::get<std::vector<Float3>>(r[0])));
                p.Attributes.Set("radius", Domain::Point, std::move(r[1]));
                GeometrySet g;
                g.Set(std::move(p));
                c.Set("points", std::move(g));
            });
        NodeBuilder(list, "mesh_to_points", "Mesh to Points", "Point", "頂点または面の中心を点にします", "頂点 点 vertices faces")
            .GeoIn("mesh", "Mesh", SocketType::Mesh).Selection().Enum("domain", "ドメイン", {"Point", "Face"})
            .GeoOut("points", "Points", SocketType::Points)
            .Run([](ExecContext& c) {
                const GeometrySet g = c.Geometry("mesh");
                if (!RequireMesh(c, g))
                    return;
                const FieldContext context = FieldContext::On(*g.MeshData, c.Enum("domain") == 1 ? Domain::Face : Domain::Point);
                PointCloud p;
                p.Positions.Set(std::vector<Float3>(context.Positions()));
                p.Attributes.Set("normal", Domain::Point, std::vector<Float3>(context.Normals()));
                for (const auto& a : g.MeshData->Attributes.All())
                    p.Attributes.Set(a.Name, Domain::Point, AdaptDomain(*g.MeshData, *a.Data, a.On, context.On()));
                GeometrySet out;
                out.Set(FilterPoints(p, EvaluateMask(context, c.Field("selection"))));
                c.Set("points", std::move(out));
            });

        NodeBuilder(list, "instance_on_points", "Instance on Points", "Instance", "点の位置に形状を並べます。形状は複製せず参照するので、大量に置いても軽く動きます", "配置 複製 instance scatter 並べる")
            .GeoIn("points", "Points").Selection().GeoIn("instance", "Instance")
            .BoolIn("pick", "Pick Instance", false).IntIn("index", "Instance Index", 0, 0, 1000000, kField).Tip("Pick Instance が有効なとき、Instance に含まれるどれを置くかを選びます")
            .VecIn("rotation", "Rotation", {}, kField).AsAngle().VecIn("scale", "Scale", Float3(1.0f), kField, -1000, 1000)
            .GeoOut("instances", "Instances", SocketType::Instances).Gpu()
            .Run([](ExecContext& c) {
                const GeometrySet g = c.Geometry("points");
                const auto source = c.SharedGeometry("instance");
                if (source->Empty())
                    return;
                std::vector<Prototype> prototypes;
                std::vector<Matrix> local;
                if (c.Bool("pick") && source->InstanceData)
                {
                    const Instances& in = *source->InstanceData;
                    for (size_t i = 0; i < in.Count(); ++i)
                    {
                        prototypes.push_back(in.Prototypes[in.PrototypeIndex[i]]);
                        Matrix m = in.Transforms[i]; // 選んで置くときは元の位置を使わず、向きと大きさだけを残す
                        m.m[3][0] = m.m[3][1] = m.m[3][2] = 0;
                        local.push_back(m);
                    }
                }
                else
                    prototypes.push_back({source, ""}), local.emplace_back();
                if (prototypes.empty())
                    return;
                std::vector<GeometrySet> parts;
                const auto place = [&](const FieldContext& context, const AttributeSet& attributes, const auto& owner) {
                    if (!CheckBudget(c, context.Size(), c.Settings.MaxInstances, "インスタンス数"))
                        return;
                    auto r = Evaluate(context, {Fields::Convert(c.Field("selection"), SocketType::Bool), Fields::Convert(c.Field("index"), SocketType::Int),
                                                Fields::Convert(c.Field("rotation"), SocketType::Vector), Fields::Convert(c.Field("scale"), SocketType::Vector)});
                    const auto& mask = std::get<std::vector<uint8_t>>(r[0]);
                    const auto& index = std::get<std::vector<int32_t>>(r[1]);
                    const auto &rotation = std::get<std::vector<Float3>>(r[2]), &scale = std::get<std::vector<Float3>>(r[3]);
                    const auto& p = context.Positions();
                    Instances out;
                    std::vector<int32_t> slots, kept;
                    for (const auto& q : prototypes)
                        slots.push_back(out.AddPrototype(q));
                    for (size_t i = 0; i < mask.size(); ++i)
                        if (mask[i])
                            kept.push_back(static_cast<int32_t>(i));
                    std::vector<int32_t> prototype(kept.size());
                    std::vector<Matrix> transforms(kept.size());
                    ParallelFor(kept.size(), 2048, [&](size_t b, size_t e) {
                        for (size_t k = b; k < e; ++k)
                        {
                            const int32_t i = kept[k], n = static_cast<int32_t>(slots.size());
                            const int32_t pick = ((index[i] % n) + n) % n;
                            prototype[k] = slots[pick];
                            transforms[k] = local[pick] * Matrix::Compose(p[i], rotation[i], scale[i]);
                        }
                    });
                    out.PrototypeIndex.Set(std::move(prototype)), out.Transforms.Set(std::move(transforms));
                    for (const auto& a : attributes.All())
                        if (a.Name != "normal" && a.Name != "rotation" && a.Name != "uv" && a.On == Domain::Point)
                            out.Attributes.Set(a.Name, Domain::Instance, Gather(*a.Data, kept));
                    (void)owner;
                    GeometrySet part;
                    part.Set(std::move(out));
                    parts.push_back(std::move(part));
                };
                if (g.Points)
                    place(FieldContext::On(*g.Points), g.Points->Attributes, *g.Points);
                if (g.MeshData)
                    place(FieldContext::On(*g.MeshData, Domain::Point), g.MeshData->Attributes, *g.MeshData);
                if (g.CurveData)
                    place(FieldContext::On(*g.CurveData, Domain::Point), g.CurveData->Attributes, *g.CurveData);
                c.Set("instances", Join(parts));
            });
        NodeBuilder(list, "geometry_to_instance", "Geometry to Instance", "Instance", "入力ごとに 1 個のインスタンスにします。Pick Instance で選び分ける部品を作るときに使います", "部品 parts library variation")
            .GeoIn().Multi().GeoOut("instances", "Instances", SocketType::Instances)
            .Run([](ExecContext& c) {
                Instances out;
                std::vector<int32_t> index;
                for (auto& g : c.Geometries("geometry"))
                {
                    out.Prototypes.push_back({std::make_shared<const GeometrySet>(g), ""});
                    index.push_back(static_cast<int32_t>(index.size()));
                }
                out.Transforms.Set(std::vector<Matrix>(index.size())), out.PrototypeIndex.Set(std::move(index));
                GeometrySet g;
                g.Set(std::move(out));
                c.Set("instances", std::move(g));
            });
        NodeBuilder(list, "realize_instances", "Realize Instances", "Instance", "インスタンスを実際のメッシュに展開します。個別に変形したいときだけ使ってください", "実体化 展開 apply")
            .GeoIn().GeoOut()
            .Run([](ExecContext& c) {
                GeometrySet g = c.Geometry();
                std::string error;
                if (!RealizeInstances(g, c.Settings.MaxTriangles, error))
                    c.Error(error);
                c.Set("geometry", std::move(g));
            });
        InstanceNode(list, "translate_instances", "Translate Instances", "インスタンスを動かします", "移動 move offset")
            .VecIn("translation", "Translation", {}, kField).BoolIn("local", "Local Space", true).GeoOut("instances", "Instances", SocketType::Instances)
            .Run([](ExecContext& c) {
                ForInstances(c, [&](const FieldContext& context, Instances& in, const std::vector<uint8_t>& mask) {
                    const auto t = EvaluateAs<Float3>(context, c.Field("translation"));
                    auto& m = in.Transforms.Write();
                    for (size_t i = 0; i < m.size(); ++i)
                        if (mask[i])
                            m[i] = c.Bool("local") ? Matrix::Translate(t[i]) * m[i] : m[i] * Matrix::Translate(t[i]);
                });
            });
        InstanceNode(list, "rotate_instances", "Rotate Instances", "インスタンスをそれぞれの中心で回します", "回転 spin")
            .VecIn("rotation", "Rotation", {}, kField).AsAngle().BoolIn("local", "Local Space", true).GeoOut("instances", "Instances", SocketType::Instances)
            .Run([](ExecContext& c) {
                ForInstances(c, [&](const FieldContext& context, Instances& in, const std::vector<uint8_t>& mask) {
                    const auto r = EvaluateAs<Float3>(context, c.Field("rotation"));
                    auto& m = in.Transforms.Write();
                    for (size_t i = 0; i < m.size(); ++i)
                        if (mask[i])
                        {
                            const Matrix rotation = Matrix::Rotate(r[i]);
                            const Float3 t = m[i].Translation();
                            m[i] = c.Bool("local") ? rotation * m[i] : m[i] * Matrix::Translate(-t) * rotation * Matrix::Translate(t);
                        }
                });
            });
        InstanceNode(list, "scale_instances", "Scale Instances", "インスタンスの大きさを変えます", "拡大 縮小 size")
            .VecIn("scale", "Scale", Float3(1.0f), kField).GeoOut("instances", "Instances", SocketType::Instances)
            .Run([](ExecContext& c) {
                ForInstances(c, [&](const FieldContext& context, Instances& in, const std::vector<uint8_t>& mask) {
                    const auto s = EvaluateAs<Float3>(context, c.Field("scale"));
                    auto& m = in.Transforms.Write();
                    for (size_t i = 0; i < m.size(); ++i)
                        if (mask[i])
                            m[i] = Matrix::Scale(s[i]) * m[i];
                });
            });
        InstanceNode(list, "randomize_instances", "Randomize Instances", "位置・向き・大きさをまとめてばらつかせます", "ばらつき 乱数 random variation jitter")
            .VecIn("offset", "Offset Range", {}).VecIn("rotation", "Rotation Range", {0, kPi, 0}).AsAngle().FloatIn("scale_min", "Scale Min", 0.8f, 0, 100).FloatIn("scale_max", "Scale Max", 1.2f, 0, 100).IntIn("seed", "Seed", 0, 0, 100000)
            .GeoOut("instances", "Instances", SocketType::Instances)
            .Run([](ExecContext& c) {
                ForInstances(c, [&](const FieldContext& context, Instances& in, const std::vector<uint8_t>& mask) {
                    const auto id = EvaluateAs<int32_t>(context, Fields::Id());
                    const Float3 offset = c.Vec("offset"), rotation = c.Vec("rotation");
                    const uint32_t seed = static_cast<uint32_t>(c.Int("seed"));
                    auto& m = in.Transforms.Write();
                    for (size_t i = 0; i < m.size(); ++i)
                    {
                        if (!mask[i])
                            continue;
                        uint32_t h = HashU32(static_cast<uint32_t>(id[i]), seed);
                        float r[7];
                        for (float& v : r)
                            v = Unit(h = HashU32(h + 0x9e3779b9u));
                        const auto range = [&](int k, const Float3& v) { return Float3{(r[k] * 2 - 1) * v.x, (r[k + 1] * 2 - 1) * v.y, (r[k + 2] * 2 - 1) * v.z}; };
                        m[i] = Matrix::Compose(range(0, offset), range(3, rotation), Float3(Lerp(c.Float("scale_min"), c.Float("scale_max"), r[6]))) * m[i];
                    }
                });
            });
        NodeBuilder(list, "instance_selection", "Instance Selection", "Instance", "インスタンスを選ぶ条件（Field）を作ります。Delete Geometry や Scale Instances の Selection につなぎます", "選択 probability prototype")
            .Enum("mode", "条件", {"Probability", "Prototype", "Sphere"})
            .FloatIn("probability", "Probability", 0.5f, 0, 1).IntIn("prototype", "Prototype", 0, 0, 100000).VecIn("center", "Center", {}).FloatIn("radius", "Radius", 1, 0, 1e6f).IntIn("seed", "Seed", 0, 0, 100000)
            .Out("selection", "Selection", SocketType::Bool, SocketUse::Source)
            .Refine([](const Document&, const NodeData& n, NodeSockets& s) {
                const int mode = static_cast<int>(n.Number("mode"));
                std::vector<SocketDecl> in;
                for (int k : mode == 0 ? std::vector<int>{0, 4} : (mode == 1 ? std::vector<int>{1} : std::vector<int>{2, 3}))
                    in.push_back(s.Inputs[k]);
                s.Inputs = in;
            })
            .Run([](ExecContext& c) {
                if (c.Enum("mode") == 0)
                {
                    const FieldPtr r = Fields::Op(GEO_OP_RANDOM, SocketType::Vector, {Fields::Id(), c.Field("seed")});
                    c.Set("selection", Fields::Op(GEO_OP_LESS, SocketType::Bool, {Fields::Op(GEO_OP_COMPONENT, SocketType::Float, {r}, {0}), c.Field("probability")}));
                }
                else if (c.Enum("mode") == 1)
                    c.Set("selection", Fields::Op(GEO_OP_EQUAL, SocketType::Bool, {Fields::Attribute(".prototype", SocketType::Int), c.Field("prototype")}, {0.5f}));
                else
                    c.Set("selection", Fields::Op(GEO_OP_LESS_EQUAL, SocketType::Bool,
                                                  {Fields::Op(GEO_OP_LENGTH, SocketType::Float, {Fields::Op(GEO_OP_SUB, SocketType::Vector, {Fields::Position(), c.Field("center")})}), c.Field("radius")}));
            });
        InstanceNode(list, "instance_culling", "Instance Culling", "基準点から離れるほど間引きます。視錐台と遮蔽のカリングは描画側が毎フレーム行います", "間引き 距離 distance lod density")
            .VecIn("center", "Center", {}).FloatIn("start", "Start Distance", 50, 0, 1e6f).FloatIn("end", "End Distance", 200, 0, 1e6f).FloatIn("compensation", "Size Compensation", 0.5f, 0, 1).Tip("間引いた分だけ残りを大きくして、遠景の密度感を保ちます")
            .GeoOut("instances", "Instances", SocketType::Instances)
            .Run([](ExecContext& c) {
                GeometrySet g = c.Geometry("instances");
                if (g.InstanceData)
                {
                    const auto in = g.InstanceData;
                    const FieldContext context = FieldContext::On(*in);
                    const auto mask = EvaluateMask(context, c.Field("selection"));
                    const auto id = EvaluateAs<int32_t>(context, Fields::Id());
                    std::vector<uint8_t> keep(in->Count(), 1);
                    auto& m = g.WriteInstances().Transforms.Write();
                    const float start = c.Float("start"), end = (std::max)(c.Float("end"), start + 1e-3f);
                    for (size_t i = 0; i < keep.size(); ++i)
                    {
                        if (!mask[i])
                            continue;
                        const float t = std::clamp((Length(m[i].Translation() - c.Vec("center")) - start) / (end - start), 0.0f, 1.0f), density = 1 - t;
                        keep[i] = Unit(HashU32(static_cast<uint32_t>(id[i]), 0x43554c4cu)) < density;
                        if (keep[i])
                            m[i] = Matrix::Scale(Float3(Lerp(1, (std::min)(1 / std::sqrt((std::max)(density, 0.1f)), 3.0f), c.Float("compensation")))) * m[i];
                    }
                    g.Set(FilterInstances(*g.InstanceData, keep));
                }
                c.Set("instances", std::move(g));
            });
    }
}
