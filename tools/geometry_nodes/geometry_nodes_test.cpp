// Geometry Nodes コアの単体テスト（描画なし）。失敗した条件を表示し、1 つでもあれば終了コード 1
#include "../../source/geometrynodes/geometryio.h"
#include "../../source/geometrynodes/geoparallel.h"
#include "../../source/geometrynodes/graphbuilder.h"
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <numeric>
#include <set>

using namespace GeoNodes;

static int g_Failed = 0, g_Checked = 0;
static void Check(bool ok, const char* text, int line)
{
    ++g_Checked;
    if (!ok)
        ++g_Failed, std::printf("FAILED line %d  %s\n", line, text);
}
#define CHECK(...) Check(static_cast<bool>(__VA_ARGS__), #__VA_ARGS__, __LINE__)
#define NEAR(a, b, e) CHECK(std::fabs(double(a) - double(b)) <= (e))

using Port = GraphBuilder::Port;

static EvalResult Run(const Document& d, EvalSettings s = {})
{
    Evaluator e;
    return e.Run(d, s);
}
static void PrintErrors(const EvalResult& r)
{
    for (const auto& [key, report] : r.Reports)
        for (const auto& m : report.Messages)
            if (m.What == Message::Level::Error)
                std::printf("  error: %s\n", m.Text.c_str());
}
static double Volume6(const Mesh& in)
{
    const Mesh m = Triangulated(in);
    double v = 0;
    for (size_t f = 0; f < m.FaceCount(); ++f)
        v += Dot(m.Positions[m.CornerVerts[f * 3]], Cross(m.Positions[m.CornerVerts[f * 3 + 1]], m.Positions[m.CornerVerts[f * 3 + 2]]));
    return v / 6;
}
static bool Closed(const Mesh& m) // どの辺も、向きの違う 2 面が共有する
{
    std::map<std::pair<int, int>, int> edges;
    for (size_t f = 0; f < m.FaceCount(); ++f)
        for (int c = m.FaceOffsets[f]; c < m.FaceOffsets[f + 1]; ++c)
            ++edges[{m.CornerVerts[c], m.CornerVerts[c + 1 < m.FaceOffsets[f + 1] ? c + 1 : m.FaceOffsets[f]]}];
    for (const auto& [e, n] : edges)
        if (n != 1 || !edges.count({e.second, e.first}))
            return false;
    return true;
}

static void TestMath()
{
    const Matrix m = Matrix::Compose({1, 2, 3}, {0.3f, -0.7f, 1.1f}, {2, 1, 0.5f});
    Matrix inverse;
    CHECK(m.InverseAffine(inverse));
    const Float3 p{0.4f, -2, 5}, q = inverse.Point(m.Point(p));
    NEAR(Length(q - p), 0, 1e-4);
    const Float3 e{0.4f, -0.9f, 2.1f}, r = EulerFromMatrix(Matrix::Rotate(e));
    NEAR(Length(r - e), 0, 1e-4);
    for (const Float3& d : {Float3{0, 1, 0}, {0, -1, 0}, {1, 0, 0}, {0.3f, 0.5f, -0.8f}})
        NEAR(Length(Matrix::Rotate(AlignYToVector(d)).Vector({0, 1, 0}) - Normalize(d)), 0, 1e-3);
    CHECK(ToInt(2.5f) == 3 && ToInt(-1.4f) == -1 && Convert<uint8_t>(-1.0f) == 0);
    std::vector<int> hits(100000);
    ParallelFor(hits.size(), 100, [&](size_t b, size_t e2) { for (size_t i = b; i < e2; ++i) ++hits[i]; });
    CHECK(std::all_of(hits.begin(), hits.end(), [](int v) { return v == 1; }));
}

