// 地形・惑星
#include "../procedural/noisetypes.h"
#include "../rendering/field/terrainhydraulic.h"
#include "geoparallel.h"
#include "nodehelpers.h"

namespace GeoNodes
{
    namespace
    {
        constexpr SocketUse kField = SocketUse::Field;
        const char* const kTerrain = "Terrain";
        const char* const kPlanet = "Planet";
        constexpr SocketType F = SocketType::Float, V = SocketType::Vector;

        FieldPtr Op(uint32_t op, SocketType type, std::vector<FieldPtr> in, std::initializer_list<float> p = {}) { return Fields::Op(op, type, std::move(in), p); }
        FieldPtr K(float v) { return Fields::Constant(v); }
        FieldPtr Y(const FieldPtr& v, int axis = 1) { return Op(GEO_OP_COMPONENT, F, {v}, {float(axis)}); }
        FieldPtr Noise(const FieldPtr& p, ProcStudio::FractalType fractal, int octaves, int seed, float gain = 0.5f)
        {
            return Op(GEO_OP_NOISE, F, {p}, {float(ProcStudio::Basis::Perlin), float(fractal), float(octaves), float(seed & 0xffffff), 2.03f, gain, 1});
        }
        FieldPtr Scaled(const FieldPtr& p, float s) { return Op(GEO_OP_MUL, V, {p, Fields::Constant(Float3(s))}); }
        FieldPtr Smooth(float lo, float hi, const FieldPtr& x) { return Op(GEO_OP_SMOOTHSTEP, F, {K(lo), K(hi), x}); }
        FieldPtr Shifted(const FieldPtr& p, const Float3& by) { return Op(GEO_OP_ADD, V, {p, Fields::Constant(by)}); }

        // 乱れた水平座標（帯や稜線が一直線に並ばないようにする）
        FieldPtr Warp(const FieldPtr& p, float strength, int seed)
        {
            const FieldPtr x = Op(GEO_OP_MULADD, F, {Noise(p, ProcStudio::FractalType::FBm, 3, seed), K(2 * strength), K(-strength)});
            const FieldPtr z = Op(GEO_OP_MULADD, F, {Noise(Shifted(p, {17.3f, 4.1f, 9.7f}), ProcStudio::FractalType::FBm, 3, seed + 1), K(2 * strength), K(-strength)});
            return Op(GEO_OP_ADD, V, {p, Op(GEO_OP_COMBINE, V, {x, x, z})});
        }

        // 大陸・平野・山岳を混ぜた高さ [0, 1] 付近
        FieldPtr TerrainHeight(const FieldPtr& p, int style, int detail, int seed, float roughness)
        {
            using ProcStudio::FractalType;
            const FieldPtr hills = Noise(Warp(p, 0.35f, seed + 11), FractalType::FBm, detail, seed, roughness);
            if (style == 0)
                return hills;
            const FieldPtr ridges = Noise(Warp(Scaled(p, 1.7f), 0.3f, seed + 23), FractalType::Ridged, detail, seed + 5, roughness);
            if (style == 1)
                return ridges;
            const FieldPtr mask = Smooth(0.45f, 0.7f, Noise(Scaled(p, 0.45f), FractalType::FBm, 3, seed + 31));
            if (style == 2) // 平野から山へ
                return Op(GEO_OP_MIX, F, {Op(GEO_OP_MUL, F, {hills, K(0.35f)}), Op(GEO_OP_ADD, F, {Op(GEO_OP_MUL, F, {ridges, K(0.85f)}), K(0.15f)}), mask});
            // 段丘
            const FieldPtr steps = Op(GEO_OP_MUL, F, {hills, K(7)});
            const FieldPtr base = Op(GEO_OP_FLOOR, F, {steps});
            return Op(GEO_OP_DIV, F, {Op(GEO_OP_ADD, F, {base, Smooth(0.55f, 0.95f, Op(GEO_OP_SUB, F, {steps, base}))}), K(7)});
        }

        // クレーターの断面：底・縁・外側へ飛び散った土
        struct CraterField final : FieldBarrier
        {
            std::vector<Float3> Centers;
            std::vector<float> Radii, Depths;
            std::unique_ptr<PointGrid> Grid;
            float Largest = 0, Rim = 0.25f;
            bool Sphere = false;

