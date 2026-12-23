// SDF とボリューム
#include "geoparallel.h"
#include "nodehelpers.h"

namespace GeoNodes
{
    namespace
    {
        constexpr SocketUse kField = SocketUse::Field;
        const char* const kSdf = "SDF";
        const char* const kVolume = "Volume";

        GeometrySet MakeSdf(const SdfPtr& root, const Bounds& box)
        {
            GeometrySet g;
            auto s = std::make_shared<Sdf>();
            s->Root = root, s->Box = box;
            g.SdfData = s;
            return g;
        }
        Bounds Box(const Float3& half)
        {
            Bounds b;
            b.Add(half), b.Add(-half);
            return b;
        }
        GeometrySet SetSdf(const GeometrySet& source, const SdfPtr& root, const Bounds& box)
        {
            GeometrySet g = source;
            auto s = std::make_shared<Sdf>(*source.SdfData);
            s->Root = root, s->Box = box, g.SdfData = s;
            return g;
        }
        bool RequireSdf(ExecContext& c, const GeometrySet& g)
        {
            if (!g.SdfData && !g.Empty())
                c.Warn("SDF がありません。メッシュは Mesh to SDF で変換してください");
            return g.SdfData != nullptr;
        }
        bool RequirePositionOnly(ExecContext& c, const FieldPtr& f)
        {
            if (f->PositionOnly)
                return true;
            c.Error("SDF とボリュームの中では、位置（Position）から計算できる値だけを使えます");
            return false;
        }

        NodeBuilder Shape(std::vector<NodeDesc>& list, const char* type, const char* name, const char* description, const char* keywords)
        {
            NodeBuilder b(list, type, name, kSdf, description, keywords);
            return b.Gpu();
        }

        void Combine(ExecContext& c, SdfNode::Op op, float smooth)
        {
            const GeometrySet a = c.Geometry("a"), b = c.Geometry("b");
            if (!a.SdfData || !b.SdfData)
            {
                if (op == SdfNode::Op::Intersect)
                    return;
                return c.Set("sdf", a.SdfData || op == SdfNode::Op::Subtract ? a : b);
            }
            Bounds box = a.SdfData->Box;
            if (op == SdfNode::Op::Union)
                box.Add(b.SdfData->Box), box = box.Expanded(smooth * 0.25f);
            if (op == SdfNode::Op::Intersect)
            {
                box.Lo = Max(box.Lo, b.SdfData->Box.Lo), box.Hi = Min(box.Hi, b.SdfData->Box.Hi);
                if (!box.Valid())
                    return c.Info("2 つの形は重なっていません");
            }
            c.Set("sdf", SetSdf(a, SdfNode::Combine(op, a.SdfData->Root, b.SdfData->Root, smooth), box));
        }

        void WarnVoxel(ExecContext& c, float wanted, float actual)
        {
            if (actual > wanted * 1.001f)
                c.Warn("解像度の上限のため Voxel Size を " + std::to_string(actual) + " に広げました");
        }

        struct VolumeSampler final : FieldBarrier
        {
            std::shared_ptr<const Volume> Source;
            bool Gradient = false;
            GArray Evaluate(const FieldContext& context, const std::vector<GArray>& in) const override
            {
                const auto& p = std::get<std::vector<Float3>>(in[0]);
                if (Gradient)
                {
                    std::vector<Float3> out(context.Size());
                    ParallelFor(out.size(), 2048, [&](size_t b, size_t e) {
                        for (size_t i = b; i < e; ++i)
                            out[i] = Source->Gradient(p[i]);
                    });
                    return out;
                }
                std::vector<float> out(context.Size());
                ParallelFor(out.size(), 4096, [&](size_t b, size_t e) {
                    for (size_t i = b; i < e; ++i)
                        out[i] = Source->Sample(p[i]);
                });
                return out;
            }
        };
    }