static void TestPrimitives()
{
    struct Case
    {
        const char* Type;
        double Volume, Tolerance;
        bool Closed;
    };
    for (const Case& c : {Case{"mesh_cube", 1, 1e-4, true}, {"mesh_sphere", 0.5236, 0.02, true}, {"mesh_icosphere", 0.5236, 0.02, true}, {"mesh_cylinder", 0.7854, 0.01, true},
                          {"mesh_cone", 0.2618, 0.01, true}, {"mesh_torus", 0.2221, 0.01, true}, {"mesh_capsule", 0.1636, 0.005, true}, {"mesh_grid", 0, 1e-6, false},
                          {"mesh_plane", 0, 1e-6, false}, {"mesh_circle", 0, 1e-6, false}})
    {
        GraphBuilder b;
        b.Finish(b.Add(c.Type, 0, 0));
        const auto r = Run(b.Doc);
        CHECK(!r.HasError && r.Geometry.MeshData);
        std::string error;
        const Mesh& m = *r.Geometry.MeshData;
        CHECK(m.Validate(error));
        CHECK(m.Attributes.Find("uv"));
        NEAR(Volume6(m), c.Volume, c.Tolerance);
        if (Closed(m) != c.Closed)
            std::printf("  %s\n", c.Type);
        CHECK(Closed(m) == c.Closed);
        if (!c.Closed)
            CHECK(m.FaceNormals()[0].y > 0.99f);
    }
}

static void TestFields()
{
    GraphBuilder b;
    const Port grid = b.Add("mesh_grid", 0, 0), pos = b.Add("position", 0, 200), sep = b.Add("separate_xyz", 100, 200), sine = b.Add("math", 200, 200), comb = b.Add("combine_xyz", 300, 200), set = b.Add("set_position", 400, 0);
    b.Prop(sine, "operation", 18).Set(grid, "size_x", 10.f).Set(grid, "size_z", 10.f);
    b.Link(pos, sep, "vector").Link(b.Out(sep, "x"), sine, "a").Link(sine, comb, "y").Link(grid, set, "geometry").Link(comb, set, "offset").Finish(set);
    const auto r = Run(b.Doc);
    CHECK(!r.HasError);
    for (const auto& p : r.Geometry.MeshData->Positions.Get())
        NEAR(p.y, std::sin(p.x), 1e-5);
    // Field を単一値ソケットへはつなげない
    CHECK(b.Doc.CheckLink("main", sine.Node, "value", grid.Node, "size_x") == LinkStatus::FieldToSingle);
    CHECK(b.Doc.CheckLink("main", set.Node, "geometry", grid.Node, "size_x") == LinkStatus::TypeMismatch);
    CHECK(b.Doc.CheckLink("main", comb.Node, "vector", sine.Node, "a") == LinkStatus::Cycle);
    CHECK(b.Doc.CheckLink("main", comb.Node, "vector", comb.Node, "x") == LinkStatus::SameNode);
    // 定数だけの計算は単一値になる
    GraphBuilder k;
    const Port v = k.Add("math", 0, 0), cube = k.Add("mesh_cube", 200, 0);
    k.Set(v, "a", 2.f).Set(v, "b", 3.f).Prop(v, "operation", 2).Link(v, cube, "size").Finish(cube);
    NEAR(Volume6(*Run(k.Doc).Geometry.MeshData), 216, 1e-2);

    // ドメイン変換：面の選択を頂点へ移すと「すべての面が選ばれている頂点」だけになる
    Mesh m = *r.Geometry.MeshData;
    std::vector<uint8_t> face(m.FaceCount());
    face[0] = 1;
    const auto point = std::get<std::vector<uint8_t>>(AdaptDomain(m, face, Domain::Face, Domain::Point));
    CHECK(std::accumulate(point.begin(), point.end(), 0) == 1);
    const auto corner = std::get<std::vector<uint8_t>>(AdaptDomain(m, face, Domain::Face, Domain::Corner));
    CHECK(std::accumulate(corner.begin(), corner.end(), 0) == 4);
    std::vector<float> value(m.VertexCount());
    for (size_t i = 0; i < value.size(); ++i)
        value[i] = m.Positions[i].x;
    const auto edge = std::get<std::vector<float>>(AdaptDomain(m, value, Domain::Point, Domain::Edge));
    NEAR(edge[3], (value[m.Topo().Edges[3].A] + value[m.Topo().Edges[3].B]) * 0.5f, 1e-5);
}

