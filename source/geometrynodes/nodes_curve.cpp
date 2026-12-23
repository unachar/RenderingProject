// カーブ
#include "nodehelpers.h"

namespace GeoNodes
{
    namespace
    {
        constexpr SocketUse kField = SocketUse::Field;

        GeometrySet MakeCurve(std::vector<Float3> p, bool cyclic)
        {
            Curves c;
            c.SplineOffsets.Set({0, static_cast<int32_t>(p.size())}), c.Cyclic.Set({static_cast<uint8_t>(cyclic)}), c.Positions.Set(std::move(p));
            GeometrySet g;
            g.Set(std::move(c));
            return g;
        }

        // 1 本のスプラインを長さで引けるようにする
        struct Track
        {
            std::vector<int32_t> Points; // 閉じた線では先頭をもう一度入れる
            std::vector<float> Length;   // 累積長

            Track(const Curves& c, size_t s)
            {
                for (int32_t i = c.SplineOffsets[s]; i < c.SplineOffsets[s + 1]; ++i)
                    Points.push_back(i);
                if (c.Cyclic[s] && Points.size() > 2)
                    Points.push_back(Points.front());
                float sum = 0;
                for (size_t i = 0; i < Points.size(); ++i)
                    Length.push_back(sum += i ? GeoNodes::Length(c.Positions[Points[i]] - c.Positions[Points[i - 1]]) : 0);
            }
            float Total() const { return Length.empty() ? 0 : Length.back(); }
            // 長さ d の位置：区間の両端と割合
            void At(float d, int32_t& a, int32_t& b, float& t) const
            {
                if (Points.size() < 2)
                {
                    a = b = Points.empty() ? 0 : Points[0], t = 0;
                    return;
                }
                const size_t k = std::clamp<size_t>(std::upper_bound(Length.begin(), Length.end(), d) - Length.begin(), 1, Points.size() - 1);
                a = Points[k - 1], b = Points[k];
                const float span = Length[k] - Length[k - 1];
                t = span > 0 ? std::clamp((d - Length[k - 1]) / span, 0.0f, 1.0f) : 0;
            }
        };

        // 標本（元の点 2 つと割合）から線を組み直す。点の属性は補間、スプラインの属性はそのまま
        struct Resampler
        {
            const Curves& In;
            std::vector<Float3> Positions;
            std::vector<int32_t> A, B, Offsets{0}, Splines;
            std::vector<float> T;
            std::vector<uint8_t> Cyclic;

            void Add(const Track& track, float d)
            {
                int32_t a, b;
                float t;
                track.At(d, a, b, t);
                Positions.push_back(Lerp(In.Positions[a], In.Positions[b], t)), A.push_back(a), B.push_back(b), T.push_back(t);
            }
            void End(size_t spline, bool cyclic) { Offsets.push_back(static_cast<int32_t>(Positions.size())), Splines.push_back(static_cast<int32_t>(spline)), Cyclic.push_back(cyclic); }
            Curves Finish()
            {
                Curves out;
                for (const auto& attribute : In.Attributes.All())
                {
                    if (attribute.On == Domain::Spline)
                    {
                        out.Attributes.Set(attribute.Name, attribute.On, Gather(*attribute.Data, Splines));
                        continue;
                    }
                    GArray data = MakeArray(attribute.Type(), A.size());
                    std::visit([&](auto& d) {
                        using V = std::decay_t<decltype(d)>;
                        const V& v = std::get<V>(*attribute.Data);
                        for (size_t i = 0; i < d.size(); ++i)
                            if constexpr (std::is_same_v<V, std::vector<uint8_t>> || std::is_same_v<V, std::vector<int32_t>>)
                                d[i] = v[T[i] < 0.5f ? A[i] : B[i]];
                            else
                                d[i] = v[A[i]] * (1 - T[i]) + v[B[i]] * T[i];
                    }, data);
                    out.Attributes.Set(attribute.Name, attribute.On, std::move(data));
                }
                out.Positions.Set(std::move(Positions)), out.SplineOffsets.Set(std::move(Offsets)), out.Cyclic.Set(std::move(Cyclic));
                return out;
            }
        };

        std::vector<float> Radii(const Curves& c)
        {
            GArray r;
            if (FieldContext::On(c, Domain::Point).Lookup("radius", r))
                return ConvertTo<float>(std::move(r));
            return std::vector<float>(c.Positions.Size(), 1.0f);
        }