    void RegisterVolumeNodes(std::vector<NodeDesc>& list)
    {
        Shape(list, "sdf_sphere", "SDF Sphere", "球の距離場", "球 implicit metaball")
            .FloatIn("radius", "Radius", 0.5f, 0, 1e5f).VecIn("center", "Center", {}).GeoOut("sdf", "SDF", SocketType::Sdf)
            .Run([](ExecContext& c) {
                const float r = c.Float("radius");
                c.Set("sdf", Transformed(MakeSdf(SdfNode::Leaf(SdfNode::Op::Sphere, {r}), Box(Float3(r))), Matrix::Translate(c.Vec("center"))));
            });
        Shape(list, "sdf_box", "SDF Box", "直方体の距離場。角を丸められます", "箱 直方体 rounded")
            .VecIn("size", "Size", Float3(1.0f)).FloatIn("rounding", "Rounding", 0, 0, 1e4f).VecIn("center", "Center", {}).GeoOut("sdf", "SDF", SocketType::Sdf)
            .Run([](ExecContext& c) {
                const Float3 h = c.Vec("size") * 0.5f;
                const float r = std::clamp(c.Float("rounding"), 0.0f, (std::max)((std::min)({h.x, h.y, h.z}), 0.0f));
                c.Set("sdf", Transformed(MakeSdf(SdfNode::Leaf(SdfNode::Op::Box, {h.x, h.y, h.z, r}), Box(h)), Matrix::Translate(c.Vec("center"))));
            });
        Shape(list, "sdf_capsule", "SDF Capsule", "カプセルの距離場", "カプセル 棒")
            .FloatIn("radius", "Radius", 0.25f, 0, 1e5f).FloatIn("height", "Height", 1, 0, 1e5f).VecIn("center", "Center", {}).GeoOut("sdf", "SDF", SocketType::Sdf)
            .Run([](ExecContext& c) {
                const float r = c.Float("radius"), h = (std::max)(c.Float("height") * 0.5f - r, 0.0f);
                c.Set("sdf", Transformed(MakeSdf(SdfNode::Leaf(SdfNode::Op::Capsule, {h, r}), Box({r, h + r, r})), Matrix::Translate(c.Vec("center"))));
            });
        Shape(list, "sdf_torus", "SDF Torus", "ドーナツ形の距離場", "輪 ring donut")
            .FloatIn("major", "Major Radius", 0.5f, 0, 1e5f).FloatIn("minor", "Minor Radius", 0.15f, 0, 1e5f).VecIn("center", "Center", {}).GeoOut("sdf", "SDF", SocketType::Sdf)
            .Run([](ExecContext& c) {
                const float a = c.Float("major"), b = c.Float("minor");
                c.Set("sdf", Transformed(MakeSdf(SdfNode::Leaf(SdfNode::Op::Torus, {a, b}), Box({a + b, b, a + b})), Matrix::Translate(c.Vec("center"))));
            });
        Shape(list, "sdf_cylinder", "SDF Cylinder", "円柱の距離場", "円柱 柱")
            .FloatIn("radius", "Radius", 0.5f, 0, 1e5f).FloatIn("height", "Height", 1, 0, 1e5f).VecIn("center", "Center", {}).GeoOut("sdf", "SDF", SocketType::Sdf)
            .Run([](ExecContext& c) {
                const float r = c.Float("radius"), h = c.Float("height") * 0.5f;
                c.Set("sdf", Transformed(MakeSdf(SdfNode::Leaf(SdfNode::Op::Cylinder, {r, h}), Box({r, h, r})), Matrix::Translate(c.Vec("center"))));
            });
        const auto combine = [&](const char* type, const char* name, const char* description, const char* keywords, SdfNode::Op op) {
            Shape(list, type, name, description, keywords)
                .GeoIn("a", "A", SocketType::Sdf).GeoIn("b", "B", SocketType::Sdf).GeoOut("sdf", "SDF", SocketType::Sdf)
                .Run([op](ExecContext& c) { Combine(c, op, 0); });
        };
        combine("sdf_union", "SDF Union", "2 つの形を合わせます", "和 合体 add", SdfNode::Op::Union);
        combine("sdf_intersection", "SDF Intersection", "2 つの形の重なりを残します", "積 重なり intersect", SdfNode::Op::Intersect);
        combine("sdf_subtraction", "SDF Subtraction", "A から B を削ります", "差 削る cut carve", SdfNode::Op::Subtract);
        Shape(list, "sdf_smooth_boolean", "Smooth Boolean", "継ぎ目をなめらかにつなぐ合成", "なめらか 融合 blend metaball smooth union")
            .Enum("operation", "演算", {"Union", "Intersect", "Subtract"})
            .GeoIn("a", "A", SocketType::Sdf).GeoIn("b", "B", SocketType::Sdf).FloatIn("smoothness", "Smoothness", 0.1f, 0, 1e4f).GeoOut("sdf", "SDF", SocketType::Sdf)
            .Run([](ExecContext& c) {
                constexpr SdfNode::Op ops[] = {SdfNode::Op::Union, SdfNode::Op::Intersect, SdfNode::Op::Subtract};
                Combine(c, ops[std::clamp(c.Enum("operation"), 0, 2)], c.Float("smoothness"));
            });
        Shape(list, "sdf_repetition", "SDF Repetition", "形を格子状に繰り返します。間隔が 0 の軸は繰り返しません", "繰り返し 配列 array tile repeat")
            .GeoIn("sdf", "SDF", SocketType::Sdf).VecIn("spacing", "Spacing", {2, 0, 2}).VecIn("count", "Count per Side", {2, 0, 2}).GeoOut("sdf", "SDF", SocketType::Sdf)
            .Run([](ExecContext& c) {
                const GeometrySet g = c.Geometry("sdf");
                if (!RequireSdf(c, g))
                    return c.Set("sdf", g);
                const Float3 s = Max(c.Vec("spacing"), Float3(0.0f)), n0 = c.Vec("count");
                const Float3 n{std::floor((std::max)(n0.x, 0.0f)), std::floor((std::max)(n0.y, 0.0f)), std::floor((std::max)(n0.z, 0.0f))};
                Bounds box = g.SdfData->Box;
                const Float3 size = box.Size();
                float step = 1;
                for (int a = 0; a < 3; ++a)
                    if (s[a] > 0)
                    {
                        box.Lo[a] -= s[a] * n[a], box.Hi[a] += s[a] * n[a];
                        if (size[a] > s[a]) // 隣のセルへはみ出すと距離が大きめに出る
                            step = 0.5f;
                    }
                if (step < 1)
                    c.Warn("形が間隔より大きいため、隣と重なる部分は切れます。Spacing を広げてください");
                c.Set("sdf", SetSdf(g, SdfNode::Warp(SdfNode::Op::Repeat, g.SdfData->Root, {s.x, s.y, s.z, n.x, n.y, n.z}, step), box));
            });
        Shape(list, "sdf_twist", "SDF Twist", "Y 軸まわりにねじります", "ねじり twist spiral")
            .GeoIn("sdf", "SDF", SocketType::Sdf).FloatIn("angle", "Angle per Unit", 1, -100, 100).AsAngle().GeoOut("sdf", "SDF", SocketType::Sdf)
            .Run([](ExecContext& c) {
                const GeometrySet g = c.Geometry("sdf");
                if (!RequireSdf(c, g))
                    return c.Set("sdf", g);
                Bounds box = g.SdfData->Box;
                const float r = std::hypot((std::max)(std::fabs(box.Lo.x), std::fabs(box.Hi.x)), (std::max)(std::fabs(box.Lo.z), std::fabs(box.Hi.z)));
                const float angle = c.Float("angle"), k = std::fabs(angle) * r;
                box.Lo.x = box.Lo.z = -r, box.Hi.x = box.Hi.z = r;
                // ねじりの写像の最大伸び（特異値）の逆数
                const float stretch = (k + std::sqrt(k * k + 4)) * 0.5f;
                c.Set("sdf", SetSdf(g, SdfNode::Warp(SdfNode::Op::Twist, g.SdfData->Root, {angle}, 1 / stretch), box));
            });
        Shape(list, "sdf_bend", "SDF Bend", "X 方向に沿って曲げます", "曲げ bend arc")
            .GeoIn("sdf", "SDF", SocketType::Sdf).FloatIn("angle", "Angle per Unit", 0.5f, -100, 100).AsAngle().GeoOut("sdf", "SDF", SocketType::Sdf)
            .Run([](ExecContext& c) {
                const GeometrySet g = c.Geometry("sdf");
                if (!RequireSdf(c, g))
                    return c.Set("sdf", g);
                Bounds box = g.SdfData->Box;
                const float r = std::hypot((std::max)(std::fabs(box.Lo.x), std::fabs(box.Hi.x)), (std::max)(std::fabs(box.Lo.y), std::fabs(box.Hi.y)));
                const float angle = c.Float("angle"), k = std::fabs(angle) * r;
                box.Lo.x = box.Lo.y = -r, box.Hi.x = box.Hi.y = r;
                c.Set("sdf", SetSdf(g, SdfNode::Warp(SdfNode::Op::Bend, g.SdfData->Root, {angle}, 1 / ((k + std::sqrt(k * k + 4)) * 0.5f)), box));
            });
        Shape(list, "sdf_displacement", "SDF Displacement", "ノイズなどで表面に凹凸を付けます。Amount は凹凸の最大の深さです", "変位 凹凸 noise 岩 displace")
            .GeoIn("sdf", "SDF", SocketType::Sdf).FloatIn("height", "Height", 0.5f, -1e4f, 1e4f, kField).FloatIn("midlevel", "Midlevel", 0.5f, -1e4f, 1e4f).FloatIn("amount", "Amount", 0.1f, 0, 1e4f)
            .GeoOut("sdf", "SDF", SocketType::Sdf)
            .Run([](ExecContext& c) {
                const GeometrySet g = c.Geometry("sdf");
                if (!RequireSdf(c, g) || !RequirePositionOnly(c, c.Field("height")))
                    return c.Set("sdf", g);
                const float amount = c.Float("amount");
                const FieldPtr offset = Fields::Op(GEO_OP_MUL, SocketType::Float, {Fields::Op(GEO_OP_SUB, SocketType::Float, {Fields::Constant(c.Float("midlevel")), c.Field("height")}), Fields::Constant(amount)});
                c.Set("sdf", SetSdf(g, SdfNode::Displace(g.SdfData->Root, offset, 0.5f), g.SdfData->Box.Expanded(amount)));
            });
        Shape(list, "sdf_shell", "SDF Shell", "中を空洞にして殻だけにします。Offset で膨らませることもできます", "殻 空洞 hollow thickness offset 膨らませる")
            .GeoIn("sdf", "SDF", SocketType::Sdf).FloatIn("offset", "Offset", 0, -1e4f, 1e4f).FloatIn("thickness", "Thickness", 0, 0, 1e4f).Tip("0 なら殻にせず中身を残します")
            .GeoOut("sdf", "SDF", SocketType::Sdf)
            .Run([](ExecContext& c) {
                const GeometrySet g = c.Geometry("sdf");
                if (!RequireSdf(c, g))
                    return c.Set("sdf", g);
                const float offset = c.Float("offset"), thickness = c.Float("thickness");
                SdfPtr root = g.SdfData->Root;
                if (offset != 0)
                    root = SdfNode::Offset(root, offset);
                if (thickness > 0)
                    root = SdfNode::Shell(root, thickness);
                c.Set("sdf", SetSdf(g, root, g.SdfData->Box.Expanded((std::max)(offset, 0.0f) + thickness * 0.5f)));
            });
        Shape(list, "sdf_from_field", "SDF from Field", "位置から計算した値を距離とみなして形にします。負の部分が中身です", "陰関数 implicit formula field")
            .FloatIn("distance", "Distance", 0, -1e6f, 1e6f, kField).VecIn("min", "Bounds Min", Float3(-1.0f)).VecIn("max", "Bounds Max", Float3(1.0f)).FloatIn("step", "Step Scale", 0.5f, 0.05f, 1).Tip("値の傾きが 1 より急なときは小さくしてください（描画で穴が開くのを防ぎます）")
            .GeoOut("sdf", "SDF", SocketType::Sdf)
            .Run([](ExecContext& c) {
                Bounds box;
                box.Add(c.Vec("min")), box.Add(c.Vec("max"));
                if (RequirePositionOnly(c, c.Field("distance")))
                    c.Set("sdf", MakeSdf(SdfNode::FromField(c.Field("distance"), c.Float("step")), box));
            });
        NodeBuilder(list, "mesh_to_sdf", "Mesh to SDF", kSdf, "閉じたメッシュを距離場に変換します", "変換 voxelize distance")
            .GeoIn("mesh", "Mesh", SocketType::Mesh).FloatIn("voxel_size", "Voxel Size", 0.05f, 0.001f, 100).GeoOut("sdf", "SDF", SocketType::Sdf)
            .Run([](ExecContext& c) {
                const GeometrySet g = c.Geometry("mesh");
                if (!RequireMesh(c, g) || !g.MeshData->FaceCount())
                    return;
                float actual = 0;
                const auto grid = std::make_shared<const Volume>(MeshToDistance(*g.MeshData, c.Float("voxel_size"), 0, actual));
                WarnVoxel(c, c.Float("voxel_size"), actual);
                c.Set("sdf", MakeSdf(SdfNode::FromGrid(grid), g.MeshData->ComputeBounds()));
            });
        NodeBuilder(list, "sdf_to_mesh", "SDF to Mesh", kSdf, "距離場の表面をメッシュにします", "変換 surface nets dual contouring marching cubes")
            .Enum("method", "方式", {"Smooth (Surface Nets)", "Sharp (Dual Contouring)"})
            .GeoIn("sdf", "SDF", SocketType::Sdf).FloatIn("voxel_size", "Voxel Size", 0.05f, 0.001f, 100).FloatIn("threshold", "Threshold", 0, -100, 100)
            .GeoOut("mesh", "Mesh", SocketType::Mesh).Gpu()
            .Run([](ExecContext& c) {
                GeometrySet g = c.Geometry("sdf");
                if (!RequireSdf(c, g))
                    return;
                SurfaceSettings s;
                s.VoxelSize = c.Float("voxel_size"), s.Threshold = c.Float("threshold"), s.Sharp = c.Enum("method") == 1, s.StepScale = g.SdfData->Root->StepScale;
                float actual = 0;
                Mesh m = ExtractSurface(CompileSdf(g.SdfData->Root), g.SdfData->Box.Expanded((std::max)(s.Threshold, 0.0f)), s, actual);
                WarnVoxel(c, s.VoxelSize, actual);
                if (m.FaceCount() == 0)
                    c.Info("表面がありません。Voxel Size が形より大きい可能性があります");
                GeometrySet out;
                out.Set(std::move(m));
                if (!g.SdfData->Material.empty())
                {
                    const int32_t slot = out.MaterialSlot(g.SdfData->Material);
                    out.WriteMesh().Attributes.Set("material_index", Domain::Face, std::vector<int32_t>(out.MeshData->FaceCount(), slot));
                }
                c.Set("mesh", std::move(out));
            });

        // ---- ボリューム
        NodeBuilder(list, "density_field", "Density Field", kVolume, "位置から計算した密度をボリュームにします", "密度 雲 cloud fog 霧")
            .FloatIn("density", "Density", 1, -1e6f, 1e6f, kField).VecIn("min", "Bounds Min", Float3(-1.0f)).VecIn("max", "Bounds Max", Float3(1.0f)).FloatIn("voxel_size", "Voxel Size", 0.05f, 0.001f, 100)
            .GeoOut("volume", "Volume", SocketType::Volume).Gpu()
            .Run([](ExecContext& c) {
                Bounds box;
                box.Add(c.Vec("min")), box.Add(c.Vec("max"));
                if (!RequirePositionOnly(c, c.Field("density")))
                    return;
                float actual = 0;
                GeometrySet g;
                g.Set(RasterizeField(c.Field("density"), box, c.Float("voxel_size"), actual));
                WarnVoxel(c, c.Float("voxel_size"), actual);
                c.Set("volume", std::move(g));
            });
        NodeBuilder(list, "mesh_to_volume", "Mesh to Volume", kVolume, "閉じたメッシュの内側を密度で満たします", "変換 fill 密度")
            .GeoIn("mesh", "Mesh", SocketType::Mesh).FloatIn("density", "Density", 1, 0, 1000).FloatIn("voxel_size", "Voxel Size", 0.05f, 0.001f, 100).FloatIn("falloff", "Falloff", 0.05f, 0, 100).Tip("表面から内側へ、この距離をかけて密度を上げます")
            .GeoOut("volume", "Volume", SocketType::Volume)
            .Run([](ExecContext& c) {
                const GeometrySet g = c.Geometry("mesh");
                if (!RequireMesh(c, g) || !g.MeshData->FaceCount())
                    return;
                float actual = 0;
                Volume v = MeshToDistance(*g.MeshData, c.Float("voxel_size"), 0, actual);
                WarnVoxel(c, c.Float("voxel_size"), actual);
                const float falloff = (std::max)(c.Float("falloff"), actual * 0.5f), density = c.Float("density");
                for (float& d : v.Values.Write())
                    d = std::clamp(-d / falloff, 0.0f, 1.0f) * density;
                GeometrySet out;
                out.Set(std::move(v));
                c.Set("volume", std::move(out));
            });
        NodeBuilder(list, "volume_to_mesh", "Volume to Mesh", kVolume, "密度がしきい値を超える部分をメッシュにします", "変換 isosurface")
            .GeoIn("volume", "Volume", SocketType::Volume).FloatIn("threshold", "Threshold", 0.5f, -1e6f, 1e6f).GeoOut("mesh", "Mesh", SocketType::Mesh)
            .Run([](ExecContext& c) {
                const GeometrySet g = c.Geometry("volume");
                if (!g.VolumeData)
                    return;
                GeometrySet out;
                out.Set(ExtractSurface(*g.VolumeData, c.Float("threshold")));
                c.Set("mesh", std::move(out));
            });
        NodeBuilder(list, "volume_noise", "Volume Noise", kVolume, "ボリュームの密度を Field で変えます", "ノイズ 密度 detail erode")
            .Enum("operation", "合成", {"Multiply", "Add", "Subtract"})
            .GeoIn("volume", "Volume", SocketType::Volume).FloatIn("value", "Value", 1, -1e6f, 1e6f, kField).FloatIn("strength", "Strength", 1, 0, 100).GeoOut("volume", "Volume", SocketType::Volume)
            .Run([](ExecContext& c) {
                GeometrySet g = c.Geometry("volume");
                if (g.VolumeData && RequirePositionOnly(c, c.Field("value")))
                {
                    Volume v = *g.VolumeData;
                    std::vector<Float3> p(v.Count());
                    ParallelFor(p.size(), 16384, [&](size_t b, size_t e) {
                        for (size_t i = b; i < e; ++i)
                            p[i] = v.Position(i);
                    });
                    const auto value = EvaluateAs<float>(FieldContext::On(p), c.Field("value"));
                    auto& d = v.Values.Write();
                    const float k = c.Float("strength");
                    const int op = c.Enum("operation");
                    for (size_t i = 0; i < d.size(); ++i)
                        d[i] = (std::max)(op == 0 ? d[i] * Lerp(1, value[i], k) : (op == 1 ? d[i] + value[i] * k : d[i] - value[i] * k), 0.0f);
                    g.Set(std::move(v));
                }
                c.Set("volume", std::move(g));
            });
        NodeBuilder(list, "volume_boolean", "Volume Boolean", kVolume, "2 つのボリュームを合成します。結果は A と同じ細かさです", "合成 union subtract")
            .Enum("operation", "演算", {"Union", "Intersect", "Subtract"})
            .GeoIn("a", "A", SocketType::Volume).GeoIn("b", "B", SocketType::Volume).GeoOut("volume", "Volume", SocketType::Volume)
            .Run([](ExecContext& c) {
                const GeometrySet a = c.Geometry("a"), b = c.Geometry("b");
                const int op = c.Enum("operation");
                if (!a.VolumeData || !b.VolumeData)
                {
                    if (op != 1)
                        c.Set("volume", a.VolumeData || op == 2 ? a : b);
                    return;
                }
                const Volume &va = *a.VolumeData, &vb = *b.VolumeData;
                Volume v = va;
                if (op == 0) // 範囲を B まで広げる。A の格子点の位置は保つ
                {
                    const Bounds box = vb.Box();
                    const Float3 before = (va.Origin - box.Lo) / va.VoxelSize, after = (box.Hi - va.Box().Hi) / va.VoxelSize;
                    const auto pad = [](float x) { return std::clamp(static_cast<int>(std::ceil(x - 1e-3f)), 0, 1024); };
                    const int x = pad(before.x), y = pad(before.y), z = pad(before.z);
                    v.Nx += x + pad(after.x), v.Ny += y + pad(after.y), v.Nz += z + pad(after.z);
                    if (v.Count() > 384u * 384u * 384u)
                        return c.Error("合成後のボリュームが大きすぎます。Voxel Size を大きくしてください");
                    v.Origin = va.Origin - Float3(float(x), float(y), float(z)) * va.VoxelSize;
                }
                std::vector<float> values(v.Count());
                ParallelFor(values.size(), 4096, [&](size_t begin, size_t end) {
                    for (size_t i = begin; i < end; ++i)
                    {
                        const Float3 p = v.Position(i);
                        const float x = va.Sample(p), y = vb.Sample(p);
                        values[i] = op == 0 ? (std::max)(x, y) : (op == 1 ? (std::min)(x, y) : (std::max)(x - y, 0.0f));
                    }
                });
                v.Values.Set(std::move(values));
                GeometrySet g = a;
                g.Set(std::move(v));
                c.Set("volume", std::move(g));
            });
        NodeBuilder(list, "gradient_field", "Gradient Field", kVolume, "ボリュームの密度と、密度が増える向きを読み取ります", "勾配 向き sample density")
            .GeoIn("volume", "Volume", SocketType::Volume).PositionIn("position", "Position")
            .Out("density", "Density", SocketType::Float, SocketUse::Source).Out("gradient", "Gradient", SocketType::Vector, SocketUse::Source)
            .Run([](ExecContext& c) {
                const GeometrySet g = c.Geometry("volume");
                if (!g.VolumeData)
                    return;
                for (const bool gradient : {false, true})
                {
                    auto s = std::make_shared<VolumeSampler>();
                    s->Source = g.VolumeData, s->Gradient = gradient;
                    c.Set(gradient ? "gradient" : "density", Fields::Barrier(gradient ? SocketType::Vector : SocketType::Float, {c.Field("position")}, s, Hasher{}.Add(c.Key).Add(uint64_t(gradient)).Value));
                }
            });
    }
}