static void TestProcessing()
{
    // 押し出し：1 面だけ押し出した立方体は閉じたまま体積が増える
    GraphBuilder b;
    const Port cube = b.Add("mesh_cube", 0, 0), normal = b.Add("normal", 0, 100), sep = b.Add("separate_xyz", 100, 100), up = b.Add("compare", 200, 100), ex = b.Add("extrude_mesh", 300, 0);
    b.Set(up, "b", 0.5f).Set(ex, "scale", 1.f).Link(normal, sep, "vector").Link(b.Out(sep, "y"), up, "a").Link(cube, ex, "geometry").Link(up, ex, "selection").Finish(ex);
    auto r = Run(b.Doc);
    CHECK(Closed(*r.Geometry.MeshData));
    NEAR(Volume6(*r.Geometry.MeshData), 2, 1e-4);
    CHECK(r.Geometry.MeshData->FaceCount() == 10);

    GraphBuilder s;
    const Port c2 = s.Add("mesh_cube", 0, 0), sub = s.Add("subdivide_mesh", 100, 0);
    s.Prop(sub, "smooth", 1).Set(sub, "level", 3.f).Link(c2, sub, "geometry").Finish(sub);
    r = Run(s.Doc);
    CHECK(Closed(*r.Geometry.MeshData) && r.Geometry.MeshData->FaceCount() == 6 * 64);
    CHECK(Volume6(*r.Geometry.MeshData) > 0.3 && Volume6(*r.Geometry.MeshData) < 0.6);

    // 三角形化とマージ
    GraphBuilder t;
    const Port c3 = t.Add("mesh_cube", 0, 0), tri = t.Add("triangulate", 100, 0), merge = t.Add("merge_by_distance", 200, 0);
    t.Set(c3, "vx", 4.f).Set(c3, "vy", 5.f).Set(c3, "vz", 6.f).Link(c3, tri, "geometry").Link(tri, merge, "geometry").Finish(merge);
    r = Run(t.Doc);
    NEAR(Volume6(*r.Geometry.MeshData), 1, 1e-4);
    CHECK(r.Geometry.MeshData->TriangleCount() == r.Geometry.MeshData->FaceCount());

    // ブーリアン：立方体 − 球
    GraphBuilder d;
    const Port a = d.Add("mesh_cube", 0, 0), ball = d.Add("mesh_icosphere", 0, 100), sum = d.Add("mesh_boolean", 200, 0);
    d.Set(ball, "radius", 0.4f).Set(sum, "voxel_size", 0.025f).Link(a, sum, "a").Link(ball, sum, "b").Finish(sum);
    r = Run(d.Doc);
    CHECK(Closed(*r.Geometry.MeshData));
    NEAR(Volume6(*r.Geometry.MeshData), 1 - 0.268, 0.02);

    // 鏡映しても外向き
    GraphBuilder f;
    const Port c4 = f.Add("mesh_cube", 0, 0), flip = f.Add("transform_geometry", 100, 0);
    f.Set(flip, "scale", Float3{-1, 1, 1}).Link(c4, flip, "geometry").Finish(flip);
    NEAR(Volume6(*Run(f.Doc).Geometry.MeshData), 1, 1e-4);
}