        // 断面（XY 平面。閉じた線なら管になる）を線に沿って並べる。ねじれは平行移動フレームで抑える
        Mesh Sweep(const Curves& path, const Curves& profile, bool caps, size_t limit, bool& tooLarge)
        {
            Mesh out;
            std::vector<Float3> positions, uv;
            std::vector<int32_t> corners, offsets{0};
            const auto tangents = path.Tangents();
            const auto radius = Radii(path);
            tooLarge = false;
            for (size_t s = 0; s < path.SplineCount(); ++s)
            {
                const int32_t begin = path.SplineOffsets[s], n = path.SplineOffsets[s + 1] - begin;
                if (n < 2)
                    continue;
                const bool closed = path.Cyclic[s] && n > 2;
                std::vector<Float3> normal(n);
                const Float3 first = tangents[begin];
                normal[0] = Normalize(Cross(first, std::fabs(first.y) < 0.95f ? Float3{0, 1, 0} : Float3{1, 0, 0}));
                const auto transport = [&](const Float3& v, const Float3& from, const Float3& to) {
                    const Float3 axis = Cross(from, to);
                    const float co = Dot(from, to), k = 1 / (std::max)(1 + co, 1e-4f);
                    return Normalize(v * co + Cross(axis, v) + axis * (Dot(axis, v) * k), v);
                };
                for (int32_t i = 1; i < n; ++i)
                    normal[i] = transport(normal[i - 1], tangents[begin + i - 1], tangents[begin + i]);
                float twist = 0;
                if (closed) // 一周して戻ったときのずれを全体に配分する
                {
                    const Float3 end = transport(normal[n - 1], tangents[begin + n - 1], first);
                    twist = std::atan2(Dot(Cross(end, normal[0]), first), Dot(end, normal[0]));
                }
                const Track track(path, s);
                for (size_t q = 0; q < profile.SplineCount(); ++q)
                {
                    const int32_t pb = profile.SplineOffsets[q], m = profile.SplineOffsets[q + 1] - pb;
                    if (m < 2)
                        continue;
                    const bool ring = profile.Cyclic[q] && m > 2;
                    if (corners.size() / 2 + size_t(n) * m * 2 > limit)
                        return tooLarge = true, Mesh{};
                    const int32_t base = static_cast<int32_t>(positions.size());
                    for (int32_t i = 0; i < n; ++i)
                    {
                        const Float3 t = tangents[begin + i];
                        const float a = twist * float(i) / float(n);
                        const Float3 x = Normalize(normal[i] * std::cos(a) + Cross(t, normal[i]) * std::sin(a)), y = Cross(t, x);
                        for (int32_t k = 0; k < m; ++k)
                        {
                            // 断面は XY でも XZ（Curve Circle の既定）でも使えるようにする
                            const Float3& d = profile.Positions[pb + k];
                            const float v = std::fabs(d.y) > std::fabs(d.z) ? d.y : -d.z;
                            positions.push_back(path.Positions[begin + i] + (x * d.x + y * v) * radius[begin + i]);
                        }
                    }
                    const int32_t rows = closed ? n : n - 1, columns = ring ? m : m - 1;
                    for (int32_t i = 0; i < rows; ++i)
                        for (int32_t k = 0; k < columns; ++k)
                        {
                            const int32_t i1 = (i + 1) % n, k1 = (k + 1) % m;
                            for (const int32_t v : {base + i * m + k, base + i * m + k1, base + i1 * m + k1, base + i1 * m + k})
                                corners.push_back(v);
                            const float u0 = float(k) / float(columns), u1 = float(k + 1) / float(columns), v0 = track.Length[i], v1 = track.Length[i + 1];
                            uv.insert(uv.end(), {{u0, v0, 0}, {u1, v0, 0}, {u1, v1, 0}, {u0, v1, 0}});
                            offsets.push_back(static_cast<int32_t>(corners.size()));
                        }
                    if (caps && ring && !closed)
                        for (int side = 0; side < 2; ++side)
                        {
                            for (int32_t k = 0; k < m; ++k)
                            {
                                const int32_t j = side ? k : m - 1 - k;
                                corners.push_back(base + (side ? (n - 1) * m : 0) + j);
                                const Float3& d = profile.Positions[pb + j];
                                uv.push_back({d.x + 0.5f, (std::fabs(d.y) > std::fabs(d.z) ? d.y : -d.z) + 0.5f, 0});
                            }
                            offsets.push_back(static_cast<int32_t>(corners.size()));
                        }
                }
            }
            if (positions.empty())
                return out;
            out.Positions.Set(std::move(positions)), out.CornerVerts.Set(std::move(corners)), out.FaceOffsets.Set(std::move(offsets));
            out.Attributes.Set("uv", Domain::Corner, std::move(uv));
            out.SmoothShade = profile.Positions.Size() > 6;
            // 断面が時計回りでも外向きにそろえる（閉じた管だけ判定できる）
            double volume = 0;
            const Mesh tri = Triangulated(out);
            for (size_t f = 0; f < tri.FaceCount(); ++f)
                volume += Dot(tri.Positions[tri.CornerVerts[f * 3]], Cross(tri.Positions[tri.CornerVerts[f * 3 + 1]], tri.Positions[tri.CornerVerts[f * 3 + 2]]));
            if (volume < 0)
            {
                auto& c = out.CornerVerts.Write();
                auto flipped = std::get<std::vector<Float3>>(*out.Attributes.Find("uv")->Data);
                for (size_t f = 0; f < out.FaceCount(); ++f)
                    std::reverse(c.begin() + out.FaceOffsets[f], c.begin() + out.FaceOffsets[f + 1]), std::reverse(flipped.begin() + out.FaceOffsets[f], flipped.begin() + out.FaceOffsets[f + 1]);
                out.Attributes.Set("uv", Domain::Corner, std::move(flipped));
            }
            return out;
        }