            static float Profile(float d, float rim)
            {
                // d = 中心からの距離 / 半径
                if (d >= 2)
                    return 0;
                const float bowl = d * d * 1.1f - 1;
                const float wall = rim * std::exp(-(d - 1) * (d - 1) * 14);
                const float outside = d > 1 ? rim * 0.35f * std::pow((std::max)(1 - (d - 1), 0.0f), 3.0f) : 0;
                const float inside = (std::min)(bowl, 0.0f);
                return (std::max)(inside, -0.75f) + wall + outside;
            }
            GArray Evaluate(const FieldContext& context, const std::vector<GArray>& in) const override
            {
                const auto& source = std::get<std::vector<Float3>>(in[0]);
                std::vector<float> out(context.Size());
                ParallelFor(out.size(), 1024, [&](size_t b, size_t e) {
                    for (size_t i = b; i < e; ++i)
                    {
                        const Float3 p = Sphere ? Normalize(source[i]) : Float3{source[i].x, 0, source[i].z};
                        // 後からできた（番号の大きい）クレーターが前のものを上書きする
                        float height = 0;
                        std::array<int32_t, 64> hit;
                        size_t n = 0;
                        Grid->Visit(p, Largest * 2, [&](int32_t k, float d2) {
                            if (n < hit.size() && d2 < Radii[k] * Radii[k] * 4)
                                hit[n++] = k;
                        });
                        std::sort(hit.begin(), hit.begin() + static_cast<std::ptrdiff_t>(n));
                        for (size_t k = 0; k < n; ++k)
                        {
                            const float d = Length(p - Centers[hit[k]]) / Radii[hit[k]];
                            const float keep = std::clamp((d - 0.7f) / 0.5f, 0.0f, 1.0f);
                            height = height * keep + Profile(d, Rim) * Depths[hit[k]];
                        }
                        out[i] = height;
                    }
                });
                return out;
            }
        };

        // 規則格子の高さマップを取り出す
        bool ReadGrid(const Mesh& m, std::vector<float>& h, float& cell)
        {
            if (m.GridX < 2 || m.GridZ < 2 || size_t(m.GridX) * m.GridZ != m.VertexCount())
                return false;
            h.resize(m.VertexCount());
            for (size_t i = 0; i < h.size(); ++i)
                h[i] = m.Positions[i].y;
            const Float3 dx = m.Positions[1] - m.Positions[0];
            cell = std::hypot(dx.x, dx.z);
            return cell > 0;
        }

        NodeBuilder Distribution(std::vector<NodeDesc>& list, const char* type, const char* name, const char* description, const char* keywords, float slope, float lo, float hi)
        {
            NodeBuilder b(list, type, name, kTerrain, description, keywords);
            return b.FloatIn("density", "Density", 1, 0, 1e5f).FloatIn("max_slope", "Max Slope", slope, 0, kPi / 2).AsAngle()
                .FloatIn("altitude_min", "Altitude Min", lo, -1e6f, 1e6f).FloatIn("altitude_max", "Altitude Max", hi, -1e6f, 1e6f).FloatIn("clumping", "Clumping", 0.5f, 0, 1).FloatIn("clump_scale", "Clump Scale", 0.15f, 0.0001f, 1000).IntIn("seed", "Seed", 0, 0, 100000).VecIn("up", "Up", {0, 1, 0}, kField).Tip("上とみなす向き。惑星では Position をつなぎます")
                .Out("density", "Density", F, SocketUse::Source).Gpu();
        }
        // 面がどれだけ上を向いているか（1 = 水平、0 = 垂直）。惑星では Up に Position をつなぐ
        FieldPtr Flatness(const FieldPtr& up) { return Op(GEO_OP_DOT, F, {Op(GEO_OP_NORMALIZE, V, {Fields::Normal()}), Op(GEO_OP_NORMALIZE, V, {up})}); }
        FieldPtr SlopeWeight(float limit, const FieldPtr& flat) // 傾きが limit を超えると 0
        {
            const float edge = std::cos(std::clamp(limit, 0.0f, kPi / 2));
            return Smooth(edge - 0.04f, (std::min)(edge + 0.08f, 1.0f), flat);
        }
        void RunDistribution(ExecContext& c, bool rocks)
        {
            const FieldPtr p = Fields::Position(), y = Y(p), flat = Flatness(c.Field("up"));
            const float lo = c.Float("altitude_min"), hi = c.Float("altitude_max"), fade = (std::max)((hi - lo) * 0.08f, 1e-4f);
            const FieldPtr altitude = Op(GEO_OP_MUL, F, {Smooth(lo - fade, lo + fade, y), Op(GEO_OP_SUB, F, {K(1), Smooth(hi - fade, hi + fade, y)})});
            // 群れ：植物は広くまとまり、岩は急斜面の足元に集まりやすい
            const FieldPtr noise = Noise(Scaled(p, c.Float("clump_scale")), ProcStudio::FractalType::FBm, 3, c.Int("seed") + 7);
            const FieldPtr clump = Op(GEO_OP_MIX, F, {K(1), Smooth(0.42f, 0.62f, noise), K(c.Float("clumping"))});
            FieldPtr d = Op(GEO_OP_MUL, F, {Op(GEO_OP_MUL, F, {altitude, clump}), Op(GEO_OP_MUL, F, {SlopeWeight(c.Float("max_slope"), flat), K(c.Float("density"))})});
            if (rocks)
                d = Op(GEO_OP_MUL, F, {d, Op(GEO_OP_MIX, F, {K(1), K(0.25f), Smooth(0.85f, 0.98f, flat)})});
            c.Set("density", d);
        }
    }