static void TestInstances()
{
    GraphBuilder b;
    const Port grid = b.Add("mesh_grid", 0, 0), points = b.Add("distribute_points_on_faces", 100, 0), cube = b.Add("mesh_cube", 100, 200), inst = b.Add("instance_on_points", 300, 0), random = b.Add("randomize_instances", 400, 0), realize = b.Add("realize_instances", 500, 0);
    b.Set(grid, "size_x", 10.f).Set(grid, "size_z", 10.f).Set(cube, "size", 0.1f).Set(points, "density", 20.f);
    b.Link(grid, points, "mesh").Link(points, inst, "points").Link(cube, inst, "instance").Link(b.Out(points, "rotation"), inst, "rotation").Link(inst, random, "instances").Finish(random);
    const auto r = Run(b.Doc);
    const size_t n = r.Geometry.InstanceData->Count();
    CHECK(n > 1900 && n < 2100);
    CHECK(r.Geometry.InstanceData->Prototypes.size() == 1);
    b.Link(random, realize, "geometry").Finish(realize);
    const auto e = Run(b.Doc);
    CHECK(e.Geometry.MeshData->FaceCount() == n * 6);
    std::string error;
    CHECK(e.Geometry.MeshData->Validate(error));
    // 同じ設定なら必ず同じ点になる
    const auto again = Run(b.Doc);
    CHECK(again.Geometry.MeshData->Positions.Get() == e.Geometry.MeshData->Positions.Get());
    // 片方だけが色を持つ形状を結合しても、持たない側は黒にならない
    GraphBuilder j;
    const Port red = j.Add("mesh_cube", 0, 0), paint = j.Add("attribute_to_material", 100, 0), plain = j.Add("mesh_cube", 0, 200), both = j.Add("join_geometry", 200, 0);
    j.Set(paint, "color", Float4{1, 0, 0, 1}).Link(red, paint, "geometry").Link(paint, both, "geometry").Link(plain, both, "geometry").Finish(both);
    const auto joined = Run(j.Doc).Geometry;
    const auto colors = std::get<std::vector<Float4>>(*joined.MeshData->Attributes.Find("color")->Data);
    CHECK(colors.size() == 48 && colors.front() == Float4(1, 0, 0, 1) && colors.back() == Float4(1, 1, 1, 1));
    // ポアソンディスク：最小距離を守る
    b.Prop(points, "method", 1).Set(points, "distance", 0.3f).Set(points, "density", 60.f);
    b.Finish(points);
    const auto p = Run(b.Doc).Geometry.Points->Positions.Get();
    CHECK(p.size() > 300);
    bool apart = true;
    for (size_t i = 0; i < p.size(); ++i)
        for (size_t j = i + 1; j < p.size(); ++j)
            apart &= Length(p[i] - p[j]) >= 0.2999f;
    CHECK(apart);
}

static void TestCurves()
{
    GraphBuilder b;
    const Port path = b.Add("curve_bezier", 0, 0), profile = b.Add("curve_circle", 0, 200), mesh = b.Add("curve_to_mesh", 200, 0), length = b.Add("curve_length", 200, 200);
    b.Set(profile, "radius", 0.1f).Link(path, mesh, "curve").Link(profile, mesh, "profile").Finish(mesh);
    const auto r = Run(b.Doc);
    CHECK(Closed(*r.Geometry.MeshData));
    CHECK(Volume6(*r.Geometry.MeshData) > 0.05);
    // 閉じた線の管も、ねじれずに閉じる
    GraphBuilder c;
    const Port ring = c.Add("curve_circle", 0, 0), p2 = c.Add("curve_circle", 0, 200), tube = c.Add("curve_to_mesh", 200, 0);
    c.Set(ring, "radius", 1.f).Set(ring, "resolution", 64.f).Set(p2, "radius", 0.2f).Link(ring, tube, "curve").Link(p2, tube, "profile").Finish(tube);
    const auto t = Run(c.Doc);
    CHECK(Closed(*t.Geometry.MeshData));
    NEAR(Volume6(*t.Geometry.MeshData), 2 * kPi * 1 * kPi * 0.04, 0.02);
    // 長さ
    GraphBuilder l;
    const Port line = l.Add("curve_line", 0, 0), len = l.Add("curve_length", 100, 0), cube = l.Add("mesh_cube", 200, 0);
    l.Set(line, "end", Float3{0, 2, 0}).Link(line, len, "curve").Link(len, cube, "size").Finish(cube);
    NEAR(Volume6(*Run(l.Doc).Geometry.MeshData), 8, 1e-3);
    (void)length;
}