        // 線の上の位置を割合で引く Field
        struct CurveSampler final : FieldBarrier
        {
            std::shared_ptr<const Curves> Source;
            std::vector<Track> Tracks;
            std::vector<Float3> Directions;
            bool Tangent = false;

            GArray Evaluate(const FieldContext&, const std::vector<GArray>& in) const override
            {
                const auto& f = std::get<std::vector<float>>(in[0]);
                const auto& spline = std::get<std::vector<int32_t>>(in[1]);
                std::vector<Float3> out(f.size());
                for (size_t i = 0; i < f.size() && !Tracks.empty(); ++i)
                {
                    const Track& t = Tracks[std::clamp<int32_t>(spline[i], 0, static_cast<int32_t>(Tracks.size()) - 1)];
                    int32_t a, b;
                    float k;
                    t.At(std::clamp(f[i], 0.0f, 1.0f) * t.Total(), a, b, k);
                    out[i] = Tangent ? Normalize(Lerp(Directions[a], Directions[b], k)) : Lerp(Source->Positions[a], Source->Positions[b], k);
                }
                return out;
            }
        };

        struct SplineParameter final : FieldBarrier // 点がスプラインのどこにあるか
        {
            bool Distance = false;
            GArray Evaluate(const FieldContext& context, const std::vector<GArray>&) const override
            {
                std::vector<float> out(context.Size());
                if (const Curves* c = context.SourceCurves(); c && context.On() == Domain::Point)
                    for (size_t s = 0; s < c->SplineCount(); ++s)
                    {
                        const Track t(*c, s);
                        for (int32_t i = c->SplineOffsets[s]; i < c->SplineOffsets[s + 1]; ++i)
                        {
                            const float d = t.Length[i - c->SplineOffsets[s]];
                            out[i] = Distance ? d : (t.Total() > 0 ? d / t.Total() : 0);
                        }
                    }
                return out;
            }
        };

        bool RequireCurve(ExecContext& c, const GeometrySet& g)
        {
            if (!g.CurveData && !g.Empty())
                c.Warn("カーブがありません");
            return g.CurveData != nullptr;
        }
    }