    void RegisterTerrainNodes(std::vector<NodeDesc>& list)
    {
        NodeBuilder(list, "height_field", "Height Field", kTerrain, "高さの Field から地形メッシュを作ります", "地形 高さ heightmap ground")
            .FloatIn("size", "Size", 40, 0.01f, 1e6f).IntIn("resolution", "Resolution", 257, 2, 4097).FloatIn("height", "Height", 0, -1e6f, 1e6f, kField).FloatIn("scale", "Height Scale", 1, -1e5f, 1e5f)
            .GeoOut("terrain", "Terrain", SocketType::Mesh).Gpu()
            .Run([](ExecContext& c) {
                const int n = std::clamp(c.Int("resolution"), 2, 4097);
                if (!CheckBudget(c, size_t(n) * n * 2, c.Settings.MaxTriangles, "三角形数"))
                    return;
                NodeData grid;
                grid.Type = "mesh_grid";
                const NodeDesc& desc = *NodeLibrary::Get().Find("mesh_grid");
                ExecContext child(c.Doc, grid, c.Settings, desc.Sockets);
                const auto number = [&](const char* id, float v) {
                    Value value;
                    value.Type = F, value.Field = K(v);
                    child.In[id] = {value};
                };
                number("size_x", c.Float("size")), number("size_z", c.Float("size")), number("vx", float(n)), number("vz", float(n));
                desc.Execute(child);
                GeometrySet g = *child.Out["mesh"].Geometry;
                const FieldPtr up = Op(GEO_OP_COMBINE, V, {K(0), Op(GEO_OP_MUL, F, {c.Field("height"), K(c.Float("scale"))}), K(0)});
                SetPositions(g, Fields::Constant({1, 1, 1, 1}, SocketType::Bool), Fields::Position(), up);
                c.Set("terrain", std::move(g));
            });
        NodeBuilder(list, "terrain_noise", "Terrain Noise", kTerrain, "地形向けに組み合わせた起伏。Height Field の Height につなぎます", "地形 丘 山 平野 段丘 hills mountains")
            .Enum("style", "種類", {"Hills", "Ridges", "Plains to Mountains", "Terraces"}, 2)
            .PositionIn().FloatIn("scale", "Scale", 0.05f, 0.00001f, 1000).IntIn("detail", "Detail", 7, 1, 12).FloatIn("roughness", "Roughness", 0.5f, 0, 1).IntIn("seed", "Seed", 0, 0, 100000)
            .Out("height", "Height", F, kField).Gpu()
            .Run([](ExecContext& c) { c.Set("height", TerrainHeight(Scaled(c.Field("vector"), c.Float("scale")), std::clamp(c.Enum("style"), 0, 3), c.Int("detail"), c.Int("seed"), c.Float("roughness"))); });
        NodeBuilder(list, "terrain_erosion", "Terrain Erosion", kTerrain, "雨水による侵食と、急斜面の崩れを計算します。Grid か Height Field で作った格子の地形に使います", "侵食 浸食 雨 水 谷 hydraulic thermal")
            .GeoIn("terrain", "Terrain", SocketType::Mesh).FloatIn("rain", "Rain", 1, 0, 20).Tip("格子点 1 個あたりの水滴の数").FloatIn("erosion", "Erosion Rate", 0.3f, 0, 1).FloatIn("deposition", "Deposition Rate", 0.3f, 0, 1).FloatIn("capacity", "Sediment Capacity", 4, 0, 50)
            .FloatIn("talus", "Talus Angle", 0.7f, 0.05f, 1.5f).AsAngle().IntIn("thermal", "Thermal Iterations", 10, 0, 500).IntIn("seed", "Seed", 0, 0, 100000)
            .GeoOut("terrain", "Terrain", SocketType::Mesh).Out("flow", "Eroded", F, SocketUse::Source)
            .Run([](ExecContext& c) {
                GeometrySet g = c.Geometry("terrain");
                c.Set("flow", Fields::Attribute("erosion", F));
                std::vector<float> h;
                float cell = 0;
                if (!g.MeshData || !ReadGrid(*g.MeshData, h, cell))
                {
                    if (!g.Empty())
                        c.Error("格子状の地形が必要です。Grid または Height Field から、面の構成を変えるノードを挟まずにつないでください");
                    return c.Set("terrain", std::move(g));
                }
                const std::vector<float> before = h;
                const int w = g.MeshData->GridX, d = g.MeshData->GridZ;
                // 水の計算は既存の地形と共通（terrainhydraulic.h）
                uint32_t state = HashU32(static_cast<uint32_t>(c.Int("seed")) + 0x1234567u);
                const auto next = [&] { return Unit(state = HashU32(state + 0x9e3779b9u)); };
                const size_t droplets = static_cast<size_t>(double(h.size()) * c.Float("rain"));
                constexpr size_t kChunk = 20000; // 途中で取り消せるように区切る
                for (size_t done = 0; done < droplets && !c.Cancelled(); done += kChunk)
                    TerrainHydraulic::Run<false, float>(std::span<float>(h), w, d, cell, (std::min)(kChunk, droplets - done), 48,
                                                        {0.05f, c.Float("erosion"), c.Float("deposition"), 0.02f, c.Float("capacity")}, next);
                const float limit = std::tan(c.Float("talus")) * cell;
                std::vector<float> delta(h.size());
                for (int iteration = 0; iteration < std::clamp(c.Int("thermal"), 0, 500) && !c.Cancelled(); ++iteration)
                {
                    std::fill(delta.begin(), delta.end(), 0.0f);
                    const auto exchange = [&](size_t a, size_t b, float distance) {
                        const float difference = h[a] - h[b], excess = std::fabs(difference) - limit * distance;
                        if (excess > 0)
                        {
                            const float move = excess * 0.1f * (difference > 0 ? 1.0f : -1.0f);
                            delta[a] -= move, delta[b] += move;
                        }
                    };
                    for (int z = 0; z < d; ++z)
                        for (int x = 0; x < w; ++x)
                        {
                            const size_t i = x + size_t(z) * w;
                            if (x + 1 < w) exchange(i, i + 1, 1);
                            if (z + 1 < d) exchange(i, i + w, 1);
                            if (x + 1 < w && z + 1 < d) exchange(i, i + w + 1, 1.41421f);
                            if (x > 0 && z + 1 < d) exchange(i, i + w - 1, 1.41421f);
                        }
                    for (size_t i = 0; i < h.size(); ++i)
                        h[i] += delta[i];
                }
                Mesh& m = g.WriteMesh();
                auto& p = m.Positions.Write();
                std::vector<float> change(h.size());
                for (size_t i = 0; i < h.size(); ++i)
                    if (std::isfinite(h[i]))
                        change[i] = before[i] - h[i], p[i].y = h[i];
                m.InvalidateNormals();
                m.Attributes.Set("erosion", Domain::Point, std::move(change));
                c.Set("terrain", std::move(g));
            });
        NodeBuilder(list, "slope_mask", "Slope Mask", kTerrain, "傾きが指定した範囲にある場所を 1 にします", "傾斜 斜面 崖 mask steep")
            .FloatIn("min", "Min Angle", 0, 0, kPi).AsAngle().FloatIn("max", "Max Angle", 0.6f, 0, kPi).AsAngle().FloatIn("falloff", "Falloff", 0.1f, 0.0001f, kPi).AsAngle().VecIn("up", "Up", {0, 1, 0}, kField).Tip("上とみなす向き。惑星では Position をつなぎます")
            .Out("mask", "Mask", F, SocketUse::Source).Gpu()
            .Run([](ExecContext& c) {
                const FieldPtr angle = Op(GEO_OP_ACOS, F, {Flatness(c.Field("up"))});
                const float lo = c.Float("min"), hi = c.Float("max"), f = c.Float("falloff");
                const FieldPtr lower = lo > 0 ? Smooth(lo - f, lo, angle) : K(1);
                c.Set("mask", Op(GEO_OP_MUL, F, {lower, Op(GEO_OP_SUB, F, {K(1), Smooth(hi, hi + f, angle)})}));
            });
        NodeBuilder(list, "altitude_mask", "Altitude Mask", kTerrain, "高さが指定した範囲にある場所を 1 にします。Center を使うと惑星の標高になります", "標高 高さ height mask 雪線")
            .Enum("mode", "高さの基準", {"World Y", "Distance from Center"})
            .FloatIn("min", "Min", 0, -1e6f, 1e6f).FloatIn("max", "Max", 1, -1e6f, 1e6f).FloatIn("falloff", "Falloff", 0.1f, 0.0001f, 1e6f).FloatIn("radius", "Sea Radius", 1, 0, 1e7f)
            .Out("mask", "Mask", F, SocketUse::Source).Out("altitude", "Altitude", F, SocketUse::Source).Gpu()
            .Refine([](const Document&, const NodeData& n, NodeSockets& s) { if (n.Number("mode") == 0) s.Inputs.pop_back(); })
            .Run([](ExecContext& c) {
                const FieldPtr y = c.Enum("mode") == 0 ? Y(Fields::Position()) : Op(GEO_OP_SUB, F, {Op(GEO_OP_LENGTH, F, {Fields::Position()}), c.Field("radius")});
                const float lo = c.Float("min"), hi = c.Float("max"), f = c.Float("falloff");
                c.Set("altitude", y);
                c.Set("mask", Op(GEO_OP_MUL, F, {Smooth(lo - f, lo, y), Op(GEO_OP_SUB, F, {K(1), Smooth(hi, hi + f, y)})}));
            });
        NodeBuilder(list, "biome_distribution", "Biome Distribution", kTerrain, "気温と湿度からバイオームの番号と色を決めます（0 海 / 1 砂浜 / 2 砂漠 / 3 草原 / 4 森林 / 5 ツンドラ / 6 岩 / 7 雪）", "バイオーム 気候 植生 climate color")
            .FloatIn("altitude", "Altitude", 0, -1e6f, 1e6f, kField).Tip("海面からの高さ").FloatIn("altitude_range", "Mountain Height", 5, 0.0001f, 1e6f).FloatIn("temperature", "Temperature", 0.6f, 0, 1, kField).FloatIn("moisture", "Moisture", 0.5f, 0, 1, kField).VecIn("up", "Up", {0, 1, 0}, kField).Tip("上とみなす向き。惑星では Position をつなぎます")
            .Out("biome", "Biome", SocketType::Int, SocketUse::Source).Out("color", "Color", SocketType::Color, SocketUse::Source).Gpu()
            .Run([](ExecContext& c) {
                const FieldPtr h = Op(GEO_OP_DIV, F, {c.Field("altitude"), c.Field("altitude_range")});
                // 高いほど寒い
                const FieldPtr t = Op(GEO_OP_SUB, F, {c.Field("temperature"), Op(GEO_OP_MUL, F, {Op(GEO_OP_MAX, F, {h, K(0)}), K(0.7f)})}), m = c.Field("moisture");
                const FieldPtr flat = Flatness(c.Field("up")), steep = Op(GEO_OP_LESS, SocketType::Bool, {flat, K(0.62f)});
                const auto below = [](const FieldPtr& a, float v) { return Op(GEO_OP_LESS, SocketType::Bool, {a, K(v)}); };
                const auto pick = [](const FieldPtr& otherwise, const FieldPtr& value, const FieldPtr& when) { return Op(GEO_OP_SELECT, value->Type, {otherwise, value, when}); };
                struct Biome
                {
                    float Index;
                    Float4 Color;
                };
                const Biome sea{0, {0.02f, 0.09f, 0.2f, 1}}, beach{1, {0.62f, 0.54f, 0.38f, 1}}, desert{2, {0.66f, 0.49f, 0.28f, 1}}, grass{3, {0.2f, 0.32f, 0.08f, 1}},
                    forest{4, {0.055f, 0.16f, 0.045f, 1}}, tundra{5, {0.34f, 0.33f, 0.24f, 1}}, rock{6, {0.24f, 0.22f, 0.2f, 1}}, snow{7, {0.85f, 0.88f, 0.92f, 1}};
                const auto build = [&](const auto& leaf) {
                    FieldPtr v = pick(leaf(desert), leaf(grass), Op(GEO_OP_NOT, SocketType::Bool, {below(m, 0.32f)}));
                    v = pick(v, leaf(forest), Op(GEO_OP_NOT, SocketType::Bool, {below(m, 0.52f)}));
                    v = pick(v, leaf(tundra), below(t, 0.34f));
                    v = pick(v, leaf(rock), steep);
                    v = pick(v, leaf(snow), Op(GEO_OP_AND, SocketType::Bool, {below(t, 0.2f), Op(GEO_OP_NOT, SocketType::Bool, {below(flat, 0.5f)})}));
                    v = pick(v, leaf(beach), below(h, 0.015f));
                    return pick(v, leaf(sea), below(h, 0));
                };
                c.Set("biome", Fields::Convert(build([](const Biome& b) { return K(b.Index); }), SocketType::Int));
                c.Set("color", build([](const Biome& b) { return Fields::Constant(b.Color, SocketType::Color); }));
            });
        Distribution(list, "vegetation_distribution", "Vegetation Distribution", "植物が育つ場所の密度。Distribute Points on Faces の Density につなぎます", "植生 木 草 森 tree grass forest", 0.6f, 0.2f, 100)
            .Run([](ExecContext& c) { RunDistribution(c, false); });
        Distribution(list, "rock_distribution", "Rock Distribution", "岩が転がる場所の密度。緩い草地より斜面に多く置きます", "岩 石 rock stone boulder", 1.0f, -100, 100)
            .Run([](ExecContext& c) { RunDistribution(c, true); });

        // ---- 惑星と地形の部品
        NodeBuilder(list, "planet_sphere", "Planet Sphere", kPlanet, "惑星の土台。視点からの距離に応じて細かさを自動で選べます", "惑星 球 planet lod")
            .FloatIn("radius", "Radius", 1, 0.0001f, 1e7f).IntIn("subdivisions", "Max Subdivisions", 6, 0, 9).BoolIn("lod", "Distance LOD", false).VecIn("viewer", "Viewer Position", {0, 0, 5}).FloatIn("pixels", "Pixels per Edge", 6, 1, 200)
            .GeoOut("mesh", "Mesh", SocketType::Mesh).Out("level", "Level", SocketType::Int)
            .Run([](ExecContext& c) {
                int level = std::clamp(c.Int("subdivisions"), 0, 9);
                const float radius = c.Float("radius");
                if (c.Bool("lod"))
                {
                    // 1080p・縦 60 度を仮定した画面上の辺の長さで段階を選ぶ
                    const float distance = (std::max)(Length(c.Vec("viewer")) - radius, radius * 0.01f);
                    const float pixels = radius * 1.05f / distance * 935.0f;
                    level = std::clamp(static_cast<int>(std::ceil(std::log2((std::max)(pixels / c.Float("pixels"), 1.0f)))), 0, level);
                }
                NodeData node;
                const NodeDesc& desc = *NodeLibrary::Get().Find("mesh_icosphere");
                ExecContext child(c.Doc, node, c.Settings, desc.Sockets);
                Value r, s;
                r.Type = F, r.Field = K(radius), s.Type = SocketType::Int, s.Field = Fields::Constant({float(level), 0, 0, 1}, SocketType::Int);
                child.In["radius"] = {r}, child.In["subdivisions"] = {s};
                desc.Execute(child);
                c.Set("mesh", *child.Out["mesh"].Geometry), c.Set("level", s.Field);
            });
        NodeBuilder(list, "planet_displacement", "Planet Displacement", kPlanet, "大陸・海・山脈を持つ惑星の地形。中心から外側へ頂点を動かします", "惑星 大陸 海 continent ocean")
            .GeoIn("geometry", "Mesh", SocketType::Mesh).FloatIn("continent", "Continent Scale", 1.6f, 0.01f, 100).FloatIn("sea", "Sea Level", 0.5f, 0, 1).FloatIn("mountains", "Mountain Height", 0.05f, 0, 1e6f).FloatIn("depth", "Ocean Depth", 0.03f, 0, 1e6f).IntIn("detail", "Detail", 8, 1, 12).IntIn("seed", "Seed", 0, 0, 100000).Flag("flatten", "海面を平らにする", true)
            .FloatIn("extra", "Extra Height", 0, -1e6f, 1e6f, kField)
            .GeoOut("geometry", "Mesh", SocketType::Mesh).Out("altitude", "Altitude", F, SocketUse::Source).Out("ocean", "Ocean", SocketType::Bool, SocketUse::Source).Gpu()
            .Run([](ExecContext& c) {
                using ProcStudio::FractalType;
                GeometrySet g = c.Geometry();
                c.Set("altitude", Fields::Attribute("altitude", F)), c.Set("ocean", Op(GEO_OP_LESS, SocketType::Bool, {Fields::Attribute("altitude", F), K(0)}));
                if (!RequireMesh(c, g))
                    return c.Set("geometry", std::move(g));
                const int seed = c.Int("seed"), detail = c.Int("detail");
                const FieldPtr direction = Op(GEO_OP_NORMALIZE, V, {Fields::Position()});
                const FieldPtr p = Shifted(Scaled(direction, c.Float("continent")), {float(seed % 97) * 3.1f, float(seed % 89) * 1.7f, float(seed % 83) * 2.3f});
                const FieldPtr land = Op(GEO_OP_SUB, F, {Noise(Warp(p, 0.35f, seed + 3), FractalType::FBm, detail, seed, 0.52f), K(c.Float("sea"))});
                // 陸では海岸からなだらかに立ち上がり、山脈は内陸の帯に出す
                const FieldPtr belts = Smooth(0.5f, 0.68f, Noise(Scaled(p, 1.3f), FractalType::FBm, 3, seed + 41));
                const FieldPtr ridges = Noise(Warp(Scaled(p, 3.7f), 0.2f, seed + 13), FractalType::Ridged, detail, seed + 17);
                const FieldPtr inland = Smooth(0.0f, 0.09f, land);
                const FieldPtr mountain = Op(GEO_OP_MUL, F, {Op(GEO_OP_MUL, F, {belts, ridges}), inland});
                const FieldPtr up = Op(GEO_OP_MUL, F, {Op(GEO_OP_ADD, F, {Op(GEO_OP_MUL, F, {Op(GEO_OP_MAX, F, {land, K(0)}), K(1.6f)}), Op(GEO_OP_MUL, F, {mountain, K(0.8f)})}), K(c.Float("mountains"))});
                const FieldPtr down = Op(GEO_OP_MUL, F, {Op(GEO_OP_SMOOTHSTEP, F, {K(0), K(0.16f), Op(GEO_OP_MUL, F, {land, K(-1)})}), K(-c.Float("depth"))});
                const FieldPtr altitude = Op(GEO_OP_ADD, F, {Op(GEO_OP_SELECT, F, {down, up, Op(GEO_OP_LESS, SocketType::Bool, {K(0), land})}), c.Field("extra")});
                auto data = Evaluate(FieldContext::On(*g.MeshData, Domain::Point), {altitude});
                g.WriteMesh().Attributes.Set("altitude", Domain::Point, std::move(data[0]));
                FieldPtr height = Fields::Attribute("altitude", F);
                if (c.Flag("flatten"))
                    height = Op(GEO_OP_MAX, F, {height, K(0)});
                SetPositions(g, Fields::Constant({1, 1, 1, 1}, SocketType::Bool), Fields::Position(), Op(GEO_OP_MUL, V, {direction, Fields::Convert(height, V)}));
                c.Set("geometry", std::move(g));
            });
        NodeBuilder(list, "crater_generator", "Crater Generator", kPlanet, "クレーターの高さ。平面にも球にも使えます", "クレーター 隕石 月 moon impact")
            .Enum("surface", "対象", {"Plane", "Sphere"})
            .IntIn("count", "Count", 60, 0, 200000).FloatIn("radius_min", "Radius Min", 0.02f, 0.0001f, 1e5f).FloatIn("radius_max", "Radius Max", 0.25f, 0.0001f, 1e5f).FloatIn("depth", "Depth", 0.2f, 0, 10).Tip("半径に対する深さの割合").FloatIn("rim", "Rim", 0.25f, 0, 1).FloatIn("size", "Area Size", 10, 0.001f, 1e6f).IntIn("seed", "Seed", 0, 0, 100000)
            .Out("height", "Height", F, SocketUse::Source)
            .Refine([](const Document&, const NodeData& n, NodeSockets& s) { if (n.Number("surface") == 1) s.Inputs.erase(s.Inputs.begin() + 5); })
            .Run([](ExecContext& c) {
                auto f = std::make_shared<CraterField>();
                f->Sphere = c.Enum("surface") == 1, f->Rim = c.Float("rim");
                const int n = std::clamp(c.Int("count"), 0, 200000);
                const float lo = c.Float("radius_min"), hi = (std::max)(c.Float("radius_max"), lo);
                for (int i = 0; i < n; ++i)
                {
                    uint32_t h = HashU32(static_cast<uint32_t>(i), static_cast<uint32_t>(c.Int("seed")), 0x63726174u);
                    const float a = Unit(h), b = Unit(h = HashU32(h + 1)), r = Unit(HashU32(h + 2));
                    if (f->Sphere)
                    {
                        const float y = 1 - 2 * a, s = std::sqrt((std::max)(1 - y * y, 0.0f));
                        f->Centers.push_back({s * std::cos(2 * kPi * b), y, s * std::sin(2 * kPi * b)});
                    }
                    else
                        f->Centers.push_back({(a - 0.5f) * c.Float("size"), 0, (b - 0.5f) * c.Float("size")});
                    // 小さいものほど多い（N ∝ r⁻² の分布を範囲内で逆変換）
                    const float radius = 1 / std::sqrt(Lerp(1 / (hi * hi), 1 / (lo * lo), r));
                    f->Radii.push_back(radius), f->Depths.push_back(radius * c.Float("depth")), f->Largest = (std::max)(f->Largest, radius);
                }
                f->Grid = std::make_unique<PointGrid>(f->Centers, (std::max)(f->Largest, 1e-4f));
                c.Set("height", Fields::Barrier(F, {Fields::Position()}, f, c.Key));
            });
        NodeBuilder(list, "mountain_generator", "Mountain Generator", kPlanet, "1 つの山の高さ。Height Field や Set Position につなぎます", "山 火山 mountain volcano peak")
            .PositionIn().VecIn("center", "Center", {}).FloatIn("radius", "Radius", 10, 0.001f, 1e6f).FloatIn("height", "Height", 6, -1e6f, 1e6f).FloatIn("ruggedness", "Ruggedness", 0.5f, 0, 1).FloatIn("crater", "Crater Size", 0, 0, 0.8f).Tip("0 より大きいと火口ができます").IntIn("seed", "Seed", 0, 0, 100000)
            .Out("height", "Height", F, kField).Gpu()
            .Run([](ExecContext& c) {
                const float radius = c.Float("radius");
                const FieldPtr local = Scaled(Op(GEO_OP_SUB, V, {c.Field("vector"), c.Field("center")}), 1 / radius);
                const FieldPtr flat = Op(GEO_OP_MUL, V, {local, Fields::Constant(Float3{1, 0, 1})});
                const FieldPtr d = Op(GEO_OP_LENGTH, F, {Warp(flat, 0.12f * c.Float("ruggedness") + 1e-4f, c.Int("seed") + 3)});
                const FieldPtr falloff = Op(GEO_OP_SUB, F, {K(1), Smooth(0, 1, d)});
                const FieldPtr ridges = Noise(Shifted(Scaled(flat, 3), {float(c.Int("seed") % 91), 0, 7}), ProcStudio::FractalType::Ridged, 7, c.Int("seed"));
                FieldPtr h = Op(GEO_OP_MUL, F, {Op(GEO_OP_MUL, F, {falloff, falloff}), Op(GEO_OP_MIX, F, {K(1), Op(GEO_OP_ADD, F, {K(0.35f), ridges}), K(c.Float("ruggedness"))})});
                if (const float crater = c.Float("crater"); crater > 0)
                    h = Op(GEO_OP_SUB, F, {h, Op(GEO_OP_MUL, F, {Op(GEO_OP_SUB, F, {K(1), Smooth(0, crater, d)}), K(0.45f)})});
                c.Set("height", Op(GEO_OP_MUL, F, {h, K(c.Float("height"))}));
            });
        NodeBuilder(list, "cave_generator", "Cave Generator", kPlanet, "つながった洞窟の空間（SDF）。岩の塊から SDF Subtraction で削って使います", "洞窟 トンネル cave tunnel")
            .VecIn("size", "Size", {8, 4, 8}).FloatIn("scale", "Tunnel Scale", 0.35f, 0.001f, 1000).FloatIn("width", "Tunnel Width", 0.55f, 0.001f, 1000).FloatIn("chambers", "Chambers", 0.5f, 0, 1).FloatIn("detail", "Wall Detail", 0.15f, 0, 100).IntIn("seed", "Seed", 0, 0, 100000)
            .GeoOut("sdf", "SDF", SocketType::Sdf).Gpu()
            .Run([](ExecContext& c) {
                using ProcStudio::FractalType;
                const int seed = c.Int("seed");
                const float scale = c.Float("scale"), width = c.Float("width"), detail = c.Float("detail");
                const FieldPtr p = Op(GEO_OP_MUL, V, {Fields::Position(), Fields::Constant(Float3{scale, scale * 1.5f, scale})});
                // 2 つのなめらかなノイズが同時に 0 になる線がトンネルの中心になる
                const auto centered = [&](const FieldPtr& n) { return Op(GEO_OP_SUB, F, {n, K(0.5f)}); };
                const FieldPtr a = centered(Noise(p, FractalType::FBm, 2, seed + 1)), b = centered(Noise(Shifted(p, {31.7f, 12.3f, 5.1f}), FractalType::FBm, 2, seed + 2));
                const FieldPtr line = Op(GEO_OP_SQRT, F, {Op(GEO_OP_ADD, F, {Op(GEO_OP_MUL, F, {a, a}), Op(GEO_OP_MUL, F, {b, b})})});
                // ノイズの傾きはおよそ 0.9 × scale。値を長さへ直す
                const float toLength = 1 / (0.9f * scale);
                const FieldPtr room = Op(GEO_OP_MUL, F, {Smooth(0.56f, 0.7f, Noise(Scaled(p, 0.6f), FractalType::FBm, 2, seed + 9)), K(c.Float("chambers") * width * 2.2f)});
                FieldPtr d = Op(GEO_OP_SUB, F, {Op(GEO_OP_MUL, F, {line, K(toLength)}), Op(GEO_OP_ADD, F, {K(width * 0.5f), room})});
                if (detail > 0)
                    d = Op(GEO_OP_ADD, F, {d, Op(GEO_OP_MUL, F, {centered(Noise(Scaled(Fields::Position(), 1.6f), FractalType::FBm, 4, seed + 21)), K(detail)})});
                GeometrySet g;
                auto s = std::make_shared<Sdf>();
                s->Root = SdfNode::FromField(d, 0.45f);
                s->Box.Add(c.Vec("size") * 0.5f), s->Box.Add(c.Vec("size") * -0.5f);
                g.SdfData = s;
                c.Set("sdf", std::move(g));
            });
    }
}