static void TestSdf()
{
    for (const int method : {0, 1})
    {
        GraphBuilder b;
        const Port box = b.Add("sdf_box", 0, 0), ball = b.Add("sdf_sphere", 0, 200), cut = b.Add("sdf_subtraction", 200, 0), mesh = b.Add("sdf_to_mesh", 300, 0);
        b.Set(ball, "radius", 0.4f).Prop(mesh, "method", method).Set(mesh, "voxel_size", 0.04f).Link(box, cut, "a").Link(ball, cut, "b").Link(cut, mesh, "sdf").Finish(mesh);
        const auto r = Run(b.Doc);
        PrintErrors(r);
        CHECK(Closed(*r.Geometry.MeshData));
        NEAR(Volume6(*r.Geometry.MeshData), 1 - 0.268, method ? 0.01 : 0.03);
        if (method) // 角が残る
        {
            const Bounds box3 = r.Geometry.MeshData->ComputeBounds();
            NEAR(box3.Hi.x, 0.5, 0.004);
        }
    }
    // メッシュ → SDF → メッシュ
    GraphBuilder b;
    const Port ico = b.Add("mesh_icosphere", 0, 0), sdf = b.Add("mesh_to_sdf", 100, 0), back = b.Add("sdf_to_mesh", 200, 0);
    b.Link(ico, sdf, "mesh").Link(sdf, back, "sdf").Finish(back);
    const auto r = Run(b.Doc);
    CHECK(Closed(*r.Geometry.MeshData));
    NEAR(Volume6(*r.Geometry.MeshData), 0.5236, 0.03);
    // 式は CPU の直接計算と一致する
    const SdfPtr s = SdfNode::Combine(SdfNode::Op::Union, SdfNode::Leaf(SdfNode::Op::Sphere, {1}), SdfNode::Transform(SdfNode::Leaf(SdfNode::Op::Sphere, {1}), Matrix::Translate({3, 0, 0})), 0);
    const std::vector<Float3> p{{0, 0, 0}, {3, 0, 0}, {1.5f, 0, 0}, {0, 5, 0}};
    float d[4];
    CompileSdf(s).RunScalar(p.data(), 4, d);
    NEAR(d[0], -1, 1e-5), NEAR(d[1], -1, 1e-5), NEAR(d[2], 0.5, 1e-5), NEAR(d[3], 4, 1e-5);
    // 近傍探索と総当たりの一致
    const Mesh& m = *r.Geometry.MeshData;
    const TriangleTree tree(m);
    NEAR(tree.WindingNumber({0, 0, 0}), 1, 0.02), NEAR(tree.WindingNumber({3, 0, 0}), 0, 0.02);
    const auto hit = tree.Nearest({2, 0.3f, 0.1f});
    float best = 1e9f;
    const Mesh& tri = tree.Triangles();
    for (size_t t = 0; t < tri.FaceCount(); ++t)
        for (int k = 0; k < 3; ++k)
            best = (std::min)(best, Length(tri.Positions[tri.CornerVerts[t * 3 + k]] - Float3{2, 0.3f, 0.1f}));
    CHECK(std::sqrt(hit.Distance2) <= best + 1e-5f && std::sqrt(hit.Distance2) > best - 0.05f);
}