    void RegisterCurveNodes(std::vector<NodeDesc>& list)
    {
        const char* const kCurve = "Curve";
        NodeBuilder(list, "curve_line", "Curve Line", kCurve, "2 点を結ぶ直線", "直線 line")
            .VecIn("start", "Start", {}).VecIn("end", "End", {0, 1, 0}).IntIn("count", "Points", 2, 2, 100000)
            .GeoOut("curve", "Curve", SocketType::Curve)
            .Run([](ExecContext& c) {
                const int n = std::clamp(c.Int("count"), 2, 100000);
                std::vector<Float3> p(n);
                for (int i = 0; i < n; ++i)
                    p[i] = Lerp(c.Vec("start"), c.Vec("end"), float(i) / float(n - 1));
                c.Set("curve", MakeCurve(std::move(p), false));
            });
        NodeBuilder(list, "curve_circle", "Curve Circle", kCurve, "円。Curve to Mesh の断面にも使います", "円 circle profile 断面")
            .FloatIn("radius", "Radius", 0.5f, 0, 1e5f).IntIn("resolution", "Resolution", 24, 3, 100000)
            .GeoOut("curve", "Curve", SocketType::Curve)
            .Run([](ExecContext& c) {
                const int n = std::clamp(c.Int("resolution"), 3, 100000);
                std::vector<Float3> p(n);
                for (int i = 0; i < n; ++i)
                {
                    const float a = 2 * kPi * float(i) / float(n);
                    p[i] = {c.Float("radius") * std::cos(a), 0, c.Float("radius") * std::sin(a)};
                }
                c.Set("curve", MakeCurve(std::move(p), true));
            });
        NodeBuilder(list, "curve_bezier", "Bezier Curve", kCurve, "2 つの端点と 2 つの制御点で決まる曲線", "ベジェ 曲線 bezier")
            .VecIn("start", "Start", {-1, 0, 0}).VecIn("start_handle", "Start Handle", {-0.5f, 1, 0}).VecIn("end_handle", "End Handle", {0.5f, 1, 0}).VecIn("end", "End", {1, 0, 0}).IntIn("resolution", "Resolution", 24, 2, 100000)
            .GeoOut("curve", "Curve", SocketType::Curve)
            .Run([](ExecContext& c) {
                const int n = std::clamp(c.Int("resolution"), 2, 100000);
                const Float3 a = c.Vec("start"), b = c.Vec("start_handle"), d = c.Vec("end_handle"), e = c.Vec("end");
                std::vector<Float3> p(n);
                for (int i = 0; i < n; ++i)
                {
                    const float t = float(i) / float(n - 1), u = 1 - t;
                    p[i] = a * (u * u * u) + b * (3 * u * u * t) + d * (3 * u * t * t) + e * (t * t * t);
                }
                c.Set("curve", MakeCurve(std::move(p), false));
            });
        NodeBuilder(list, "resample_curve", "Resample Curve", kCurve, "点を等間隔に置き直します", "分割 等間隔 count length")
            .Enum("mode", "モード", {"Count", "Length"})
            .GeoIn("curve", "Curve", SocketType::Curve).IntIn("count", "Count", 10, 2, 1000000).FloatIn("length", "Length", 0.1f, 0.0001f, 1e5f)
            .GeoOut("curve", "Curve", SocketType::Curve)
            .Refine([](const Document&, const NodeData& n, NodeSockets& s) { s.Inputs.erase(s.Inputs.begin() + (n.Number("mode") == 0 ? 2 : 1)); })
            .Run([](ExecContext& c) {
                GeometrySet g = c.Geometry("curve");
                if (RequireCurve(c, g))
                {
                    const auto in = g.CurveData;
                    Resampler r{*in, {}, {}, {}, {0}, {}, {}, {}};
                    for (size_t s = 0; s < in->SplineCount(); ++s)
                    {
                        const Track t(*in, s);
                        const bool cyclic = in->Cyclic[s] != 0;
                        const double wanted = c.Enum("mode") == 0 ? c.Int("count") : std::floor(double(t.Total()) / (std::max)(c.Float("length"), 1e-4f)) + (cyclic ? 0 : 1);
                        if (!CheckBudget(c, r.Positions.size() + static_cast<size_t>(wanted), c.Settings.MaxPoints, "点の数"))
                            return;
                        const int n = (std::max)(static_cast<int>(wanted), cyclic ? 3 : 2);
                        for (int i = 0; i < n; ++i)
                            r.Add(t, t.Total() * float(i) / float(cyclic ? n : n - 1));
                        r.End(s, cyclic);
                    }
                    g.Set(r.Finish());
                }
                c.Set("curve", std::move(g));
            });
        NodeBuilder(list, "trim_curve", "Trim Curve", kCurve, "線の一部を切り出します（0〜1 の割合）。伸びる線のアニメーションにも使えます", "切る 一部 cut grow")
            .GeoIn("curve", "Curve", SocketType::Curve).FloatIn("start", "Start", 0, 0, 1).FloatIn("end", "End", 1, 0, 1)
            .GeoOut("curve", "Curve", SocketType::Curve)
            .Run([](ExecContext& c) {
                GeometrySet g = c.Geometry("curve");
                const float lo = std::clamp(c.Float("start"), 0.0f, 1.0f), hi = std::clamp(c.Float("end"), 0.0f, 1.0f);
                if (RequireCurve(c, g) && (lo > 0 || hi < 1))
                {
                    const auto in = g.CurveData;
                    Resampler r{*in, {}, {}, {}, {0}, {}, {}, {}};
                    for (size_t s = 0; s < in->SplineCount() && lo < hi; ++s)
                    {
                        const Track t(*in, s);
                        const float a = lo * t.Total(), b = hi * t.Total();
                        r.Add(t, a);
                        for (float d : t.Length)
                            if (d > a && d < b)
                                r.Add(t, d);
                        r.Add(t, b), r.End(s, false);
                    }
                    g.Set(r.Finish());
                }
                c.Set("curve", std::move(g));
            });
        NodeBuilder(list, "curve_to_mesh", "Curve to Mesh", kCurve, "断面を線に沿って伸ばします。断面が無ければ辺だけの線になるため、必ず Profile をつないでください", "管 パイプ sweep pipe tube")
            .GeoIn("curve", "Curve", SocketType::Curve).GeoIn("profile", "Profile Curve", SocketType::Curve).BoolIn("caps", "Fill Caps", true)
            .GeoOut("mesh", "Mesh", SocketType::Mesh)
            .Run([](ExecContext& c) {
                const GeometrySet g = c.Geometry("curve"), profile = c.Geometry("profile");
                if (!RequireCurve(c, g))
                    return;
                if (!profile.CurveData)
                    return c.Warn("Profile Curve が接続されていません");
                bool tooLarge = false;
                Mesh m = Sweep(*g.CurveData, *profile.CurveData, c.Bool("caps"), c.Settings.MaxTriangles, tooLarge);
                if (tooLarge)
                    return c.Error("三角形数が上限を超えます。断面か線の分割を減らしてください");
                GeometrySet out;
                out.Materials = g.Materials;
                out.Set(std::move(m));
                c.Set("mesh", std::move(out));
            });
        NodeBuilder(list, "curve_to_points", "Curve to Points", kCurve, "線の上に等間隔の点を置き、向きも出力します", "点 配置 along")
            .GeoIn("curve", "Curve", SocketType::Curve).IntIn("count", "Count", 10, 1, 1000000)
            .GeoOut("points", "Points", SocketType::Points).Out("tangent", "Tangent", SocketType::Vector, SocketUse::Source).Out("rotation", "Rotation", SocketType::Vector, SocketUse::Source)
            .Run([](ExecContext& c) {
                const GeometrySet g = c.Geometry("curve");
                c.Set("tangent", Fields::Attribute("tangent", SocketType::Vector)), c.Set("rotation", Fields::Attribute("rotation", SocketType::Vector));
                if (!RequireCurve(c, g))
                    return;
                const Curves& in = *g.CurveData;
                const auto tangents = in.Tangents();
                const int n = (std::max)(c.Int("count"), 1);
                if (!CheckBudget(c, in.SplineCount() * n, c.Settings.MaxPoints, "点の数"))
                    return;
                Resampler r{in, {}, {}, {}, {0}, {}, {}, {}};
                for (size_t s = 0; s < in.SplineCount(); ++s)
                {
                    const Track t(in, s);
                    for (int i = 0; i < n; ++i)
                        r.Add(t, n == 1 ? 0 : t.Total() * float(i) / float(in.Cyclic[s] ? n : n - 1));
                    r.End(s, false);
                }
                std::vector<Float3> direction(r.A.size()), rotation(r.A.size());
                for (size_t i = 0; i < direction.size(); ++i)
                    direction[i] = Normalize(Lerp(tangents[r.A[i]], tangents[r.B[i]], r.T[i])), rotation[i] = AlignYToVector(direction[i]);
                const Curves sampled = r.Finish();
                PointCloud p;
                p.Positions = sampled.Positions;
                for (const auto& a : sampled.Attributes.All())
                    p.Attributes.Set(a.Name, Domain::Point, AdaptDomain(sampled, *a.Data, a.On, Domain::Point));
                p.Attributes.Set("tangent", Domain::Point, std::move(direction)), p.Attributes.Set("rotation", Domain::Point, std::move(rotation));
                GeometrySet out;
                out.Set(std::move(p));
                c.Set("points", std::move(out));
            });
        NodeBuilder(list, "set_curve_radius", "Set Curve Radius", kCurve, "線の太さ。Curve to Mesh の断面に掛かります", "太さ 半径 taper")
            .GeoIn("curve", "Curve", SocketType::Curve).Selection().FloatIn("radius", "Radius", 1, 0, 1e5f, kField)
            .GeoOut("curve", "Curve", SocketType::Curve)
            .Run([](ExecContext& c) {
                GeometrySet g = c.Geometry("curve");
                if (RequireCurve(c, g))
                {
                    const FieldContext context = FieldContext::On(*g.CurveData, Domain::Point);
                    auto radius = Radii(*g.CurveData);
                    const auto mask = EvaluateMask(context, c.Field("selection"));
                    const auto value = EvaluateAs<float>(context, c.Field("radius"));
                    for (size_t i = 0; i < radius.size(); ++i)
                        radius[i] = mask[i] ? value[i] : radius[i];
                    g.WriteCurves().Attributes.Set("radius", Domain::Point, std::move(radius));
                }
                c.Set("curve", std::move(g));
            });
        NodeBuilder(list, "spline_parameter", "Spline Parameter", kCurve, "線の始点からの割合と距離。根元から先端への変化を付けるときに使います", "割合 factor along taper")
            .Out("factor", "Factor", SocketType::Float, SocketUse::Source).Out("length", "Length", SocketType::Float, SocketUse::Source)
            .Run([](ExecContext& c) {
                auto distance = std::make_shared<SplineParameter>();
                distance->Distance = true;
                c.Set("factor", Fields::Barrier(SocketType::Float, {}, std::make_shared<SplineParameter>(), 0x73706c31));
                c.Set("length", Fields::Barrier(SocketType::Float, {}, distance, 0x73706c32));
            });
        NodeBuilder(list, "curve_length", "Curve Length", kCurve, "すべての線の合計の長さ", "長さ length")
            .GeoIn("curve", "Curve", SocketType::Curve).Out("length", "Length", SocketType::Float)
            .Run([](ExecContext& c) {
                const GeometrySet g = c.Geometry("curve");
                float sum = 0;
                if (g.CurveData)
                    for (size_t s = 0; s < g.CurveData->SplineCount(); ++s)
                        sum += Track(*g.CurveData, s).Total();
                c.Set("length", Fields::Constant(sum));
            });
        NodeBuilder(list, "sample_curve", "Sample Curve", kCurve, "割合を指定して、線の上の位置と向きを読み取ります", "位置 取得 evaluate follow path")
            .GeoIn("curve", "Curve", SocketType::Curve).FloatIn("factor", "Factor", 0, 0, 1, kField).IntIn("spline", "Spline Index", 0, 0, 1000000, kField)
            .Out("position", "Position", SocketType::Vector, kField).Out("tangent", "Tangent", SocketType::Vector, kField)
            .Run([](ExecContext& c) {
                const GeometrySet g = c.Geometry("curve");
                if (!RequireCurve(c, g))
                    return;
                for (const bool tangent : {false, true})
                {
                    auto sampler = std::make_shared<CurveSampler>();
                    sampler->Source = g.CurveData, sampler->Tangent = tangent, sampler->Directions = g.CurveData->Tangents();
                    for (size_t s = 0; s < g.CurveData->SplineCount(); ++s)
                        sampler->Tracks.emplace_back(*g.CurveData, s);
                    const FieldPtr factor = c.Field("factor"), spline = c.Field("spline");
                    if (factor->IsConstant() && spline->IsConstant())
                    {
                        const std::vector<Float3> origin(1);
                        const GArray v = sampler->Evaluate(FieldContext::On(origin), {std::vector<float>{factor->Value.x}, std::vector<int32_t>{ToInt(spline->Value.x)}});
                        c.Set(tangent ? "tangent" : "position", Fields::Constant(std::get<std::vector<Float3>>(v)[0]));
                    }
                    else
                        c.Set(tangent ? "tangent" : "position", Fields::Barrier(SocketType::Vector, {factor, spline}, sampler, Hasher{}.Add(c.Key).Add(uint64_t(tangent)).Value));
                }
            });
    }
}