static void TestZones()
{
    // 反復：0.5 倍ずつ小さくなる箱
    GraphBuilder b;
    const Port cube = b.Add("mesh_cube", -200, 0);
    const int out = b.Doc.AddZone("main", false, {0, 0});
    const int in = b.Doc.Root().Find(out)->Pair;
    const Port scale = b.Add("transform_geometry", 200, 0);
    b.Set(scale, "scale", 0.5f).Set({in, ""}, "iterations", 4.f);
    b.Link(cube, {in, ""}, "geometry").Link({in, "geometry"}, scale, "geometry").Link(scale, {out, ""}, "geometry").Finish({out, "geometry"});
    const auto r = Run(b.Doc);
    PrintErrors(r);
    NEAR(Volume6(*r.Geometry.MeshData), std::pow(0.5, 12), 1e-7);
    // ゾーンの中から外へは直接つなげない
    const Port outer = b.Add("join_geometry", 600, 200);
    b.Finish(outer);
    CHECK(b.Doc.CheckLink("main", scale.Node, "geometry", outer.Node, "geometry") == LinkStatus::ZoneCrossing);

    // シミュレーション：1 フレームに 1 ずつ動く。巻き戻しと先送りで同じ結果になる
    GraphBuilder s;
    const Port c2 = s.Add("mesh_cube", -200, 0);
    const int so = s.Doc.AddZone("main", true, {0, 0}), si = s.Doc.Root().Find(so)->Pair;
    const Port move = s.Add("transform_geometry", 200, 0);
    s.Set(move, "translation", Float3{1, 0, 0}).Link(c2, {si, ""}, "geometry").Link({si, "geometry"}, move, "geometry").Link(move, {so, ""}, "geometry").Finish({so, "geometry"});
    Evaluator e;
    const auto at = [&](int frame) {
        EvalSettings settings;
        settings.Frame = frame, settings.Time = frame / 60.0;
        return e.Run(s.Doc, settings).Geometry.ComputeBounds().Center().x;
    };
    NEAR(at(0), 0, 1e-5), NEAR(at(5), 5, 1e-5), NEAR(at(2), 2, 1e-5), NEAR(at(40), 40, 1e-4);
    s.Set(move, "translation", Float3{2, 0, 0});
    NEAR(at(5), 10, 1e-5); // 中身を変えたら最初から計算し直す
}

static void TestGroupsAndFiles()
{
    GraphBuilder b;
    const Port cube = b.Add("mesh_cube", 0, 0), a = b.Add("transform_geometry", 200, 0), c = b.Add("transform_geometry", 400, 0);
    b.Set(a, "scale", 2.f).Set(c, "translation", Float3{5, 0, 0}).Link(cube, a, "geometry").Link(a, c, "geometry").Finish(c);
    const auto before = Run(b.Doc).Geometry.ComputeBounds();
    std::string error;
    const int group = b.Doc.MakeGroup("main", {a.Node, c.Node}, "Move", error);
    CHECK(group && b.Doc.Graphs.size() == 2);
    const auto grouped = Run(b.Doc);
    CHECK(!grouped.HasError);
    CHECK(grouped.Geometry.ComputeBounds().Lo == before.Lo && grouped.Geometry.ComputeBounds().Hi == before.Hi);
    // グループの中のノードも経路付きで報告される
    CHECK(grouped.Report(EvalResult::ChildPath(0, group), a.Node));
    // 自分自身を含むグループは作れない
    CHECK(b.Doc.GroupContains(b.Doc.Graphs[1].Id, b.Doc.Graphs[1].Id));

    Document loaded;
    const std::string json = b.Doc.ToJson();
    CHECK(Document::FromJson(json, loaded, error));
    CHECK(loaded.ToJson() == json);
    CHECK(loaded.Sanitize().empty());
    CHECK(Run(loaded).Geometry.ComputeBounds().Hi == before.Hi);
    CHECK(!Document::FromJson("{\"format\":1}", loaded, error) && !Document::FromJson("not json", loaded, error));
    CHECK(!Document::FromJson("{\"format\":\"RenderingProject.GeometryGraph\",\"version\":99,\"graphs\":[]}", loaded, error));

    CHECK(b.Doc.Ungroup("main", group, error));
    CHECK(Run(b.Doc).Geometry.ComputeBounds().Hi == before.Hi);

    // 途中のノードを消して素通しでつなぎ直す
    const size_t links = b.Doc.Root().Links.size();
    const int middle = b.Doc.Root().InputLink(b.Output().Node, "geometry")->FromNode;
    b.Doc.RemoveNodes("main", {middle}, true);
    CHECK(b.Doc.Root().Links.size() == links - 1 && !Run(b.Doc).Geometry.Empty());

    // ベイク
    const auto path = (std::filesystem::temp_directory_path() / "geometry_nodes_bake_test.geoset").string();
    GraphBuilder k;
    const Port grid = k.Add("mesh_grid", 0, 0), pts = k.Add("distribute_points_on_faces", 100, 0), box = k.Add("mesh_cube", 100, 100), inst = k.Add("instance_on_points", 200, 0);
    k.Link(grid, pts, "mesh").Link(pts, inst, "points").Link(box, inst, "instance").Finish(inst);
    const GeometrySet g = Run(k.Doc).Geometry;
    GeometrySet back;
    CHECK(SaveGeometry(path, g, error) && LoadGeometry(path, back, error));
    CHECK(back.InstanceData->Count() == g.InstanceData->Count() && back.ComputeBounds().Hi == g.ComputeBounds().Hi);
    std::filesystem::resize_file(path, std::filesystem::file_size(path) / 2);
    CHECK(!LoadGeometry(path, back, error));
    std::filesystem::remove(path);
}

static void TestCacheAndLazy()
{
    GraphBuilder b;
    const Port ico = b.Add("mesh_icosphere", 0, 0), noise = b.Add("perlin_noise", 0, 100), disp = b.Add("displacement", 200, 0), smooth = b.Add("smooth_geometry", 400, 0);
    b.Link(ico, disp, "geometry").Link(noise, disp, "height").Link(disp, smooth, "geometry").Finish(smooth);
    Evaluator e;
    auto r = e.Run(b.Doc, {});
    CHECK(r.Executed == 4 && r.CacheHits == 0);
    r = e.Run(b.Doc, {});
    CHECK(r.Executed == 0 && r.CacheHits == 4);
    b.Set(smooth, "iterations", 9.f); // 末端だけを変えたら、そこだけ計算する
    r = e.Run(b.Doc, {});
    CHECK(r.Executed == 1 && r.CacheHits == 3);
    b.Set(disp, "scale", 0.3f);
    CHECK(e.Run(b.Doc, {}).Executed == 2);
    // ミュートは素通し
    b.Doc.Root().Find(disp.Node)->Muted = true;
    NEAR(Volume6(*e.Run(b.Doc, {}).Geometry.MeshData), 0.49, 0.06);

    // Switch：選ばれない側は評価しない
    GraphBuilder s;
    const Port cube = s.Add("mesh_cube", 0, 0), heavy = s.Add("mesh_icosphere", 0, 100), pick = s.Add("switch", 200, 0);
    s.Link(cube, pick, "false").Link(heavy, pick, "true").Finish(pick);
    auto q = Run(s.Doc);
    CHECK(q.Report(0, cube.Node) && !q.Report(0, heavy.Node));
    s.Set(pick, "switch", 1.f);
    q = Run(s.Doc);
    CHECK(!q.Report(0, cube.Node) && q.Report(0, heavy.Node));

    // キャッシュの上限
    EvalSettings small;
    small.CacheBytes = 1;
    e.Run(b.Doc, small);
    CHECK(e.CacheBytes() <= 1);

    // 取り消し
    std::atomic<bool> cancel{true};
    CHECK(e.Run(b.Doc, {}, &cancel).Cancelled);

    // 非同期：最後の依頼の結果が届く
    AsyncEvaluator async;
    uint64_t last = 0;
    for (int i = 1; i <= 20; ++i)
    {
        b.Set(ico, "radius", float(i));
        last = async.Submit(std::make_shared<const Document>(b.Doc), {});
    }
    std::shared_ptr<const EvalResult> result;
    for (int i = 0; i < 2000 && async.CompletedRequest() != last; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    result = async.Poll();
    CHECK(result && result->Geometry.ComputeBounds().Hi.x > 18);

    // 上限を超える要求はエラーになり、落ちない
    GraphBuilder big;
    const Port g = big.Add("mesh_grid", 0, 0), p = big.Add("distribute_points_on_faces", 100, 0);
    big.Set(g, "size_x", 100000.f).Set(g, "size_z", 100000.f).Set(p, "density", 100000.f).Link(g, p, "mesh").Finish(p);
    CHECK(Run(big.Doc).HasError);
}

// すべてのノードを既定値で 1 回ずつ実行する。クラッシュ・壊れたメッシュ・未実装の検出
static void TestEveryNode()
{
    const auto& library = NodeLibrary::Get();
    std::set<std::string> missing;
    int executed = 0;
    for (const auto& desc : library.All())
    {
        if (desc.Special)
            continue;
        if (!desc.Execute)
        {
            missing.insert(desc.Type);
            continue;
        }
        std::vector<int> variants{0};
        for (const auto& p : desc.Properties)
            if (p.What == PropertyDecl::Kind::Enum && p.Options.size() > variants.size())
            {
                variants.clear();
                for (size_t i = 0; i < p.Options.size(); ++i)
                    variants.push_back(static_cast<int>(i));
            }
        for (int variant : variants)
        {
            GraphBuilder b;
            const Port node = b.Add(desc.Type.c_str(), 0, 0);
            for (const auto& p : desc.Properties)
                if (p.What == PropertyDecl::Kind::Enum && variant < static_cast<int>(p.Options.size()))
                    b.Prop(node, p.Id.c_str(), variant);
            const auto sockets = b.Sockets(node.Node);
            for (const auto& i : sockets.Inputs)
            {
                if (!IsGeometry(i.Type))
                    continue;
                Port source;
                switch (i.Type)
                {
                    case SocketType::Points: source = b.Add("points", -200, 0); break;
                    case SocketType::Curve: source = b.Add("curve_circle", -200, 0); break;
                    case SocketType::Sdf: source = b.Add("sdf_sphere", -200, 0); break;
                    case SocketType::Volume: source = b.Add("density_field", -200, 0); break;
                    case SocketType::Instances: {
                        const Port cube = b.Add("mesh_cube", -400, 0);
                        source = b.Add("instance_on_points", -200, 0);
                        b.Link(b.Add("points", -400, 100), source, "points").Link(cube, source, "instance");
                        break;
                    }
                    default: source = b.Add("mesh_grid", -200, 0); break;
                }
                b.Link(source, node, i.Id.c_str());
            }
            // 出力を 1 つずつ評価する。Field は Set Position に流して実際に計算させる
            for (const auto& o : sockets.Outputs)
            {
                GraphBuilder c = b;
                if (IsGeometry(o.Type))
                    c.Finish(c.Out(node, o.Id.c_str()));
                else if (IsNumeric(o.Type))
                {
                    const Port grid = c.Add("mesh_grid", 0, 300), set = c.Add("set_position", 200, 0);
                    c.Link(grid, set, "geometry").Link(c.Out(node, o.Id.c_str()), set, "offset").Finish(set);
                }
                else
                    continue;
                const auto r = Run(c.Doc);
                ++executed;
                if (r.HasError && desc.Type != "bake" && desc.Type != "store_named_attribute")
                    std::printf("  node %s variant %d output %s\n", desc.Type.c_str(), variant, o.Id.c_str()), PrintErrors(r), CHECK(!r.HasError);
                std::string error;
                if (r.Geometry.MeshData && !r.Geometry.MeshData->Validate(error))
                    std::printf("  node %s: %s\n", desc.Type.c_str(), error.c_str()), CHECK(false);
            }
        }
    }
    for (const auto& m : missing)
        std::printf("  not implemented: %s\n", m.c_str());
    CHECK(missing.empty());
    std::printf("%zu node types, %d evaluations\n", library.All().size(), executed);
}

int main(int argc, char** argv) // 引数でテスト名を絞れる（並列に実行するため）
{
    const std::pair<const char*, void (*)()> tests[] = {
        {"math", TestMath}, {"primitives", TestPrimitives}, {"fields", TestFields}, {"processing", TestProcessing}, {"instances", TestInstances}, {"curves", TestCurves},
        {"sdf", TestSdf}, {"zones", TestZones}, {"groups", TestGroupsAndFiles}, {"cache", TestCacheAndLazy}, {"nodes", TestEveryNode}};
    for (const auto& [name, run] : tests)
        if (argc < 2 || std::any_of(argv + 1, argv + argc, [&](const char* a) { return !std::strcmp(a, name); }))
            run();
    std::printf("%d checks, %d failed\n", g_Checked, g_Failed);
    return g_Failed ? 1 : 0;
}
